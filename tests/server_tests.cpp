// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The protocol of the local socket bridge against a scripted tuner. One case per argument.

#include "support/bridge_client.hpp"
#include "support/captured_error.hpp"
#include "support/check.hpp"
#include "support/temporary_folder.hpp"

#include "bridge/server.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

using namespace std::chrono_literals;
using nlohmann::json;
using qvn::bridge::Server;
using qvn::bridge::ServerOptions;
using qvn::bridge::Signal;
using qvn::bridge::TunerError;
using qvn::testing::BridgeClient;
using qvn::testing::check;
using qvn::testing::eventually;

namespace {

const qvn::Log quiet(qvn::LogLevel::error);

/// A tuner that does what the case tells it, delivering a counter as its stream.
class ScriptedTuner final : public qvn::bridge::Tuner {
public:
    std::atomic<Signal> reception = Signal::locked;
    /// Whether the driver states a strength and a noise ratio.
    std::atomic<bool> measuring = false;
    std::atomic<int> signal_error = -1;
    std::atomic<int> tune_error = -1;
    std::atomic<int> read_error = -1;
    std::atomic<std::size_t> chunk = 188 * 10;
    std::atomic<bool> streaming = false;
    std::atomic<std::uint32_t> tuned_hz = 0;
    /// The pipe of the last tune, or -1 when it named none.
    std::atomic<int> tuned_plp = -1;
    std::atomic<int> stops = 0;
    std::atomic<std::uint64_t> read_bytes = 0;
    /// Whether the tuner receives DVB-T2 beside DVB-T.
    std::atomic<bool> second_generation = true;
    std::atomic<bool> attached = true;

    std::string name() const override { return "Scripted tuner"; }

    std::vector<qvn::bridge::Delivery> deliveries() const override
    {
        using qvn::bridge::Delivery;
        return second_generation ? std::vector{Delivery::dvbt, Delivery::dvbt2} : std::vector{Delivery::dvbt};
    }

    bool present() override { return attached; }

    std::expected<void, TunerError> tune(const qvn::bridge::TuneRequest& request) override
    {
        if (tune_error >= 0) {
            return std::unexpected(static_cast<TunerError>(tune_error.load()));
        }
        tuned_hz = request.frequency_hz;
        tuned_plp = request.plp ? int{*request.plp} : -1;
        streaming = true;
        return {};
    }

    std::expected<Signal, TunerError> signal() override
    {
        if (signal_error >= 0) {
            return std::unexpected(static_cast<TunerError>(signal_error.load()));
        }
        return reception.load();
    }

    qvn::bridge::Measures measures() override
    {
        return measuring ? qvn::bridge::Measures{-42'000, 25'500} : qvn::bridge::Measures{};
    }

    std::expected<qvn::bridge::TunerData, TunerError> read(std::span<std::uint8_t> buffer) override
    {
        if (read_error >= 0) {
            return std::unexpected(static_cast<TunerError>(read_error.load()));
        }
        const auto now = std::chrono::steady_clock::now();
        if (!streaming || reception != Signal::locked || now < _next) {
            return qvn::bridge::TunerData{};
        }
        _next = now + 1ms;
        const std::size_t length = std::min(buffer.size(), chunk.load());
        for (std::size_t index = 0; index < length; ++index) {
            buffer[index] = static_cast<std::uint8_t>(_counter++ % 251);
        }
        read_bytes += length;
        return qvn::bridge::TunerData{length, false};
    }

    void stop() override
    {
        streaming = false;
        ++stops;
    }

private:
    std::chrono::steady_clock::time_point _next{};
    std::uint64_t _counter = 0;
};

/// A folder for the socket, removed with the case. Short, because socket paths are.
class Folder final {
public:
    [[nodiscard]] std::filesystem::path socket() const { return _folder.path() / "bridge.sock"; }

private:
    qvn::testing::TemporaryFolder _folder{"/tmp/qvnb"};
};

/// A server running on its own thread over a scripted tuner.
struct Running {
    Folder folder;
    ScriptedTuner tuner;
    std::unique_ptr<Server> server;
    std::jthread thread;

    explicit Running(std::chrono::milliseconds lock_timeout = 5s, std::size_t backlog = 4U * 1024U * 1024U,
                     std::chrono::milliseconds fault_grace = 2s, const qvn::Log& log = quiet)
    {
        auto listening = Server::listen(log, tuner, ServerOptions{folder.socket(), lock_timeout, backlog, fault_grace});
        check(listening.has_value(), "the server to listen");
        server = std::move(*listening);
        thread = std::jthread([this](const std::stop_token& stop) { server->run(stop); });
    }

    [[nodiscard]] std::unique_ptr<BridgeClient> open(std::string_view role, std::string_view expected_error = {}) const
    {
        auto client = std::make_unique<BridgeClient>(folder.socket());
        client->send(json{{"protocol", 2}, {"role", role}});
        const auto reply = client->receive();
        check(reply.has_value(), "an answer to the opening");
        if (reply) {
            if (expected_error.empty()) {
                check(reply->value("ok", false) && reply->value("protocol", 0) == 2, "an accepted opening with the protocol version");
            }
            else {
                check(!reply->value("ok", true) && reply->value("error", std::string()) == expected_error,
                      std::string("the refusal ") + std::string(expected_error) + ", got " + reply->dump());
            }
        }
        return client;
    }
};

json ask(BridgeClient& control, const json& request)
{
    control.send(request);
    while (auto reply = control.receive()) {
        if (reply->contains("ok")) {
            return *reply;
        }
    }
    return json::object();
}

json tune_message(std::uint32_t frequency = 498'000'000)
{
    return {{"id", 7}, {"command", "tune"}, {"delivery_system", "DVBT"}, {"frequency_hz", frequency}, {"bandwidth_hz", 8'000'000}};
}

void openings()
{
    Running running;
    for (const auto& [message, error] : std::initializer_list<std::pair<std::string, std::string>>{
             {R"({"protocol":3,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":"2","role":"control"})", "protocol.unsupported"},
             {R"({"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":1,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":2,"role":"admin"})", "role.unknown"},
             {R"({"protocol":2})", "role.unknown"},
             {R"([1,"control"])", "message.malformed"},
             {"not json", "message.malformed"},
             {R"({"protocol":2,"role":"stream"})", "stream.no_control"}}) {
        BridgeClient client(running.folder.socket());
        client.send_text(message + "\n");
        const auto reply = client.receive();
        check(reply && reply->value("error", std::string()) == error, message + " to be refused as " + error);
        check(client.closed_by_server(), "the refused connection to be closed");
    }
    const auto control = running.open("control");
    const auto second = running.open("control", "control.busy");
    const auto stream = running.open("stream");
    const auto other_stream = running.open("stream", "stream.busy");
    check(ask(*control, {{"command", "info"}}).value("name", std::string()) == "Scripted tuner", "the first client to keep working");
}

void refused_requests()
{
    Running running;
    const auto control = running.open("control");
    const auto refused = [&](const std::string& line, const std::string& error) {
        control->send_text(line + "\n");
        const auto reply = control->receive();
        check(reply && !reply->value("ok", true) && reply->value("error", std::string()) == error,
              line.substr(0, 80) + " to be refused as " + error + ", got " + (reply ? reply->dump() : "nothing"));
    };
    refused("{", "message.malformed");
    refused("", "message.malformed");
    refused("42", "message.malformed");
    refused(std::string("\x00\xff\x01{}", 5), "message.malformed");
    refused(std::string(2000, '['), "message.malformed");
    refused(std::string(1000, '[') + std::string(1000, ']'), "message.malformed");
    refused("{}", "command.unknown");
    refused(R"({"command":42})", "command.unknown");
    refused(R"({"command":"format_disk"})", "command.unknown");
    check(running.tuner.tuned_hz == 0 && running.tuner.stops == 0, "nothing to have reached the tuner");
    check(ask(*control, {{"command", "info"}}).value("ok", false), "the connection to survive all of it");
}

void refused_tunes()
{
    Running running;
    const auto control = running.open("control");
    const auto refused = [&](json message, const std::string& field) {
        const json reply = ask(*control, message);
        check(reply.value("error", std::string()) == "request.invalid" && reply.value("field", std::string()) == field,
              message.dump() + " to be refused for " + field + ", got " + reply.dump());
    };
    const auto with = [](const std::string& key, const json& value) {
        json message = tune_message();
        message[key] = value;
        return message;
    };
    const auto without = [](const std::string& key) {
        json message = tune_message();
        message.erase(key);
        return message;
    };
    refused(without("delivery_system"), "delivery_system");
    refused(with("delivery_system", "DVBS2"), "delivery_system");
    refused(without("frequency_hz"), "frequency_hz");
    refused(with("frequency_hz", -498000000), "frequency_hz");
    refused(with("frequency_hz", 498000000.5), "frequency_hz");
    refused(with("frequency_hz", "498000000"), "frequency_hz");
    refused(with("frequency_hz", 41999999), "frequency_hz");
    refused(with("frequency_hz", 1002000001), "frequency_hz");
    refused(with("frequency_hz", 4294967296ULL + 498000000ULL), "frequency_hz");
    refused(with("bandwidth_hz", 9000000), "bandwidth_hz");
    refused(without("bandwidth_hz"), "bandwidth_hz");
    refused(with("frequncy_hz", 1), "frequncy_hz");
    refused(with("plp", 0), "plp");
    const auto t2 = [&](const json& plp) {
        json message = with("delivery_system", "DVBT2");
        message["plp"] = plp;
        return message;
    };
    for (const json& plp : {json(256), json(-1), json(1.0), json("1"), json(nullptr), json(true), json(4294967296ULL)}) {
        refused(t2(plp), "plp");
    }
    check(running.tuner.tuned_hz == 0, "no invalid request to reach the tuner");
    for (const int plp : {0, 255}) {
        check(ask(*control, t2(plp)).value("ok", false) && running.tuner.tuned_plp == plp, "pipe " + std::to_string(plp));
    }
    check(ask(*control, with("delivery_system", "DVBT2")).value("ok", false) && running.tuner.tuned_plp == -1, "no pipe when none is named");
}

void oversized_message()
{
    Running running;
    const auto control = running.open("control");
    control->send_text(std::string(qvn::bridge::largest_message + 10, 'a'));
    const auto reply = control->receive();
    check(reply && reply->value("error", std::string()) == "message.too_large", "the message to be refused as too large");
    check(control->closed_by_server(), "the connection to be closed");
    const auto again = running.open("control");
    // A megabyte without a newline must not be kept.
    again->send_text(std::string(1U << 20, 'b'));
    check(again->closed_by_server(), "a flood to be cut");
    const auto after = running.open("control");
}

void tune_lock_and_stream()
{
    Running running;
    const auto control = running.open("control");
    const auto stream = running.open("stream");
    const json reply = ask(*control, tune_message(522'000'000));
    check(reply.value("ok", false) && reply.value("id", 0) == 7, "the tune to be accepted with its id");
    check(control->receive_until("state", "locked").has_value(), "a locked event");
    check(running.tuner.tuned_hz == 522'000'000, "the frequency to reach the tuner");
    const std::vector<std::uint8_t> bytes = stream->read(100'000);
    bool ordered = bytes.size() == 100'000;
    for (std::size_t index = 1; ordered && index < bytes.size(); ++index) {
        ordered = bytes[index] == (bytes[index - 1] + 1) % 251;
    }
    check(ordered, "the stream whole and in order");
    check(ask(*control, {{"command", "status"}}).value("stream_bytes", 0ULL) >= 100'000, "the bytes to be counted");
    check(ask(*control, {{"command", "stop"}}).value("ok", false), "the stop");
    check(running.tuner.stops == 1 && !running.tuner.streaming, "the tuner to be stopped");
    check(ask(*control, {{"command", "status"}}).value("state", std::string()) == "idle", "an idle state");
}

void no_signal_then_lock_then_loss()
{
    Running running(150ms);
    running.tuner.reception = Signal::none;
    const auto control = running.open("control");
    const auto started = std::chrono::steady_clock::now();
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "no_signal").has_value(), "no signal to be reported");
    check(std::chrono::steady_clock::now() - started >= 150ms, "after the lock time limit and not before");
    running.tuner.reception = Signal::locked;
    check(control->receive_until("state", "locked").has_value(), "a signal that arrives later to be reported");
    running.tuner.reception = Signal::carrier;
    check(control->receive_until("state", "tuning").has_value(), "a lost lock to be reported");
    check(control->receive_until("state", "no_signal").has_value(), "and then no signal");
}

void tuner_that_does_not_start()
{
    Running running(150ms);
    running.tuner.signal_error = static_cast<int>(TunerError::not_ready);
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "failed").has_value(), "a demodulator that never starts to be a failure, not an empty channel");
    check(running.tuner.stops == 1, "the tuner to be stopped");
    running.tuner.signal_error = -1;
    running.tuner.tune_error = static_cast<int>(TunerError::failed);
    check(ask(*control, tune_message()).value("error", std::string()) == "tune.failed", "a refused tune to say so");
    running.tuner.tune_error = -1;
    check(ask(*control, tune_message()).value("ok", false), "a later tune to be tried again");
    check(control->receive_until("state", "locked").has_value(), "and to lock");
}

void removal()
{
    Running running;
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "locked").has_value(), "the lock");
    running.tuner.signal_error = static_cast<int>(TunerError::removed);
    check(control->receive_until("state", "removed").has_value(), "the removal to be reported");
    check(ask(*control, tune_message()).value("error", std::string()) == "device.removed", "no tune on a removed device");
    check(ask(*control, {{"command", "stop"}}).value("ok", false), "a stop to be accepted");
    control->close();
    const auto again = running.open("control");
    check(ask(*again, {{"command", "info"}}).value("state", std::string()) == "removed", "a new client to be told the device is gone");
}

void measures_while_tuned()
{
    Running running;
    running.tuner.measuring = true;
    const auto control = running.open("control");
    const auto status = [&] { return ask(*control, {{"command", "status"}}); };
    check(!status().contains("strength_mdbm") && !status().contains("cnr_mdb"), "no measure before a tune");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(status().value("strength_mdbm", 0) == -42'000 && status().value("cnr_mdb", 0) == 25'500, "the measures of the driver");
    running.tuner.measuring = false;
    check(!status().contains("strength_mdbm") && !status().contains("cnr_mdb"), "no field where the driver states none");
    running.tuner.measuring = true;
    check(ask(*control, {{"command", "stop"}}).value("ok", false), "the stop");
    check(!status().contains("strength_mdbm"), "no measure after the stop");
}

void ends_with_its_device()
{
    Folder folder;
    ScriptedTuner tuner;
    auto listening = Server::listen(quiet, tuner, ServerOptions{.socket = folder.socket(), .ends_with_device = true});
    check(listening.has_value(), "the server to listen");
    std::atomic<int> ended = -1;
    std::jthread thread([&](const std::stop_token& stop) { ended = (*listening)->run(stop) ? 1 : 0; });
    BridgeClient control(folder.socket());
    control.send(json{{"protocol", 2}, {"role", "control"}});
    check(control.receive().has_value(), "the opening");
    tuner.signal_error = static_cast<int>(TunerError::removed);
    check(ask(control, tune_message()).value("ok", false), "the tune");
    check(control.receive_until("state", "removed").has_value(), "the client to be told before the server ends");
    check(eventually([&] { return ended >= 0; }) && ended == 1, "serving to end as asked once the device is gone");
}

void removed_while_nothing_is_tuned()
{
    Running running;
    const auto control = running.open("control");
    check(ask(*control, {{"command", "info"}}).value("state", std::string()) == "idle", "an idle tuner");
    running.tuner.attached = false;
    check(control->receive_until("state", "removed").has_value(), "the removal to be announced with no request");
    check(ask(*control, tune_message()).value("error", std::string()) == "device.removed", "no tune on a removed device");
    control->close();
    const auto again = running.open("control");
    check(ask(*again, {{"command", "info"}}).value("state", std::string()) == "removed", "the removal to outlast the client");
}

void a_supervised_server_ends_with_an_idle_device()
{
    const Folder folder;
    ScriptedTuner tuner;
    auto listening = Server::listen(quiet, tuner, ServerOptions{.socket = folder.socket(), .ends_with_device = true});
    check(listening.has_value(), "the server to listen");
    if (!listening) {
        return;
    }
    std::atomic<int> ended = -1;
    std::jthread thread([&](const std::stop_token& stop) { ended = (*listening)->run(stop) ? 1 : 0; });
    tuner.attached = false;
    check(eventually([&] { return ended >= 0; }) && ended == 1, "serving to end with a device nobody asked about");
}

void only_what_the_tuner_receives()
{
    Running running;
    running.tuner.second_generation = false;
    const auto control = running.open("control");
    check(ask(*control, {{"command", "info"}})["delivery_systems"] == json{"DVBT"}, "the systems of the tuner alone");
    json second = tune_message();
    second["delivery_system"] = "DVBT2";
    const json refused = ask(*control, second);
    check(refused.value("error", std::string()) == "request.invalid" && refused.value("field", std::string()) == "delivery_system",
          "a system the tuner does not receive to be refused, got " + refused.dump());
    check(running.tuner.tuned_hz == 0, "and never to reach it");

    BridgeClient turned_away(running.folder.socket());
    turned_away.send(json{{"protocol", 2}, {"role", "control"}});
    const auto busy = turned_away.receive();
    check(busy && busy->value("error", std::string()) == "control.busy" && busy->value("name", std::string()) == "Scripted tuner"
              && (*busy)["delivery_systems"] == json{"DVBT"},
          "a client turned away to be told which tuner is in use, got " + (busy ? busy->dump() : "nothing"));
}

void passing_and_lasting_status_faults()
{
    const qvn::Log warnings(qvn::LogLevel::warn);
    Running running(5s, 4U * 1024U * 1024U, 500ms, warnings);
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "locked").has_value(), "the lock");
    const std::string passing = qvn::testing::captured_error([&] {
        running.tuner.signal_error = static_cast<int>(TunerError::failed);
        std::this_thread::sleep_for(100ms);
        running.tuner.signal_error = -1;
        std::this_thread::sleep_for(700ms);
    });
    check(passing.empty(), "a passing fault to raise no warning");
    check(ask(*control, {{"command", "status"}}).value("state", std::string()) == "locked", "a passing fault to be forgiven");
    check(running.tuner.stops == 0, "without stopping the tuner");
    const auto started = std::chrono::steady_clock::now();
    bool failed = false;
    const std::string lasting = qvn::testing::captured_error([&] {
        running.tuner.signal_error = static_cast<int>(TunerError::failed);
        failed = control->receive_until("state", "failed").has_value();
    });
    check(failed, "a lasting fault to end the session");
    check(std::chrono::steady_clock::now() - started >= 500ms, "after the grace and not before");
    check(lasting.find("warn: the tuner did not answer its status") != std::string::npos, "and to be warned about");
}

void reading_that_fails()
{
    Running running;
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "locked").has_value(), "the lock");
    running.tuner.read_error = static_cast<int>(TunerError::failed);
    check(control->receive_until("state", "failed").has_value(), "a read that fails to be told to the client");
    check(eventually([&] { return running.tuner.stops >= 1; }), "and the tuner to be stopped");
    running.tuner.read_error = -1;
    check(ask(*control, tune_message()).value("ok", false), "a new tune to be accepted");
}

void slow_stream_client()
{
    Running running(5s, 128U * 1024U);
    running.tuner.chunk = 188 * 300;
    const auto control = running.open("control");
    const auto stream = running.open("stream");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    const auto closed = control->receive_until("event", "stream.closed");
    check(closed && closed->value("reason", std::string()) == "slow_consumer", "the client that does not read to be let go");
    const std::uint64_t then = running.tuner.read_bytes;
    check(eventually([&] { return running.tuner.read_bytes > then + 500'000; }), "the tuner to go on");
    check(running.tuner.stops == 0, "without being stopped");
    const auto next = running.open("stream");
    check(next->read(50'000).size() == 50'000, "a new stream connection to receive");
}

/// A client matches these codes, so each way of losing a stream connection names its own.
void stream_close_reasons()
{
    Running running;
    const auto control = running.open("control");
    const auto reason = [&] {
        const auto closed = control->receive_until("event", "stream.closed");
        return closed ? closed->value("reason", std::string()) : std::string("no event");
    };
    const auto talking = running.open("stream");
    talking->send_text("anything\n");
    const std::string first = reason();
    check(first == "unexpected_data", "unexpected_data for a stream client that sends, got " + first);
    check(talking->closed_by_server(), "and its connection to be closed");
    auto leaving = running.open("stream");
    leaving->close();
    const std::string second = reason();
    check(second == "client_left", "client_left for a stream client that leaves, got " + second);
    BridgeClient hurried(running.folder.socket());
    hurried.send_text("{\"protocol\":2,\"role\":\"stream\"}\nanything");
    const std::string third = reason();
    check(third == "unexpected_data", "unexpected_data for bytes sent with the opening, got " + third);
}

void client_that_leaves()
{
    Running running;
    auto control = running.open("control");
    const auto stream = running.open("stream");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    control->send_text(R"({"command":"sta)");
    control->close();
    check(eventually([&] { return running.tuner.stops == 1; }), "the tuner of a client that left to stop");
    static_cast<void>(stream->read(1U << 20, 2s));
    check(stream->closed_by_server(), "its stream to be closed");
    const auto again = running.open("control");
    check(ask(*again, {{"command", "status"}}).value("state", std::string()) == "idle", "the next client to find it idle");
}

void silent_connections()
{
    Running running;
    std::vector<std::unique_ptr<BridgeClient>> silent;
    for (int index = 0; index < 4; ++index) {
        silent.push_back(std::make_unique<BridgeClient>(running.folder.socket()));
    }
    std::this_thread::sleep_for(100ms);
    BridgeClient fifth(running.folder.socket());
    check(fifth.closed_by_server(2s), "a fifth connection to be refused while four say nothing");
    for (const auto& client : silent) {
        check(client->closed_by_server(), "a connection that never says who it is to be closed");
    }
    const auto control = running.open("control");
}

void socket_files()
{
    const Folder folder;
    ScriptedTuner tuner;
    const auto listen = [&](const std::filesystem::path& path) { return Server::listen(quiet, tuner, ServerOptions{.socket = path}); };

    std::ofstream(folder.socket()) << "precious";
    auto refused = listen(folder.socket());
    check(!refused && std::filesystem::file_size(folder.socket()) == 8, "a file that is not a socket to be left alone");
    std::filesystem::remove(folder.socket());

    auto first = listen(folder.socket());
    check(first.has_value(), "a server");
    struct stat state{};
    check(::stat(folder.socket().c_str(), &state) == 0 && (state.st_mode & 0777) == 0600, "a socket for its owner alone");
    {
        // The probe of a second server is answered by the backlog of the first, which need not be running.
        check(!listen(folder.socket()), "a second server on the same path to be refused");
    }
    first->reset();
    check(!std::filesystem::exists(folder.socket()), "the socket to be removed with its server");

    // A socket left by a process that did not clean up.
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path = folder.socket().string();
    std::memcpy(address.sun_path, path.data(), path.size());
    const int stale = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(::bind(stale, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0, "a stale socket");
    ::close(stale);
    check(listen(folder.socket()).has_value(), "the stale socket to be replaced");

    // A living server that is not accepting: macOS refuses a connection to a full backlog as to a dead one.
    {
        const auto living = listen(folder.socket());
        check(living.has_value(), "a server over the leftover");
        // Connections that never wait: Linux blocks a connection to a full backlog, macOS refuses it.
        sockaddr_un target{};
        target.sun_family = AF_UNIX;
        std::memcpy(target.sun_path, path.data(), path.size());
        std::vector<int> waiting;
        for (int index = 0; index < 64; ++index) {
            const int client = ::socket(AF_UNIX, SOCK_STREAM, 0);
            check(client >= 0 && ::fcntl(client, F_SETFL, O_NONBLOCK) == 0, "a connection that does not wait");
            waiting.push_back(client);
            if (::connect(client, reinterpret_cast<const sockaddr*>(&target), sizeof(target)) != 0) {
                break;
            }
        }
        check(!listen(folder.socket()), "a server whose backlog is full to keep its path");
        check(std::filesystem::exists(folder.socket()), "and its socket to stay");
        for (const int client : waiting) {
            ::close(client);
        }
    }
    check(listen(folder.socket()).has_value(), "the path to be free again once that server is gone");

    check(!listen(folder.socket().parent_path() / std::string(200, 'x')), "a path too long for a socket to be refused");
    check(!listen(""), "an empty path to be refused");
    check(!listen("/nowhere/at/all.sock"), "a folder that does not exist to be reported");
}

void a_run_that_cannot_wait()
{
    const Folder folder;
    ScriptedTuner tuner;
    auto server = Server::listen(quiet, tuner, ServerOptions{.socket = folder.socket()});
    check(server.has_value(), "a server");
    if (!server) {
        return;
    }
    rlimit before{};
    check(::getrlimit(RLIMIT_NOFILE, &before) == 0, "the descriptor limit");
    // The system refuses to wait on more descriptors than the process may hold.
    const rlimit none{0, before.rlim_max};
    check(::setrlimit(RLIMIT_NOFILE, &none) == 0, "no descriptor allowed");
    const bool ended_on_request = (*server)->run(std::stop_token{});
    check(::setrlimit(RLIMIT_NOFILE, &before) == 0, "the limit restored");
    check(!ended_on_request, "a run that cannot go on to say so instead of returning as asked");
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"openings", openings},
        {"refused_requests", refused_requests},
        {"refused_tunes", refused_tunes},
        {"oversized_message", oversized_message},
        {"tune_lock_and_stream", tune_lock_and_stream},
        {"no_signal_then_lock_then_loss", no_signal_then_lock_then_loss},
        {"tuner_that_does_not_start", tuner_that_does_not_start},
        {"removal", removal},
        {"reading_that_fails", reading_that_fails},
        {"measures_while_tuned", measures_while_tuned},
        {"ends_with_its_device", ends_with_its_device},
        {"removed_while_nothing_is_tuned", removed_while_nothing_is_tuned},
        {"a_supervised_server_ends_with_an_idle_device", a_supervised_server_ends_with_an_idle_device},
        {"only_what_the_tuner_receives", only_what_the_tuner_receives},
        {"passing_and_lasting_status_faults", passing_and_lasting_status_faults},
        {"slow_stream_client", slow_stream_client},
        {"stream_close_reasons", stream_close_reasons},
        {"client_that_leaves", client_that_leaves},
        {"silent_connections", silent_connections},
        {"socket_files", socket_files},
        {"a_run_that_cannot_wait", a_run_that_cannot_wait},
    });
}
