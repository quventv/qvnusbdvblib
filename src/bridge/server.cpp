// SPDX-License-Identifier: GPL-2.0-only
#include "server.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <expected>
#include <format>
#include <memory>
#include <optional>
#include <poll.h>
#include <span>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

namespace qvn::bridge {
namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;

constexpr std::size_t opening_places = 4;
constexpr std::size_t control_backlog = 64U * 1024U;
constexpr auto signal_interval = std::chrono::milliseconds(50);
// A tuned tuner is drained often, an idle one rarely.
constexpr int tuned_wait_ms = 2;
constexpr int idle_wait_ms = 20;
// Bounded, so a fast multiplex cannot starve connections.
constexpr int reads_per_turn = 32;
// About 64 KiB at most for each read.
constexpr std::size_t packets_per_read = 348;
constexpr int accept_backlog = 8;
constexpr int send_buffer_bytes = 256 * 1024;
constexpr std::size_t read_chunk = 4096;
// Files and sockets are made for their owner alone.
constexpr mode_t owner_only_umask = 0177;
constexpr mode_t owner_only_file = 0600;
constexpr std::uint64_t highest_plp = 255;

constexpr std::uint32_t lowest_frequency = 42'000'000;
constexpr std::uint32_t highest_frequency = 1'002'000'000;
constexpr std::uint32_t lowest_symbol_rate = 100'000;
constexpr std::uint32_t highest_symbol_rate = 12'000'000;
constexpr std::array<std::uint32_t, 6> bandwidths{1'712'000, 5'000'000, 6'000'000, 7'000'000, 8'000'000, 10'000'000};
constexpr auto request_fields = std::to_array<std::string_view>({"id", "command", "delivery_system", "frequency_hz", "bandwidth_hz", "symbol_rate", "plp"});

LogLevel level_of(Server::State state) noexcept
{
    using State = Server::State;
    switch (state) {
    case State::failed: return LogLevel::error;
    case State::removed: return LogLevel::warn;
    case State::idle:
    case State::tuning:
    case State::locked:
    case State::no_signal: return LogLevel::info;
    }
    std::unreachable();
}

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
        usb = Json{{"vendor", identifier_of(capabilities.vendor_id)}, {"product", identifier_of(capabilities.product_id)},
                   {"bus", capabilities.bus ? Json(*capabilities.bus) : Json(nullptr)},
                   {"port_path", capabilities.port_path.empty() ? Json(nullptr) : Json(capabilities.port_path)},
                   {"serial", capabilities.serial ? Json(*capabilities.serial) : Json(nullptr)}};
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

/// @return The name of the file a path ends in, without the folders of the person who owns them.
std::string file_name_of(const std::string& path)
{
    return std::filesystem::path(path).filename().string();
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
    Held(Held&& other) noexcept : _descriptor(other.take()) {}
    Held& operator=(Held&&) = delete;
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

/// @return The unsigned number a message holds in a field, or nothing when the field is absent, is not one, or lies outside the range.
std::optional<std::uint64_t> number_in(const Json& message, const std::string& field, std::uint64_t lowest, std::uint64_t highest)
{
    const auto found = message.find(field);
    if (found == message.end() || !found->is_number_unsigned()) {
        return std::nullopt;
    }
    const auto value = found->get<std::uint64_t>();
    return value < lowest || value > highest ? std::nullopt : std::optional(value);
}

/// @return The frequency a message names, or the name of the field if it is wrong.
std::expected<std::uint32_t, std::string> frequency_of(const Json& message)
{
    const auto frequency = number_in(message, "frequency_hz", lowest_frequency, highest_frequency);
    if (!frequency) {
        return std::unexpected("frequency_hz");
    }
    return static_cast<std::uint32_t>(*frequency);
}

/// @return A terrestrial tune from a message, or the name of the field that is wrong.
std::expected<TuneRequest, std::string> terrestrial_request(const Json& message, const DeliveryRow& row, std::uint32_t frequency)
{
    if (message.contains("symbol_rate")) {
        return std::unexpected("symbol_rate");
    }
    const auto bandwidth = number_in(message, "bandwidth_hz", bandwidths.front(), bandwidths.back());
    if (!bandwidth || !std::ranges::contains(bandwidths, *bandwidth)) {
        return std::unexpected("bandwidth_hz");
    }
    TerrestrialTune tune{.delivery = row.delivery, .frequency_hz = frequency, .bandwidth_hz = static_cast<std::uint32_t>(*bandwidth), .plp = std::nullopt};
    if (message.contains("plp")) {
        // A pipe named for a system without pipes is refused.
        const auto plp = number_in(message, "plp", 0, highest_plp);
        if (!row.pipes || !plp) {
            return std::unexpected("plp");
        }
        tune.plp = static_cast<std::uint8_t>(*plp);
    }
    return TuneRequest(tune);
}

/// @return A cable tune from a message, or the name of the field that is wrong.
std::expected<TuneRequest, std::string> cable_request(const Json& message, std::uint32_t frequency)
{
    if (message.contains("bandwidth_hz")) {
        return std::unexpected("bandwidth_hz");
    }
    const auto rate = number_in(message, "symbol_rate", lowest_symbol_rate, highest_symbol_rate);
    if (!rate) {
        return std::unexpected("symbol_rate");
    }
    // A cable tune has no pipe to carry one.
    if (message.contains("plp")) {
        return std::unexpected("plp");
    }
    return TuneRequest(CableTune{.frequency_hz = frequency, .symbol_rate = static_cast<std::uint32_t>(*rate)});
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
    case TuneShape::cable: return cable_request(message, *frequency);
    }
    std::unreachable();
}

/// @return The address of a path, or why the path cannot be one.
std::expected<sockaddr_un, std::string> address_of(const std::string& path)
{
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (path.empty() || path.size() >= sizeof(address.sun_path)) {
        return std::unexpected("the socket path is empty or too long");
    }
    std::memcpy(address.sun_path, path.data(), path.size());
    return address;
}

/// @return The lock file of a path, held, or why it cannot be had.
std::expected<Held, std::string> take_lock(const std::string& path)
{
    // The file stays: two servers must lock one file.
    const std::string lock_path = path + ".lock";
    Held lock(::open(lock_path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, owner_only_file));
    if (lock.get() < 0) {
        return std::unexpected("cannot listen on " + file_name_of(path) + ": " + last_error());
    }
    if (::flock(lock.get(), LOCK_EX | LOCK_NB) != 0) {
        return std::unexpected(errno == EWOULDBLOCK ? "another server is listening on " + file_name_of(path)
                                                    : "cannot lock " + file_name_of(lock_path) + ": " + last_error());
    }
    return lock;
}

/// @return Nothing once the path holds no socket a server uses, or why it does.
std::expected<void, std::string> clear_leftover(const Log& log, const std::string& path, const sockaddr_un& address)
{
    struct stat existing{};
    if (::lstat(path.c_str(), &existing) != 0) {
        return {};
    }
    if (!S_ISSOCK(existing.st_mode)) {
        return std::unexpected(file_name_of(path) + " exists and is not a socket");
    }
    const int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
    const bool answered = probe >= 0 && ::connect(probe, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    // Only a refusal means that nobody listens.
    const bool abandoned = !answered && errno == ECONNREFUSED;
    const std::string reason = answered || abandoned ? std::string() : last_error();
    if (probe >= 0) {
        ::close(probe);
    }
    if (answered) {
        return std::unexpected("another server is listening on " + file_name_of(path));
    }
    if (!abandoned) {
        return std::unexpected("cannot tell whether " + file_name_of(path) + " is in use: " + reason);
    }
    log.write(LogLevel::info, "replacing the socket left at {}", file_name_of(path));
    ::unlink(path.c_str());
    return {};
}

/// @return A listening, non-blocking descriptor on the path, or why there is none.
std::expected<int, std::string> bind_listener(const std::string& path, const sockaddr_un& address)
{
    const int listener = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0) {
        return std::unexpected("socket: " + last_error());
    }
    // Created for its owner alone, never open to others.
    const mode_t previous = ::umask(owner_only_umask);
    const bool bound = ::bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0;
    const std::string failure = bound ? std::string() : last_error();
    ::umask(previous);
    if (!bound || ::listen(listener, accept_backlog) != 0 || !set_non_blocking(listener)) {
        const std::string reason = bound ? last_error() : failure;
        ::close(listener);
        if (bound) {
            ::unlink(path.c_str());
        }
        return std::unexpected("cannot listen on " + file_name_of(path) + ": " + reason);
    }
    return listener;
}

}  // namespace

/// What the one client is doing with the tuner.
struct Server::Session {
    State state = State::idle;
    Clock::time_point lock_deadline{};
    Clock::time_point next_signal{};
    bool demodulator_answered = false;
    /// Whether the demodulator sees a carrier, once it has said so since the last tune.
    std::optional<bool> carrier;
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
    Connection(int descriptor, Clock::time_point opened) noexcept : _descriptor(descriptor), _opened(opened) {}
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
        std::array<char, read_chunk> buffer;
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
    const auto address = address_of(path);
    if (!address) {
        return std::unexpected(address.error());
    }
    auto lock = take_lock(path);
    if (!lock) {
        return std::unexpected(lock.error());
    }
    if (const auto cleared = clear_leftover(log, path, *address); !cleared) {
        return std::unexpected(cleared.error());
    }
    const auto listener = bind_listener(path, *address);
    if (!listener) {
        return std::unexpected(listener.error());
    }
    log.write(LogLevel::info, "listening on {}", file_name_of(path));
    return std::unique_ptr<Server>(new Server(log, tuner, std::move(options), *listener, lock->take()));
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
    // Released last, so no server touches the path meanwhile.
    ::close(_lock);
}

bool Server::run(const std::stop_token& stop)
{
    bool serving = true;
    // The client reads the removal before the server ends.
    const auto gone = [&] {
        return _options.ends_with_device && _session->state == State::removed && (!_control || _control->backlog() == 0);
    };
    while (serving && !stop.stop_requested() && !gone()) {
        auto watched = this->watched();
        if (!wait_for(watched)) {
            serving = false;
            continue;
        }
        read_ready(watched);
        follow_tuner();
        pass_stream();
        notice_removal();
        flush_connections();
    }
    drop_control("the server is stopping");
    return serving;
}

std::vector<pollfd> Server::watched() const
{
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
    return watched;
}

bool Server::wait_for(std::vector<pollfd>& watched)
{
    const int wait = _session->tuned() ? tuned_wait_ms : idle_wait_ms;
    if (::poll(watched.data(), static_cast<nfds_t>(watched.size()), wait) < 0 && errno != EINTR) {
        _log.write(LogLevel::error, "poll: {}", last_error());
        return false;
    }
    return true;
}

void Server::read_ready(const std::vector<pollfd>& watched)
{
    const auto ready = [&](const Connection& connection) {
        return std::ranges::any_of(watched, [&](const pollfd& entry) {
            return entry.fd == connection.descriptor() && (entry.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
        });
    };

    // Read existing connections first, so departed clients free places.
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
}

void Server::notice_removal()
{
    // A tuned tuner reports removal; an idle one is asked.
    if (!_session->tuned() && _session->state != State::removed && !_tuner.present()) {
        enter(State::removed);
    }
}

void Server::flush_connections()
{
    if (_control && (!_control->flush() || _control->closing())) {
        drop_control(_control->overlong() ? "a message was too long" : "the client left");
    }
    if (_control && _control->backlog() > control_backlog) {
        _log.write(LogLevel::warn, "the control client left {} bytes unread and is dropped", _control->backlog());
        drop_control("the control client does not read");
    }
    if (_stream && !_stream->flush()) {
        drop_stream(StreamEnd::client_left);
    }
    std::erase_if(_opening, [this](const std::unique_ptr<Connection>& connection) {
        if (!connection) {
            return true;
        }
        const bool gone = !connection->flush() || connection->closing();
        return gone || _options.clock() - connection->opened() > _options.opening_limit;
    });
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
    // The socket default holds few packets; a multiplex needs more.
    const int send_buffer = send_buffer_bytes;
    if (::setsockopt(descriptor, SOL_SOCKET, SO_SNDBUF, &send_buffer, sizeof(send_buffer)) != 0) {
        _log.write(LogLevel::debug, "the send buffer keeps its size: {}", last_error());
    }
    if (_opening.size() >= opening_places) {
        _log.write(LogLevel::warn, "a connection was refused: too many are waiting to say who they are");
        ::close(descriptor);
        return;
    }
    if (!set_non_blocking(descriptor)) {
        _log.write(LogLevel::warn, "a connection was refused: it cannot be made non-blocking: {}", last_error());
        ::close(descriptor);
        return;
    }
    _opening.push_back(std::make_unique<Connection>(descriptor, _options.clock()));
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

/// A client's opening line, read and answered: refused with the reason, or taken in as the control or the stream.
class Server::Admission final {
public:
    Admission(Server& server, Connection& connection) noexcept : _server(server), _connection(connection) {}

    /// @param line The opening line the connection sent.
    void run(const std::string& line)
    {
        const Json message = Json::parse(line, nullptr, false);
        if (const auto opening = read(message)) {
            admit(*opening);
        }
    }

private:
    /// What a well-formed opening asks for.
    struct Opening {
        PeerProtocol peer;
        bool control;
    };

    void refuse(const char* error, Json reply = Json::object())
    {
        _server._log.write(LogLevel::info, "a connection was refused: {}", error);
        reply["ok"] = false;
        reply["error"] = error;
        reply["protocol"] = PeerProtocol::newest;
        _connection.send(reply);
        _connection.close_after_flush();
    }

    /// @return What the opening asks for, or nothing after the refusal it was answered with.
    [[nodiscard]] std::optional<Opening> read(const Json& message)
    {
        if (!message.is_object()) {
            refuse("message.malformed");
            return std::nullopt;
        }
        const auto offered = message.find("protocol");
        if (offered == message.end() || !offered->is_number_integer() || !PeerProtocol::speaks(offered->get<std::int64_t>())) {
            refuse("protocol.unsupported");
            return std::nullopt;
        }
        const PeerProtocol peer(offered->get<int>());
        const Json role = message.value("role", Json());
        const bool control = role == "control";
        if (!control && role != "stream") {
            refuse("role.unknown");
            return std::nullopt;
        }
        if (control && _server._control) {
            // A refused client learns which tuner is in use.
            Json tuner = Json::object();
            identify(tuner, _server._tuner, peer);
            refuse("control.busy", std::move(tuner));
            return std::nullopt;
        }
        if (!control && !_server._control) {
            refuse("stream.no_control");
            return std::nullopt;
        }
        if (!control && _server._stream) {
            refuse("stream.busy");
            return std::nullopt;
        }
        return Opening{peer, control};
    }

    void admit(const Opening& opening)
    {
        auto& opened = _server._opening;
        const auto place = std::ranges::find_if(opened, [&](const auto& other) { return other.get() == &_connection; });
        if (place == opened.end()) {
            return;
        }
        _connection.send(Json{{"ok", true}, {"protocol", opening.peer.version()}, {"server", "qvnusbdvb"}});
        if (opening.control) {
            _server._control_protocol = opening.peer;
        }
        (opening.control ? _server._control : _server._stream) = std::move(*place);
        _server._log.write(LogLevel::info, "a {} connection was accepted", opening.control ? "control" : "stream");
        // Control reads them as requests; a stream refuses them.
        if (opening.control) {
            while (const auto next = _server._control->line()) {
                _server.handle_request(*next);
            }
        }
        else if (_server._stream->has_input()) {
            _server.drop_stream(StreamEnd::unexpected_data);
        }
    }

    Server& _server;
    Connection& _connection;
};

void Server::handle_opening(Connection& connection, const std::string& line)
{
    Admission(*this, connection).run(line);
}

/// One request of the control client, answered by the command it names.
class Server::Request final {
public:
    Request(Server& server, const std::string& line) : _server(server), _message(Json::parse(line, nullptr, false)) {}

    void run()
    {
        if (!_message.is_object()) {
            return answer("message.malformed");
        }
        if (_message.contains("id") && _message["id"].is_number_unsigned()) {
            _reply["id"] = _message["id"];
        }
        const Json command = _message.value("command", Json());
        for (const auto& [name, handler] : commands) {
            if (command.is_string() && command.get_ref<const std::string&>() == name) {
                return (this->*handler)();
            }
        }
        answer("command.unknown");
    }

private:
    using Handler = void (Request::*)();

    /// Answers that the request was refused, and why.
    void answer(const char* error)
    {
        _server._log.write(LogLevel::debug, "a request was refused: {}", error);
        _reply["error"] = error;
        _server._control->send(_reply);
    }

    /// Answers that the request was carried out.
    void succeed()
    {
        _reply["ok"] = true;
        _server._control->send(_reply);
    }

    void info()
    {
        identify(_reply, _server._tuner, _server._control_protocol);
        if (_server._control_protocol.has_capabilities()) {
            describe(_reply, _server._tuner);
        }
        _reply["state"] = name_of(_server._session->state);
        succeed();
    }

    void status()
    {
        Session& session = *_server._session;
        _reply["state"] = name_of(session.state);
        _reply["stream_bytes"] = session.streamed;
        _reply["discarded_bytes"] = session.discarded;
        _reply["overflows"] = session.overflows;
        if (session.tuned()) {
            const Measures measures = _server._tuner.measures();
            if (measures.strength_mdbm) {
                _reply["strength_mdbm"] = *measures.strength_mdbm;
            }
            if (measures.cnr_mdb) {
                _reply["cnr_mdb"] = *measures.cnr_mdb;
            }
            if (measures.quality_percent && _server._control_protocol.has_quality()) {
                _reply["quality_percent"] = *measures.quality_percent;
            }
            if (session.carrier && _server._control_protocol.has_carrier()) {
                _reply["carrier"] = *session.carrier;
            }
        }
        succeed();
    }

    void stop()
    {
        Session& session = *_server._session;
        if (session.tuned()) {
            _server._tuner.stop();
            _server.tell_carried("by the client");
        }
        if (session.state != State::removed) {
            session.state = State::idle;
        }
        succeed();
    }

    void tune()
    {
        Session& session = *_server._session;
        if (session.state == State::removed) {
            _server._log.write(LogLevel::warn, "a tune was asked of a tuner that was removed");
            return answer("device.removed");
        }
        const auto request = tune_request(_message, _server._control_protocol);
        if (!request || !std::ranges::contains(_server._tuner.deliveries(), request->delivery())) {
            _reply["field"] = request ? std::string("delivery_system") : request.error();
            // The name of an unknown field is the client's text.
            _server._log.write(LogLevel::info, "a tune request was refused as invalid");
            return answer("request.invalid");
        }
        const auto tuned = _server._tuner.tune(*request);
        if (!tuned) {
            const bool removed = tuned.error() == TunerError::removed;
            if (removed) {
                _server._log.write(LogLevel::warn, "the tuner was gone when {} Hz was asked for", request->frequency_hz());
            }
            else {
                _server._log.write(LogLevel::warn, "the tuner refused to tune {} Hz", request->frequency_hz());
            }
            // A refused retune leaves no tuner running.
            if (session.tuned()) {
                _server._tuner.stop();
            }
            session.state = removed ? State::removed : State::failed;
            return answer(removed ? "device.removed" : "tune.failed");
        }
        session.state = State::tuning;
        session.demodulator_answered = false;
        session.carrier.reset();
        session.failing_since.reset();
        session.lock_deadline = _server._options.clock() + _server._options.lock_timeout;
        session.next_signal = _server._options.clock();
        _server._log.write(LogLevel::info, "tuning {} Hz", request->frequency_hz());
        succeed();
    }

    static constexpr std::array<std::pair<std::string_view, Handler>, 4> commands{{
        {"info", &Request::info}, {"status", &Request::status}, {"stop", &Request::stop}, {"tune", &Request::tune}}};

    Server& _server;
    const Json _message;
    Json _reply{{"ok", false}};
};

void Server::handle_request(const std::string& line)
{
    Request(*this, line).run();
}

bool Server::track_status_failure(const std::expected<Signal, TunerError>& signal)
{
    if (signal || signal.error() != TunerError::failed) {
        _session->failing_since.reset();
    }
    else if (!_session->failing_since) {
        _session->failing_since = _options.clock();
        // The demodulator refuses reads while it is configured.
        _log.write(LogLevel::debug, "the tuner did not answer its status yet");
    }
    // One timeout on a busy machine is no fault.
    return _session->failing_since && _options.clock() - *_session->failing_since >= _options.fault_grace;
}

void Server::follow_tuner()
{
    if (!_control || !_session->tuned() || _options.clock() < _session->next_signal) {
        return;
    }
    _session->next_signal = _options.clock() + signal_interval;
    const State before = _session->state;
    const auto signal = _tuner.signal();
    const bool late = _options.clock() >= _session->lock_deadline;
    const bool broken = track_status_failure(signal);
    if (signal) {
        _session->demodulator_answered = true;
        _session->carrier = *signal != Signal::none;
        if (*signal == Signal::locked) {
            _session->state = State::locked;
        }
        else if (before == State::locked) {
            _session->state = State::tuning;
            _session->lock_deadline = _options.clock() + _options.lock_timeout;
        }
        else if (late) {
            _session->state = State::no_signal;
        }
    }
    else if (signal.error() == TunerError::removed) {
        _session->state = State::removed;
    }
    else if (broken || (late && !_session->demodulator_answered)) {
        // A demodulator that never started is a tuner fault.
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
    _log.write(level_of(state), "tuner state: {}", name_of(state));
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
    std::array<std::uint8_t, transport_packet_size * packets_per_read> buffer;
    for (int round = 0; round < reads_per_turn; ++round) {
        const auto data = _tuner.read(buffer);
        if (!data) {
            // A starting demodulator has nothing yet; others end the session.
            if (data.error() != TunerError::not_ready) {
                if (data.error() != TunerError::removed) {
                    _log.write(LogLevel::warn, "reading the tuner failed after {} bytes streamed", _session->streamed);
                }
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
            // The tuner goes on; the slow client is dropped.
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
    _log.write(reason == StreamEnd::slow_consumer ? LogLevel::warn : LogLevel::info, "the stream connection is closed: {}", code);
    _stream.reset();
    if (_control) {
        _control->send(Json{{"event", "stream.closed"}, {"reason", code}});
    }
}

void Server::tell_carried(std::string_view how) const
{
    _log.write(LogLevel::info, "tuning stopped {}: {} bytes streamed, {} discarded, {} overflows", how, _session->streamed, _session->discarded,
               _session->overflows);
}

void Server::drop_control(const char* reason)
{
    if (!_control) {
        return;
    }
    _log.write(LogLevel::info, "the control connection is closed: {}", reason);
    // A tuner nobody asks for is not left running.
    if (_session->tuned()) {
        tell_carried("with its connection");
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
