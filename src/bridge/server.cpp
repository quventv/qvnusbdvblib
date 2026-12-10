// SPDX-License-Identifier: GPL-2.0-only
#include "server.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <format>
#include <optional>
#include <poll.h>
#include <string_view>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <utility>

namespace qvn::bridge {
namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

// A client that has said nothing for this long does not keep one of the opening places.
constexpr auto opening_limit = std::chrono::seconds(5);
constexpr std::size_t opening_places = 4;
constexpr std::size_t control_backlog = 64U * 1024U;
constexpr auto signal_interval = std::chrono::milliseconds(50);

constexpr std::uint32_t lowest_frequency = 42'000'000;
constexpr std::uint32_t highest_frequency = 1'002'000'000;
constexpr std::uint32_t lowest_symbol_rate = 100'000;
constexpr std::uint32_t highest_symbol_rate = 12'000'000;
constexpr std::array<std::uint32_t, 6> bandwidths{1'712'000, 5'000'000, 6'000'000, 7'000'000, 8'000'000, 10'000'000};
constexpr std::array<std::string_view, 7> request_fields{"id", "command", "delivery_system", "frequency_hz", "bandwidth_hz", "symbol_rate", "plp"};

std::string_view name_of(Server::State state) noexcept
{
    using State = Server::State;
    switch (state) {
    case State::idle: return "idle";
    case State::tuning: return "tuning";
    case State::locked: return "locked";
    case State::no_signal: return "no_signal";
    case State::failed: return "failed";
    case State::removed: return "removed";
    }
    std::unreachable();
}

/// @return A range as the protocol writes it, or null where the tuner gave none.
Json range_of(const std::optional<Range>& range)
{
    return range ? Json{{"min", range->min}, {"max", range->max}} : Json(nullptr);
}

/// @return A USB identifier as four lowercase hexadecimal digits, or null for none.
Json identifier_of(const std::optional<std::uint16_t>& identifier)
{
    return identifier ? Json(std::format("{:04x}", *identifier)) : Json(nullptr);
}

/// @return A fact the tuner may not know, as the protocol writes it: true, false or null.
Json flag_of(const std::optional<bool>& flag)
{
    return flag ? Json(*flag) : Json(nullptr);
}

/// Writes what a client of a version is told of the tuner itself.
void identify(Json& message, const Tuner& tuner, PeerProtocol peer)
{
    const DeliveryTable table;
    message["name"] = tuner.name();
    Json systems = Json::array();
    for (const Delivery delivery : tuner.deliveries()) {
        const DeliveryRow& row = table.of(delivery);
        if (peer.knows(row)) {
            systems.push_back(row.name);
        }
    }
    message["delivery_systems"] = std::move(systems);
}

/// Writes what the tuner says of itself, which a version 3 client reads to describe the device.
void describe(Json& message, const Tuner& tuner)
{
    const Capabilities capabilities = tuner.capabilities();
    Json usb = nullptr;
    if (capabilities.vendor_id || capabilities.product_id) {
        usb = Json{{"vendor", identifier_of(capabilities.vendor_id)}, {"product", identifier_of(capabilities.product_id)}};
    }
    message["capabilities"] = Json{{"usb", std::move(usb)},
        {"driver", capabilities.driver ? Json(*capabilities.driver) : Json(nullptr)},
        {"frequency_hz", range_of(capabilities.frequency_hz)}, {"symbol_rate", range_of(capabilities.symbol_rate)},
        {"multiple_plp", flag_of(capabilities.multiple_plp)}, {"fec_auto", flag_of(capabilities.fec_auto)}};
}
/// @return The system's description of the last failure.
std::string last_error()
{
    return std::error_code(errno, std::generic_category()).message();
}

bool set_non_blocking(int descriptor) noexcept
{
    const int flags = ::fcntl(descriptor, F_GETFL, 0);
    return flags >= 0 && ::fcntl(descriptor, F_SETFL, flags | O_NONBLOCK) == 0;
}

/// A descriptor closed with its scope unless taken.
class Held final {
public:
    explicit Held(int descriptor) noexcept : _descriptor(descriptor) {}
    Held(const Held&) = delete;
    Held& operator=(const Held&) = delete;
    ~Held()
    {
        if (_descriptor >= 0) {
            ::close(_descriptor);
        }
    }
    [[nodiscard]] int get() const noexcept { return _descriptor; }
    [[nodiscard]] int take() noexcept { return std::exchange(_descriptor, -1); }

private:
    int _descriptor;
};

/// @return The frequency a message names, or the name of the field if it is wrong.
std::expected<std::uint32_t, std::string> frequency_of(const Json& message)
{
    const auto frequency = message.find("frequency_hz");
    if (frequency == message.end() || !frequency->is_number_unsigned() || frequency->get<std::uint64_t>() < lowest_frequency
        || frequency->get<std::uint64_t>() > highest_frequency) {
        return std::unexpected("frequency_hz");
    }
    return frequency->get<std::uint32_t>();
}

/// @return A terrestrial tune from a message, or the name of the field that is wrong.
std::expected<TuneRequest, std::string> terrestrial_request(const Json& message, const DeliveryRow& row, std::uint32_t frequency)
{
    if (message.contains("symbol_rate")) {
        return std::unexpected("symbol_rate");
    }
    const auto bandwidth = message.find("bandwidth_hz");
    if (bandwidth == message.end() || !bandwidth->is_number_unsigned() || !std::ranges::contains(bandwidths, bandwidth->get<std::uint64_t>())) {
        return std::unexpected("bandwidth_hz");
    }
    TerrestrialTune tune{.delivery = row.delivery, .frequency_hz = frequency, .bandwidth_hz = bandwidth->get<std::uint32_t>(), .plp = std::nullopt};
    if (const auto plp = message.find("plp"); plp != message.end()) {
        // A system with no pipes names none: a pipe there is a mistake of the caller and not a thing to ignore.
        if (!row.pipes || !plp->is_number_unsigned() || plp->get<std::uint64_t>() > 255) {
            return std::unexpected("plp");
        }
        tune.plp = plp->get<std::uint8_t>();
    }
    return TuneRequest(tune);
}

/// @return A cable tune from a message, or the name of the field that is wrong.
std::expected<TuneRequest, std::string> cable_request(const Json& message, const DeliveryRow& row, std::uint32_t frequency)
{
    if (message.contains("bandwidth_hz")) {
        return std::unexpected("bandwidth_hz");
    }
    const auto rate = message.find("symbol_rate");
    if (rate == message.end() || !rate->is_number_unsigned() || rate->get<std::uint64_t>() < lowest_symbol_rate
        || rate->get<std::uint64_t>() > highest_symbol_rate) {
        return std::unexpected("symbol_rate");
    }
    if (!row.pipes && message.contains("plp")) {
        return std::unexpected("plp");
    }
    return TuneRequest(CableTune{.frequency_hz = frequency, .symbol_rate = rate->get<std::uint32_t>()});
}

/// @return A tune request from a message, or the name of the field that is wrong.
std::expected<TuneRequest, std::string> tune_request(const Json& message, PeerProtocol peer)
{
    for (const auto& [key, value] : message.items()) {
        if (!std::ranges::contains(request_fields, std::string_view(key))) {
            return std::unexpected(key);
        }
    }
    const DeliveryTable table;
    const auto name = message.find("delivery_system");
    const DeliveryRow* row = nullptr;
    if (name != message.end() && name->is_string()) {
        const auto text = name->get<std::string>();
        row = table.named(text);
    }
    if (row == nullptr || !peer.knows(*row)) {
        return std::unexpected("delivery_system");
    }
    const auto frequency = frequency_of(message);
    if (!frequency) {
        return std::unexpected(frequency.error());
    }
    switch (row->shape) {
    case TuneShape::terrestrial: return terrestrial_request(message, *row, *frequency);
    case TuneShape::cable: return cable_request(message, *row, *frequency);
    }
    std::unreachable();
}
}  // namespace

/// What the one client is doing with the tuner.
struct Server::Session {
    State state = State::idle;
    Clock::time_point lock_deadline{};
    Clock::time_point next_signal{};
    bool demodulator_answered = false;
    std::optional<Clock::time_point> failing_since;
    std::uint64_t streamed = 0;
    std::uint64_t discarded = 0;
    std::uint64_t overflows = 0;

    [[nodiscard]] bool tuned() const noexcept
    {
        return state == State::tuning || state == State::locked || state == State::no_signal;
    }
};

/// A client socket with what it has said and what it has yet to be told.
class Server::Connection final {
public:
    explicit Connection(int descriptor) noexcept : _descriptor(descriptor), _opened(Clock::now()) {}
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;
    ~Connection() { ::close(_descriptor); }

    [[nodiscard]] int descriptor() const noexcept { return _descriptor; }
    [[nodiscard]] Clock::time_point opened() const noexcept { return _opened; }
    [[nodiscard]] bool closing() const noexcept { return _closing; }
    [[nodiscard]] std::size_t backlog() const noexcept { return _outbound.size() - _sent; }

    /// Marks the connection to be closed once what is queued has had one chance to leave.
    void close_after_flush() noexcept { _closing = true; }

    /// Reads what has arrived. @return False when the client has gone.
    [[nodiscard]] bool fill()
    {
        std::array<char, 4096> buffer;
        const ssize_t count = ::recv(_descriptor, buffer.data(), buffer.size(), 0);
        if (count > 0) {
            _inbound.append(buffer.data(), static_cast<std::size_t>(count));
            return true;
        }
        return count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
    }

    /// @return The next whole line without its newline, if one has arrived.
    [[nodiscard]] std::optional<std::string> line()
    {
        const std::size_t end = _inbound.find('\n');
        if (end == std::string::npos || end >= largest_message) {
            return std::nullopt;
        }
        std::string line = _inbound.substr(0, end);
        _inbound.erase(0, end + 1);
        return line;
    }

    /// @return True when more has arrived than a message may hold.
    [[nodiscard]] bool overlong() const noexcept
    {
        const std::size_t end = _inbound.find('\n');
        return (end == std::string::npos ? _inbound.size() : end) >= largest_message;
    }

    [[nodiscard]] bool has_input() const noexcept { return !_inbound.empty(); }

    void queue(std::span<const std::uint8_t> bytes) { _outbound.insert(_outbound.end(), bytes.begin(), bytes.end()); }

    void send(const Json& message)
    {
        const std::string text = message.dump(-1, ' ', false, Json::error_handler_t::replace) + "\n";
        queue(std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    }

    /// Writes what the socket takes. @return False when the client has gone.
    [[nodiscard]] bool flush()
    {
        while (_sent < _outbound.size()) {
#ifdef MSG_NOSIGNAL
            constexpr int flags = MSG_NOSIGNAL;
#else
            constexpr int flags = 0;
#endif
            const ssize_t count = ::send(_descriptor, _outbound.data() + _sent, _outbound.size() - _sent, flags);
            if (count < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (errno != EAGAIN && errno != EWOULDBLOCK) {
                    return false;
                }
                break;
            }
            _sent += static_cast<std::size_t>(count);
        }
        if (_sent == _outbound.size() || _sent > _outbound.size() / 2) {
            _outbound.erase(_outbound.begin(), _outbound.begin() + static_cast<std::ptrdiff_t>(_sent));
            _sent = 0;
        }
        return true;
    }

private:
    int _descriptor;
    Clock::time_point _opened;
    bool _closing = false;
    std::string _inbound;
    std::vector<std::uint8_t> _outbound;
    std::size_t _sent = 0;
};

std::expected<std::unique_ptr<Server>, std::string> Server::listen(const Log& log, Tuner& tuner, ServerOptions options)
{
    const std::string path = options.socket.string();
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path)) {
        return std::unexpected("the socket path is empty or too long");
    }
    std::memcpy(address.sun_path, path.data(), path.size());
    const auto* const generic = reinterpret_cast<const sockaddr*>(&address);

    // The file stays once made: removing it would let two servers lock two files of one name.
    const std::string lock_path = path + ".lock";
    Held lock(::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (lock.get() < 0) {
        return std::unexpected("cannot listen on " + path + ": " + last_error());
    }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
        return std::unexpected(errno == EWOULDBLOCK ? "another server is listening on " + path
                                                    : "cannot lock " + lock_path + ": " + last_error());
    }

    struct stat existing{};
    if (::lstat(path.c_str(), &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode)) {
            return std::unexpected(path + " exists and is not a socket");
        }
        const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
        const bool answered = probe >= 0 && ::connect(probe, generic, sizeof(address)) == 0;
        // Only a refusal says that nobody listens; any other failure leaves the socket where it is.
        const bool abandoned = !answered && errno == ECONNREFUSED;
        const std::string reason = answered || abandoned ? std::string() : last_error();
        if (probe >= 0) {
            ::close(probe);
        }
        if (answered) {
            return std::unexpected("another server is listening on " + path);
        }
        if (!abandoned) {
            return std::unexpected("cannot tell whether " + path + " is in use: " + reason);
        }
        log.write(LogLevel::info, "replacing the socket left at {}", path);
        ::unlink(path.c_str());
    }

    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        return std::unexpected("socket: " + last_error());
    }
    // The file is created for its owner alone, with no moment in which it is open to others.
    const mode_t previous = ::umask(0177);
    const bool bound = ::bind(listener, generic, sizeof(address)) == 0;
    const std::string failure = bound ? std::string() : last_error();
    ::umask(previous);
    if (!bound || ::listen(listener, 8) != 0 || !set_non_blocking(listener)) {
        const std::string reason = bound ? last_error() : failure;
        ::close(listener);
        if (bound) {
            ::unlink(path.c_str());
        }
        return std::unexpected("cannot listen on " + path + ": " + reason);
    }
    log.write(LogLevel::info, "listening on {}", path);
    return std::unique_ptr<Server>(new Server(log, tuner, std::move(options), listener, lock.take()));
}

Server::Server(const Log& log, Tuner& tuner, ServerOptions options, int listener, int lock) :
    _log(log),
    _tuner(tuner),
    _options(std::move(options)),
    _listener(listener),
    _lock(lock),
    _session(std::make_unique<Session>())
{
}

Server::~Server()
{
    ::close(_listener);
    ::unlink(_options.socket.c_str());
    // Released last, so that no other server touches the path while it is still being removed.
    ::close(_lock);
}

bool Server::run(const std::stop_token& stop)
{
    bool serving = true;
    // The client reads that the device is gone before the server ends.
    const auto gone = [&] {
        return _options.ends_with_device && _session->state == State::removed && (!_control || _control->backlog() == 0);
    };
    while (serving && !stop.stop_requested() && !gone()) {
        std::vector<pollfd> watched{{_listener, POLLIN, 0}};
        const auto watch = [&](const Connection* connection) {
            if (connection != nullptr) {
                watched.push_back({connection->descriptor(), static_cast<short>(connection->backlog() != 0 ? POLLIN | POLLOUT : POLLIN), 0});
            }
        };
        for (const auto& connection : _opening) {
            watch(connection.get());
        }
        watch(_control.get());
        watch(_stream.get());
        // While tuned, the driver's buffer is drained often; otherwise there is little to do.
        const int wait = _session->tuned() ? 2 : 20;
        if (::poll(watched.data(), static_cast<nfds_t>(watched.size()), wait) < 0 && errno != EINTR) {
            _log.write(LogLevel::error, "poll: {}", last_error());
            serving = false;
            continue;
        }
        const auto ready = [&](const Connection& connection) {
            return std::ranges::any_of(watched, [&](const pollfd& entry) {
                return entry.fd == connection.descriptor() && (entry.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
            });
        };

        // Existing connections are read before a new one is accepted, so a client that left frees its place.
        if (_control && ready(*_control)) {
            receive(*_control);
        }
        if (_stream && ready(*_stream)) {
            if (!_stream->fill()) {
                drop_stream(StreamEnd::client_left);
            }
            else if (_stream->has_input()) {
                drop_stream(StreamEnd::unexpected_data);
            }
        }
        for (std::size_t index = 0; index < _opening.size(); ++index) {
            Connection& connection = *_opening[index];
            if (ready(connection)) {
                receive(connection);
            }
        }
        if ((watched.front().revents & POLLIN) != 0) {
            accept();
        }

        follow_tuner();
        pass_stream();
        // A tuned tuner reports its own removal; an idle one is only asked here.
        if (!_session->tuned() && _session->state != State::removed && !_tuner.present()) {
            enter(State::removed);
        }

        if (_control && (!_control->flush() || _control->closing())) {
            drop_control("the client left");
        }
        if (_control && _control->backlog() > control_backlog) {
            drop_control("the control client does not read");
        }
        if (_stream && !_stream->flush()) {
            drop_stream(StreamEnd::client_left);
        }
        std::erase_if(_opening, [](const std::unique_ptr<Connection>& connection) {
            if (!connection) {
                return true;
            }
            const bool gone = !connection->flush() || connection->closing();
            return gone || Clock::now() - connection->opened() > opening_limit;
        });
    }
    drop_control("the server is stopping");
    return serving;
}

void Server::accept()
{
    const int descriptor = ::accept(_listener, nullptr, nullptr);
    if (descriptor < 0) {
        _log.write(LogLevel::warn, "accept: {}", last_error());
        return;
    }
#ifdef SO_NOSIGPIPE
    const int on = 1;
    ::setsockopt(descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
    // The default of a local socket holds a few packets; a multiplex needs more between two wakes.
    const int send_buffer = 256 * 1024;
    if (::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) != 0) {
        _log.write(LogLevel::debug, "the send buffer keeps its size: {}", last_error());
    }
    if (_opening.size() >= opening_places || !set_non_blocking(descriptor)) {
        _log.write(LogLevel::warn, "a connection was refused: too many are waiting to say who they are");
        ::close(descriptor);
        return;
    }
    _opening.push_back(std::make_unique<Connection>(descriptor));
}

void Server::receive(Connection& connection)
{
    const bool alive = connection.fill();
    while (!connection.closing()) {
        const std::optional<std::string> line = connection.line();
        if (!line) {
            break;
        }
        handle(connection, *line);
        // An opening message may have handed the connection over.
        if (std::ranges::none_of(_opening, [&](const auto& other) { return other.get() == &connection; })
            && _control.get() != &connection) {
            return;
        }
    }
    if (connection.overlong()) {
        _log.write(LogLevel::warn, "a message longer than {} bytes was refused", largest_message);
        connection.send(Json{{"ok", false}, {"error", "message.too_large"}});
        connection.close_after_flush();
    }
    if (!alive) {
        connection.close_after_flush();
    }
}

void Server::handle(Connection& connection, const std::string& line)
{
    if (_control.get() == &connection) {
        handle_request(line);
    }
    else {
        handle_opening(connection, line);
    }
}

void Server::handle_opening(Connection& connection, const std::string& line)
{
    const Json message = Json::parse(line, nullptr, false);
    const auto refuse = [&](const char* error, Json reply = Json::object()) {
        _log.write(LogLevel::info, "a connection was refused: {}", error);
        reply["ok"] = false;
        reply["error"] = error;
        reply["protocol"] = PeerProtocol::newest;
        connection.send(reply);
        connection.close_after_flush();
    };
    if (!message.is_object()) {
        return refuse("message.malformed");
    }
    const auto offered = message.find("protocol");
    if (offered == message.end() || !offered->is_number_integer() || !PeerProtocol::speaks(offered->get<std::int64_t>())) {
        return refuse("protocol.unsupported");
    }
    const PeerProtocol peer(offered->get<int>());
    const Json role = message.value("role", Json());
    const bool control = role == "control";
    if (!control && role != "stream") {
        return refuse("role.unknown");
    }
    if (control && _control) {
        // Whoever is turned away can still say which tuner is in use.
        Json tuner = Json::object();
        identify(tuner, _tuner, peer);
        return refuse("control.busy", std::move(tuner));
    }
    if (!control && !_control) {
        return refuse("stream.no_control");
    }
    if (!control && _stream) {
        return refuse("stream.busy");
    }

    const auto place = std::ranges::find_if(_opening, [&](const auto& other) { return other.get() == &connection; });
    if (place == _opening.end()) {
        return;
    }
    connection.send(Json{{"ok", true}, {"protocol", peer.version()}, {"server", "qvnusbdvb"}});
    if (control) {
        _control_protocol = peer;
    }
    (control ? _control : _stream) = std::move(*place);
    _log.write(LogLevel::info, "a {} connection was accepted", control ? "control" : "stream");
    // Bytes after the opening line are requests on a control connection and not allowed on a stream.
    if (control) {
        while (const auto next = _control->line()) {
            handle_request(*next);
        }
    }
    else if (_stream->has_input()) {
        drop_stream(StreamEnd::unexpected_data);
    }
}

void Server::handle_request(const std::string& line)
{
    const Json message = Json::parse(line, nullptr, false);
    Json reply{{"ok", false}};
    const auto answer = [&](const char* error) {
        if (error != nullptr) {
            _log.write(LogLevel::debug, "a request was refused: {}", error);
            reply["error"] = error;
        }
        else {
            reply["ok"] = true;
        }
        _control->send(reply);
    };
    if (!message.is_object()) {
        return answer("message.malformed");
    }
    if (message.contains("id") && message["id"].is_number_unsigned()) {
        reply["id"] = message["id"];
    }
    const Json command = message.value("command", Json());

    if (command == "info") {
        identify(reply, _tuner, _control_protocol);
        if (_control_protocol.has_capabilities()) {
            describe(reply, _tuner);
        }
        reply["state"] = name_of(_session->state);
        return answer(nullptr);
    }
    if (command == "status") {
        reply["state"] = name_of(_session->state);
        reply["stream_bytes"] = _session->streamed;
        reply["discarded_bytes"] = _session->discarded;
        reply["overflows"] = _session->overflows;
        if (_session->tuned()) {
            const Measures measures = _tuner.measures();
            if (measures.strength_mdbm) {
                reply["strength_mdbm"] = *measures.strength_mdbm;
            }
            if (measures.cnr_mdb) {
                reply["cnr_mdb"] = *measures.cnr_mdb;
            }
            if (measures.quality_percent && _control_protocol.has_quality()) {
                reply["quality_percent"] = *measures.quality_percent;
            }
        }
        return answer(nullptr);
    }
    if (command == "stop") {
        if (_session->tuned()) {
            _tuner.stop();
        }
        if (_session->state != State::removed) {
            _session->state = State::idle;
        }
        return answer(nullptr);
    }
    if (command != "tune") {
        return answer("command.unknown");
    }
    if (_session->state == State::removed) {
        return answer("device.removed");
    }
    const auto request = tune_request(message, _control_protocol);
    if (!request || !std::ranges::contains(_tuner.deliveries(), request->delivery())) {
        reply["field"] = request ? std::string("delivery_system") : request.error();
        return answer("request.invalid");
    }
    const auto tuned = _tuner.tune(*request);
    if (!tuned) {
        const bool removed = tuned.error() == TunerError::removed;
        _session->state = removed ? State::removed : State::failed;
        return answer(removed ? "device.removed" : "tune.failed");
    }
    _session->state = State::tuning;
    _session->demodulator_answered = false;
    _session->failing_since.reset();
    _session->lock_deadline = Clock::now() + _options.lock_timeout;
    _session->next_signal = Clock::now();
    _log.write(LogLevel::info, "tuning {} Hz", request->frequency_hz());
    answer(nullptr);
}

void Server::follow_tuner()
{
    if (!_control || !_session->tuned() || Clock::now() < _session->next_signal) {
        return;
    }
    _session->next_signal = Clock::now() + signal_interval;
    const State before = _session->state;
    const auto signal = _tuner.signal();
    const bool late = Clock::now() >= _session->lock_deadline;
    if (signal || signal.error() != TunerError::failed) {
        _session->failing_since.reset();
    }
    else if (!_session->failing_since) {
        _session->failing_since = Clock::now();
        // The demodulator refuses the read while the tune is still configuring it.
        _log.write(LogLevel::debug, "the tuner did not answer its status yet");
    }
    // One command that times out on a busy machine is not a broken tuner.
    const bool broken = _session->failing_since && Clock::now() - *_session->failing_since >= _options.fault_grace;
    if (signal) {
        _session->demodulator_answered = true;
        if (*signal == Signal::locked) {
            _session->state = State::locked;
        }
        else if (before == State::locked) {
            _session->state = State::tuning;
            _session->lock_deadline = Clock::now() + _options.lock_timeout;
        }
        else if (late) {
            _session->state = State::no_signal;
        }
    }
    else if (signal.error() == TunerError::removed) {
        _session->state = State::removed;
    }
    else if (broken || (late && !_session->demodulator_answered)) {
        // A demodulator that never started is a fault of the tuner, not an empty channel.
        _log.write(LogLevel::warn, "the tuner did not answer its status");
        _session->state = State::failed;
    }

    if (_session->state != before) {
        enter(_session->state);
    }
}

void Server::enter(State state)
{
    _session->state = state;
    _log.write(LogLevel::info, "tuner state: {}", name_of(state));
    if (_control) {
        _control->send(Json{{"event", "state"}, {"state", name_of(state)}});
    }
    if (state == State::failed || state == State::removed) {
        _tuner.stop();
    }
}

void Server::pass_stream()
{
    if (!_session->tuned()) {
        return;
    }
    std::array<std::uint8_t, 188 * 348> buffer;
    // Bounded, so that a fast multiplex cannot keep the connections from being served.
    for (int round = 0; round < 32; ++round) {
        const auto data = _tuner.read(buffer);
        if (!data) {
            // A demodulator that is still starting has nothing to read yet; anything else ends the session.
            if (data.error() != TunerError::not_ready) {
                enter(data.error() == TunerError::removed ? State::removed : State::failed);
            }
            return;
        }
        if (data->overflowed) {
            ++_session->overflows;
            _log.write(LogLevel::warn, "the driver dropped data that was not read in time");
        }
        if (data->length == 0) {
            return;
        }
        if (_stream && _stream->backlog() + data->length > _options.stream_backlog) {
            // The tuner goes on; only the client that cannot keep up is let go.
            drop_stream(StreamEnd::slow_consumer);
        }
        if (_stream) {
            _stream->queue(std::span(buffer).first(data->length));
            _session->streamed += data->length;
            if (!_stream->flush()) {
                drop_stream(StreamEnd::client_left);
            }
        }
        else {
            _session->discarded += data->length;
        }
    }
}

void Server::drop_stream(StreamEnd reason)
{
    if (!_stream) {
        return;
    }
    const char* const code = [reason] {
        switch (reason) {
        case StreamEnd::client_left: return "client_left";
        case StreamEnd::unexpected_data: return "unexpected_data";
        case StreamEnd::slow_consumer: return "slow_consumer";
        }
        std::unreachable();
    }();
    _log.write(LogLevel::info, "the stream connection is closed: {}", code);
    _stream.reset();
    if (_control) {
        _control->send(Json{{"event", "stream.closed"}, {"reason", code}});
    }
}

void Server::drop_control(const char* reason)
{
    if (!_control) {
        return;
    }
    _log.write(LogLevel::info, "the control connection is closed: {}", reason);
    // A tuner nobody asks for is not left running.
    if (_session->tuned()) {
        _tuner.stop();
    }
    const bool removed = _session->state == State::removed;
    *_session = Session{};
    if (removed) {
        _session->state = State::removed;
    }
    _control.reset();
    _stream.reset();
}

}  // namespace qvn::bridge
