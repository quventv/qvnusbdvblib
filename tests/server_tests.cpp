// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The protocol of the local socket bridge against a scripted tuner. One case per argument.

#include "bridge/server.hpp"
#include "support/bridge_client.hpp"
#include "support/captured_error.hpp"
#include "support/check.hpp"
#include "support/temporary_folder.hpp"

#include <fcntl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using nlohmann::json;
using qvn::bridge::Server;
using qvn::bridge::ServerOptions;
using qvn::bridge::Signal;
using qvn::bridge::TunerError;
using qvn::testing::BridgeClient;
using qvn::testing::check;
using qvn::testing::require;
using qvn::testing::eventually;

namespace {

/// Writes nothing below an error.
const qvn::Log quiet(qvn::LogLevel::error);

/// A tuner that does what the case tells it, delivering a counter as its stream.
class ScriptedTuner final : public qvn::bridge::Tuner {
public:
    /// What the demodulator receives.
    std::atomic<Signal> reception = Signal::locked;
    /// Whether the driver states a strength and a noise ratio.
    std::atomic<bool> measuring = false;
    /// The error the status answers, or -1 for none.
    std::atomic<int> signal_error = -1;
    /// The error a tune answers, or -1 for none.
    std::atomic<int> tune_error = -1;
    /// The error a read answers, or -1 for none.
    std::atomic<int> read_error = -1;
    /// Whether a read says the driver dropped data.
    std::atomic<bool> overflowing = false;
    /// How many times the status has been asked.
    std::atomic<int> samples = 0;
    /// How many bytes a read gives at most.
    std::atomic<std::size_t> chunk = 188 * 10;
    /// Whether the tuner is tuned and passes the stream.
    std::atomic<bool> streaming = false;
    /// The frequency of the last tune.
    std::atomic<std::uint32_t> tuned_hz = 0;
    /// The pipe of the last tune, or -1 when it named none.
    std::atomic<int> tuned_plp = -1;
    /// How many times the tuner was stopped.
    std::atomic<int> stops = 0;
    /// How many bytes the reads have given.
    std::atomic<std::uint64_t> read_bytes = 0;
    /// Whether the tuner receives DVB-T2 beside DVB-T.
    std::atomic<bool> second_generation = true;
    /// Whether the device is still there.
    std::atomic<bool> attached = true;
    /// Whether the tuner receives DVB-C beside the terrestrial systems.
    std::atomic<bool> cable = false;
    /// The share of good blocks the driver states, or -1 for none.
    std::atomic<int> quality = -1;
    /// The symbol rate of the last tune.
    std::atomic<std::uint32_t> tuned_symbol_rate = 0;

    /// @inheritdoc
    std::string name() const override { return "Scripted tuner"; }

    /// @inheritdoc
    std::vector<qvn::bridge::Delivery> deliveries() const override
    {
        using qvn::bridge::Delivery;
        std::vector<Delivery> systems{Delivery::dvbt};
        if (second_generation) {
            systems.push_back(Delivery::dvbt2);
        }
        if (cable) {
            systems.push_back(Delivery::dvbc);
        }
        return systems;
    }

    /// Sets what the tuner says of itself.
    /// @param capabilities What it says.
    void describe(qvn::bridge::Capabilities capabilities)
    {
        const std::scoped_lock lock(_mutex);
        _capabilities = std::move(capabilities);
    }

    /// @inheritdoc
    qvn::bridge::Capabilities capabilities() const override
    {
        const std::scoped_lock lock(_mutex);
        return _capabilities;
    }

    /// @inheritdoc
    bool present() override { return attached; }

    /// @inheritdoc
    std::expected<void, TunerError> tune(const qvn::bridge::TuneRequest& request) override
    {
        if (tune_error >= 0) {
            return std::unexpected(static_cast<TunerError>(tune_error.load()));
        }
        tuned_hz = request.frequency_hz();
        tuned_symbol_rate = request.cable() ? request.cable()->symbol_rate : 0;
        tuned_plp = request.terrestrial() && request.terrestrial()->plp ? int{*request.terrestrial()->plp} : -1;
        streaming = true;
        return {};
    }

    /// @inheritdoc
    std::expected<Signal, TunerError> signal() override
    {
        ++samples;
        if (signal_error >= 0) {
            return std::unexpected(static_cast<TunerError>(signal_error.load()));
        }
        return reception.load();
    }

    /// @inheritdoc
    qvn::bridge::Measures measures() override
    {
        qvn::bridge::Measures measures = measuring ? qvn::bridge::Measures{-42'000, 25'500} : qvn::bridge::Measures{};
        if (quality >= 0) {
            measures.quality_percent = static_cast<std::uint8_t>(quality.load());
        }
        return measures;
    }

    /// @inheritdoc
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
        return qvn::bridge::TunerData{length, overflowing.load()};
    }

    /// @inheritdoc
    void stop() override
    {
        streaming = false;
        ++stops;
    }

private:
    /// When the next read may give bytes.
    std::chrono::steady_clock::time_point _next{};
    /// The number of the next byte of the stream.
    std::uint64_t _counter = 0;
    /// Guards the capabilities.
    mutable std::mutex _mutex;
    /// What the tuner says of itself.
    qvn::bridge::Capabilities _capabilities;
};

/// A folder for the socket, removed with the case. Short, because socket paths are.
class Folder final {
public:
    /// @return The path of the socket.
    [[nodiscard]] std::filesystem::path socket() const { return _folder.path() / "bridge.sock"; }

private:
    /// The folder, removed with the object.
    qvn::testing::TemporaryFolder _folder{"/tmp/qvnb"};
};

/// The steady clock with the jumps a case makes, so that no limit is waited out.
class JumpingClock final {
public:
    /// @return The time of the steady clock and the jumps made.
    [[nodiscard]] std::chrono::steady_clock::time_point now() const
    {
        return std::chrono::steady_clock::now() + std::chrono::milliseconds(_jumped.load());
    }

    /// Moves the clock forward.
    /// @param by How far.
    void jump(std::chrono::milliseconds by) { _jumped += by.count(); }

private:
    /// The jumps made, in milliseconds.
    std::atomic<std::chrono::milliseconds::rep> _jumped = 0;
};

/// A server running on its own thread over a scripted tuner.
struct Running {
    /// Holds the socket.
    Folder folder;
    /// The tuner the server serves.
    ScriptedTuner tuner;
    /// The clock of the server.
    JumpingClock clock;
    /// The server.
    std::unique_ptr<Server> server;
    /// Runs the server.
    std::jthread thread;

    /// @param lock_timeout How long after a tune the server waits for a lock.
    /// @param backlog The stream bytes kept for a client that reads late.
    /// @param fault_grace How long the status of a tuned tuner must keep failing.
    /// @param log Where the server writes.
    /// @param opening_limit How long a connection may stay silent before it loses its place.
    explicit Running(std::chrono::milliseconds lock_timeout = 5s, std::size_t backlog = 4U * 1024U * 1024U,
                     std::chrono::milliseconds fault_grace = 2s, const qvn::Log& log = quiet, std::chrono::milliseconds opening_limit = 5s)
    {
        auto listening = Server::listen(log, tuner,
                                        ServerOptions{.socket = folder.socket(), .lock_timeout = lock_timeout, .stream_backlog = backlog,
                                                      .fault_grace = fault_grace, .opening_limit = opening_limit,
                                                      .clock = [this] { return clock.now(); }});
        require(listening.has_value(), "the server to listen");
        server = std::move(*listening);
        thread = std::jthread([this](const std::stop_token& stop) { server->run(stop); });
    }

    /// Waits until the server has read the status once more, from start to end.
    [[nodiscard]] bool sampled_again() const
    {
        const int before = tuner.samples;
        return eventually([&] { return tuner.samples > before + 1; });
    }

    /// Opens a connection and checks the answer to its opening.
    /// @param role `control` or `stream`.
    /// @param expected_error The refusal expected, or empty for an accepted opening.
    /// @param protocol The version offered.
    /// @return The connection.
    [[nodiscard]] std::unique_ptr<BridgeClient> open(std::string_view role, std::string_view expected_error = {}, int protocol = 3) const
    {
        auto client = std::make_unique<BridgeClient>(folder.socket());
        client->send(json{{"protocol", protocol}, {"role", role}});
        const auto reply = client->receive();
        check(reply.has_value(), "an answer to the opening");
        if (reply) {
            if (expected_error.empty()) {
                check(reply->value("ok", false) && reply->value("protocol", 0) == protocol, "an accepted opening with the version it offered");
            }
            else {
                check(!reply->value("ok", true) && reply->value("error", std::string()) == expected_error,
                      std::string("the refusal ") + std::string(expected_error) + ", got " + reply->dump());
            }
        }
        return client;
    }
};

/// Sends a request and waits for its answer, setting events aside.
/// @param control The control connection.
/// @param request The request.
/// @return The answer, or an empty object when none came.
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

/// @param frequency The frequency to tune.
/// @return A request to tune a DVB-T carrier.
json tune_message(std::uint32_t frequency = 498'000'000)
{
    return {{"id", 7}, {"command", "tune"}, {"delivery_system", "DVBT"}, {"frequency_hz", frequency}, {"bandwidth_hz", 8'000'000}};
}

/// Tunes a carrier and waits until the tuner has locked.
/// @param control The control connection.
void tune_and_lock(BridgeClient& control)
{
    check(ask(control, tune_message()).value("ok", false), "the tune");
    check(control.receive_until("state", "locked").has_value(), "the lock");
}

void openings()
{
    Running running;
    for (const auto& [message, error] : std::initializer_list<std::pair<std::string, std::string>>{
             {R"({"protocol":4,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":0,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":-2,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":2.0,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":2.5,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":null,"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":[3],"role":"control"})", "protocol.unsupported"},
             {R"({"protocol":3,"role":"admin"})", "role.unknown"},
             {R"({"protocol":3,"role":"stream"})", "stream.no_control"},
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
    const qvn::Log informing(qvn::LogLevel::info);
    Running running(5s, 4U * 1024U * 1024U, 2s, informing);
    const auto control = running.open("control");
    const std::string said = qvn::testing::captured_error([&] {
        control->send_text(std::string(qvn::bridge::largest_message + 10, 'a'));
        const auto reply = control->receive();
        check(reply && reply->value("error", std::string()) == "message.too_large", "the message to be refused as too large");
        check(control->closed_by_server(), "the connection to be closed");
    });
    check(said.find("a message was too long") != std::string::npos, "the closure to name the long message");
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
    Running running(1h);
    running.tuner.reception = Signal::none;
    const auto control = running.open("control");
    const auto state = [&] { return ask(*control, {{"command", "status"}}).value("state", std::string()); };
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    running.clock.jump(59min);
    check(running.sampled_again() && state() == "tuning", "no verdict before the lock time limit");
    running.clock.jump(2min);
    check(control->receive_until("state", "no_signal").has_value(), "no signal to be reported once the limit has passed");
    running.tuner.reception = Signal::locked;
    check(control->receive_until("state", "locked").has_value(), "a signal that arrives later to be reported");
    running.tuner.reception = Signal::carrier;
    check(control->receive_until("state", "tuning").has_value(), "a lost lock to be reported");
    running.clock.jump(59min);
    check(running.sampled_again() && state() == "tuning", "the limit to run again from the loss");
    running.clock.jump(2min);
    check(control->receive_until("state", "no_signal").has_value(), "and then no signal");
}

void tuner_that_does_not_start()
{
    Running running(1h);
    running.tuner.signal_error = static_cast<int>(TunerError::not_ready);
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    running.clock.jump(59min);
    check(running.sampled_again() && ask(*control, {{"command", "status"}}).value("state", std::string()) == "tuning",
        "a demodulator still starting to be waited for");
    running.clock.jump(2min);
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
    tune_and_lock(*control);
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
    require(listening.has_value(), "the server to listen");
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
    require(listening.has_value(), "the server to listen");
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
    Running running(5s, 4U * 1024U * 1024U, 1h, warnings);
    const auto control = running.open("control");
    const auto state = [&] { return ask(*control, {{"command", "status"}}).value("state", std::string()); };
    tune_and_lock(*control);
    const std::string passing = qvn::testing::captured_error([&] {
        running.tuner.signal_error = static_cast<int>(TunerError::failed);
        check(running.sampled_again(), "a status that fails");
        running.tuner.signal_error = -1;
        check(running.sampled_again(), "and answers again");
        running.clock.jump(2h);
        check(running.sampled_again() && state() == "locked", "a passing fault to be forgiven, however long ago it was");
    });
    check(passing.empty(), "a passing fault to raise no warning");
    check(running.tuner.stops == 0, "without stopping the tuner");
    bool failed = false;
    const std::string lasting = qvn::testing::captured_error([&] {
        running.tuner.signal_error = static_cast<int>(TunerError::failed);
        check(running.sampled_again(), "a status that keeps failing");
        running.clock.jump(59min);
        check(running.sampled_again() && state() == "locked", "no fault before the grace has passed");
        running.clock.jump(2min);
        failed = control->receive_until("state", "failed").has_value();
    });
    check(failed, "a lasting fault to end the session");
    check(lasting.find("warn: the tuner did not answer its status") != std::string::npos, "and to be warned about");
}

void reading_that_fails()
{
    Running running;
    const auto control = running.open("control");
    tune_and_lock(*control);
    running.tuner.read_error = static_cast<int>(TunerError::failed);
    check(control->receive_until("state", "failed").has_value(), "a read that fails to be told to the client");
    check(eventually([&] { return running.tuner.stops >= 1; }), "and the tuner to be stopped");
    running.tuner.read_error = -1;
    check(ask(*control, tune_message()).value("ok", false), "a new tune to be accepted");
}

/// Writes from the information level up.
const qvn::Log informative(qvn::LogLevel::info);

/// @param written A text.
/// @param line A line.
/// @return Whether a text holds a line.
bool wrote(const std::string& written, std::string_view line)
{
    return written.find(line) != std::string::npos;
}

void a_tune_the_tuner_refuses_is_a_warning()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    running.tuner.tune_error = static_cast<int>(TunerError::failed);
    const std::string written = qvn::testing::captured_error([&] {
        check(ask(*control, tune_message(522'000'000)).value("error", std::string()) == "tune.failed", "the refusal");
    });
    check(wrote(written, "warn: the tuner refused to tune 522000000 Hz"), "the refusal to be a warning, got " + written);
    check(!wrote(written, "error:"), "and no error, got " + written);
}

void a_tune_of_a_removed_tuner_is_a_warning()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    running.tuner.tune_error = static_cast<int>(TunerError::removed);
    const std::string first = qvn::testing::captured_error([&] {
        check(ask(*control, tune_message(522'000'000)).value("error", std::string()) == "device.removed", "the removal in the answer");
    });
    check(wrote(first, "warn: the tuner was gone when 522000000 Hz was asked for"), "the removal to be a warning, got " + first);
    check(!wrote(first, "error:"), "and no error, got " + first);
    const std::string later = qvn::testing::captured_error([&] {
        check(ask(*control, tune_message()).value("error", std::string()) == "device.removed", "a later tune to be refused");
    });
    check(wrote(later, "warn: a tune was asked of a tuner that was removed"), "a later tune to be a warning, got " + later);
}

void an_invalid_tune_is_information_without_the_client_text()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    json message = tune_message();
    message["/Users/someone/secret"] = 1;
    const std::string written = qvn::testing::captured_error([&] {
        check(ask(*control, message).value("error", std::string()) == "request.invalid", "the refusal");
    });
    check(wrote(written, "info: a tune request was refused as invalid"), "the refusal to inform, got " + written);
    check(!wrote(written, "someone"), "without what the client wrote, got " + written);
}

void a_read_that_fails_is_an_error()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    tune_and_lock(*control);
    const std::string written = qvn::testing::captured_error([&] {
        running.tuner.read_error = static_cast<int>(TunerError::failed);
        check(control->receive_until("state", "failed").has_value(), "the failure to reach the client");
    });
    check(wrote(written, "warn: reading the tuner failed after"), "the read to be a warning with its count, got " + written);
    check(wrote(written, "error: tuner state: failed"), "and the failed state to be the one error, got " + written);
}

void a_read_that_finds_the_tuner_gone_is_a_warning_alone()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    tune_and_lock(*control);
    const std::string written = qvn::testing::captured_error([&] {
        running.tuner.read_error = static_cast<int>(TunerError::removed);
        check(control->receive_until("state", "removed").has_value(), "the removal to reach the client");
    });
    check(wrote(written, "warn: tuner state: removed"), "the removal to be a warning, got " + written);
    check(!wrote(written, "error:"), "and no error, got " + written);
}

void a_slow_stream_client_is_a_warning()
{
    Running running(5s, 128U * 1024U, 2s, informative);
    running.tuner.chunk = 188 * 300;
    const auto control = running.open("control");
    const auto stream = running.open("stream");
    const std::string written = qvn::testing::captured_error([&] {
        check(ask(*control, tune_message()).value("ok", false), "the tune");
        check(control->receive_until("event", "stream.closed").has_value(), "the client to be let go");
    });
    check(wrote(written, "warn: the stream connection is closed: slow_consumer"), "the drop to be a warning, got " + written);
}

void a_stop_tells_what_the_session_carried()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    tune_and_lock(*control);
    const std::string written = qvn::testing::captured_error([&] {
        check(ask(*control, {{"command", "stop"}}).value("ok", false), "the stop");
    });
    check(wrote(written, "info: tuning stopped by the client:") && wrote(written, "overflows"), "the counts to be told, got " + written);
    const std::string idle = qvn::testing::captured_error([&] {
        check(ask(*control, {{"command", "stop"}}).value("ok", false), "a second stop");
    });
    check(!wrote(idle, "tuning stopped"), "nothing to be told of a stop that stops nothing, got " + idle);
}

void a_client_that_leaves_while_tuned_is_told_with_what_it_carried()
{
    Running running(5s, 4U * 1024U * 1024U, 2s, informative);
    const auto control = running.open("control");
    tune_and_lock(*control);
    const std::string written = qvn::testing::captured_error([&] {
        control->close();
        check(eventually([&] { return running.tuner.stops >= 1; }), "the tuner to be stopped");
    });
    check(wrote(written, "info: tuning stopped with its connection:") && wrote(written, "overflows"), "the counts to be told, got " + written);
}

void overflows_of_the_driver_are_counted()
{
    Running running;
    const auto control = running.open("control");
    const auto status = [&] { return ask(*control, {{"command", "status"}}); };
    tune_and_lock(*control);
    check(status().value("overflows", -1) == 0, "no overflow while the driver keeps up");
    running.tuner.overflowing = true;
    check(eventually([&] { return status().value("overflows", 0) > 0; }), "the overflows of the driver to be counted");
    check(status().value("state", std::string()) == "locked", "an overflow to leave the lock");
}

void bytes_nobody_receives_are_counted_apart()
{
    Running running;
    const auto control = running.open("control");
    const auto status = [&] { return ask(*control, {{"command", "status"}}); };
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(eventually([&] { return status().value("discarded_bytes", 0ULL) > 0; }), "bytes with no stream client to be discarded");
    check(status().value("stream_bytes", 1ULL) == 0, "and none to be counted as streamed");
}

void a_read_that_is_early_changes_nothing_and_a_removed_one_ends()
{
    Running running;
    running.tuner.read_error = static_cast<int>(TunerError::not_ready);
    const auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(control->receive_until("state", "locked").has_value(), "an early read to leave the lock to the status");
    check(running.tuner.stops == 0, "without stopping the tuner");
    running.tuner.read_error = static_cast<int>(TunerError::removed);
    check(control->receive_until("state", "removed").has_value(), "a read that finds the device gone to say so");
}

void a_tune_that_finds_the_device_gone_says_so()
{
    Running running;
    const auto control = running.open("control");
    running.tuner.tune_error = static_cast<int>(TunerError::removed);
    check(ask(*control, tune_message()).value("error", std::string()) == "device.removed", "the removal in the answer");
    check(ask(*control, {{"command", "info"}}).value("state", std::string()) == "removed", "the removal to be kept");
}

void a_refused_retune_stops_the_tuner()
{
    Running running;
    const auto control = running.open("control");
    tune_and_lock(*control);
    running.tuner.tune_error = static_cast<int>(TunerError::failed);
    check(ask(*control, tune_message(522'000'000)).value("error", std::string()) == "tune.failed", "the refusal");
    check(running.tuner.stops == 1 && !running.tuner.streaming, "the carrier of before not to be left running");
    check(ask(*control, {{"command", "status"}}).value("state", std::string()) == "failed", "a failed state");
}

void requests_written_together_or_apart_are_each_answered()
{
    Running running;
    BridgeClient control(running.folder.socket());
    control.send_text("{\"protocol\":3,\"role\":\"control\"}\n{\"id\":1,\"command\":\"info\"}\n{\"id\":2,\"command\":\"status\"}\n");
    const auto opened = control.receive();
    const auto first = control.receive();
    const auto second = control.receive();
    check(opened && opened->value("ok", false), "the opening");
    check(first && first->value("id", 0) == 1 && first->contains("name"), "the request sent with the opening");
    check(second && second->value("id", 0) == 2 && second->contains("stream_bytes"), "and the one after it, in order");
    control.send_text("{\"id\":3,\"comm");
    control.send_text("and\":\"status\"}\n");
    const auto split = control.receive();
    check(split && split->value("id", 0) == 3 && split->value("ok", false), "a request that arrives in two pieces");
}

void a_control_client_that_does_not_read_is_dropped()
{
    Running running;
    auto control = running.open("control");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    for (int request = 0; request < 5'000 && running.tuner.stops == 0; ++request) {
        control->send(json{{"command", "info"}});
    }
    check(eventually([&] { return running.tuner.stops == 1; }), "the tuner of a client that does not read to stop");
    const auto again = running.open("control");
    check(ask(*again, {{"command", "status"}}).value("state", std::string()) == "idle", "the next client to be served");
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
    Running running(5s, 4U * 1024U * 1024U, 2s, quiet, 1h);
    std::vector<std::unique_ptr<BridgeClient>> silent;
    for (int index = 0; index < 4; ++index) {
        silent.push_back(std::make_unique<BridgeClient>(running.folder.socket()));
    }
    // Accepted in order, so the fifth meets four taken places.
    BridgeClient fifth(running.folder.socket());
    check(fifth.closed_by_server(2s), "a fifth connection to be refused while four say nothing");
    running.clock.jump(2h);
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
        // A second server's probe meets the first one's backlog.
        check(!listen(folder.socket()), "a second server on the same path to be refused");
    }
    first->reset();
    check(!std::filesystem::exists(folder.socket()), "the socket to be removed with its server");

    // A socket left by a process that never cleaned.
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    const std::string path = folder.socket().string();
    std::memcpy(address.sun_path, path.data(), path.size());
    const int stale = ::socket(AF_UNIX, SOCK_STREAM, 0);
    check(::bind(stale, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0, "a stale socket");
    ::close(stale);
    check(listen(folder.socket()).has_value(), "the stale socket to be replaced");

    // A server not accepting: macOS refuses a full backlog.
    {
        const auto living = listen(folder.socket());
        check(living.has_value(), "a server over the leftover");
        // Linux blocks on a full backlog; macOS refuses it.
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

void a_socket_is_named_without_its_folder()
{
    const Folder folder;
    ScriptedTuner tuner;
    const qvn::Log verbose(qvn::LogLevel::info);
    const std::string file = folder.socket().filename().string();
    const std::string parent = folder.socket().parent_path().string();
    std::decay_t<decltype(Server::listen(verbose, tuner, ServerOptions{}))> first;
    const std::string written = qvn::testing::captured_error([&] { first = Server::listen(verbose, tuner, ServerOptions{.socket = folder.socket()}); });
    check(first.has_value(), "a server");
    check(written.find(file) != std::string::npos, "the socket to be named in the log");
    check(written.find(parent) == std::string::npos, "the folder of the socket to stay out of the log");
    const auto second = Server::listen(quiet, tuner, ServerOptions{.socket = folder.socket()});
    check(!second && second.error().find(file) != std::string::npos && second.error().find(parent) == std::string::npos,
        "the refusal to name the socket and not its folder");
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
    // Waiting on more descriptors than allowed is refused.
    const rlimit none{0, before.rlim_max};
    check(::setrlimit(RLIMIT_NOFILE, &none) == 0, "no descriptor allowed");
    const bool ended_on_request = (*server)->run(std::stop_token{});
    check(::setrlimit(RLIMIT_NOFILE, &before) == 0, "the limit restored");
    check(!ended_on_request, "a run that cannot go on to say so instead of returning as asked");
}

void versions_of_the_protocol()
{
    Running running;
    const auto old_control = running.open("control", {}, 2);
    const auto stream = running.open("stream", {}, 3);
    for (const int version : {2, 3}) {
        BridgeClient turned_away(running.folder.socket());
        turned_away.send(json{{"protocol", version}, {"role", "control"}});
        const auto busy = turned_away.receive();
        check(busy && busy->value("error", std::string()) == "control.busy", "a second control of version " + std::to_string(version) + " to be turned away");
    }
    BridgeClient other_stream(running.folder.socket());
    other_stream.send(json{{"protocol", 2}, {"role", "stream"}});
    const auto taken = other_stream.receive();
    check(taken && taken->value("error", std::string()) == "stream.busy", "a second stream to be turned away");
    check(ask(*old_control, {{"command", "info"}}).value("ok", false), "the version 2 control to keep working");
}

void capabilities_of_the_tuner()
{
    Running running;
    qvn::bridge::Capabilities described;
    described.vendor_id = 0x0FE9;
    described.product_id = 0x00A1;
    described.driver = "si2168";
    described.frequency_hz = qvn::bridge::Range{48'000'000, 870'000'000};
    described.symbol_rate = qvn::bridge::Range{1'000'000, 7'200'000};
    described.multiple_plp = true;
    described.fec_auto = false;
    running.tuner.describe(described);
    {
        const auto control = running.open("control");
        const json info = ask(*control, {{"command", "info"}});
        check(info.contains("capabilities"), "a version 3 client to be told the capabilities, got " + info.dump());
        const json capabilities = info.value("capabilities", json::object());
        check(capabilities.value("usb", json()) == json({{"vendor", "0fe9"}, {"product", "00a1"}, {"bus", nullptr}, {"port_path", nullptr}, {"serial", nullptr}}),
              "the identifiers as four lowercase digits and no place that the tuner does not know, got " + capabilities.dump());
        check(capabilities.value("driver", std::string()) == "si2168", "the driver");
        check(capabilities.value("frequency_hz", json()) == json({{"min", 48'000'000}, {"max", 870'000'000}}), "the frequency limits");
        check(capabilities.value("symbol_rate", json()) == json({{"min", 1'000'000}, {"max", 7'200'000}}), "the symbol rate limits");
        check(capabilities.value("multiple_plp", json()) == json(true) && capabilities.value("fec_auto", json()) == json(false), "the two flags, each as it was stated");
    }
    {
        const auto control = running.open("control", {}, 2);
        const json info = ask(*control, {{"command", "info"}});
        check(!info.contains("capabilities") && info.value("name", std::string()) == "Scripted tuner", "a version 2 client to be told no capabilities, got " + info.dump());
    }
}

void capabilities_tell_where_the_device_is()
{
    Running running;
    qvn::bridge::Capabilities described;
    described.vendor_id = 0x2040;
    described.product_id = 0x8268;
    described.bus = 2;
    described.port_path = {1, 3};
    described.serial = "0014248576";
    running.tuner.describe(described);
    {
        const auto control = running.open("control");
        const json usb = ask(*control, {{"command", "info"}}).value("capabilities", json::object()).value("usb", json::object());
        check(usb == json({{"vendor", "2040"}, {"product", "8268"}, {"bus", 2}, {"port_path", {1, 3}}, {"serial", "0014248576"}}), "the place and the serial, got " + usb.dump());
    }
    qvn::bridge::Capabilities without_ports = described;
    without_ports.port_path.clear();
    without_ports.serial.reset();
    running.tuner.describe(without_ports);
    {
        const auto control = running.open("control");
        const json bare = ask(*control, {{"command", "info"}}).value("capabilities", json::object()).value("usb", json::object());
        check(bare.value("bus", 0) == 2 && bare.value("port_path", json(1)).is_null() && bare.value("serial", json(1)).is_null(), "no ports and no serial as null, got " + bare.dump());
    }
    {
        const auto control = running.open("control", {}, 2);
        const json old_info = ask(*control, {{"command", "info"}});
        check(!old_info.contains("capabilities") && old_info.dump().find("0014248576") == std::string::npos, "a version 2 client to be told neither the place nor the serial, got " + old_info.dump());
    }
}

void capabilities_a_driver_does_not_give()
{
    Running running;
    const auto control = running.open("control");
    const json bare = ask(*control, {{"command", "info"}}).value("capabilities", json::object());
    check(bare.value("usb", json(1)).is_null() && bare.value("driver", json(1)).is_null() && bare.value("frequency_hz", json(1)).is_null()
              && bare.value("symbol_rate", json(1)).is_null(),
          "null where the tuner gives nothing, got " + bare.dump());
    check(bare.value("multiple_plp", json(1)).is_null() && bare.value("fec_auto", json(1)).is_null(), "both flags null where the tuner does not know them");

    qvn::bridge::Capabilities partial;
    partial.product_id = 0x0005;
    running.tuner.describe(partial);
    const json usb = ask(*control, {{"command", "info"}}).value("capabilities", json::object()).value("usb", json());
    check(usb == json({{"vendor", nullptr}, {"product", "0005"}, {"bus", nullptr}, {"port_path", nullptr}, {"serial", nullptr}}), "a missing identifier alone to be null, got " + usb.dump());

    qvn::bridge::Capabilities zero;
    zero.vendor_id = 0;
    zero.product_id = 0;
    running.tuner.describe(zero);
    const json zeros = ask(*control, {{"command", "info"}}).value("capabilities", json::object()).value("usb", json(1));
    check(zeros == json({{"vendor", "0000"}, {"product", "0000"}, {"bus", nullptr}, {"port_path", nullptr}, {"serial", nullptr}}), "an identifier of zero to be told as it is, got " + zeros.dump());

    qvn::bridge::Capabilities stated;
    stated.frequency_hz = qvn::bridge::Range{1, 1};
    stated.multiple_plp = false;
    running.tuner.describe(stated);
    const json limits = ask(*control, {{"command", "info"}}).value("capabilities", json::object());
    check(limits.value("frequency_hz", json()) == json({{"min", 1}, {"max", 1}}) && limits.value("multiple_plp", json(1)) == json(false),
          "a range of one value and a false flag to be told as they are, got " + limits.dump());
}

void cable_carriers()
{
    Running running;
    running.tuner.cable = true;
    const auto control = running.open("control");
    check(ask(*control, {{"command", "info"}})["delivery_systems"] == json({"DVBT", "DVBT2", "DVBC"}), "a version 3 client to be told of cable");
    const json cable = {{"id", 9}, {"command", "tune"}, {"delivery_system", "DVBC"}, {"frequency_hz", 114'000'000}, {"symbol_rate", 6'900'000}};
    check(ask(*control, cable).value("ok", false), "a cable tune");
    check(running.tuner.tuned_hz == 114'000'000 && running.tuner.tuned_symbol_rate == 6'900'000 && running.tuner.tuned_plp == -1, "the tuner to receive the carrier");

    const auto refused = [&](json message, const std::string& field) {
        const json reply = ask(*control, message);
        check(reply.value("error", std::string()) == "request.invalid" && reply.value("field", std::string()) == field,
              message.dump() + " to be refused for " + field + ", got " + reply.dump());
    };
    const auto with = [&](const std::string& key, const json& value) {
        json message = cable;
        message[key] = value;
        return message;
    };
    const std::uint32_t tuned_before = running.tuner.tuned_hz;
    json no_rate = cable;
    no_rate.erase("symbol_rate");
    refused(no_rate, "symbol_rate");
    refused(with("symbol_rate", 99'999), "symbol_rate");
    refused(with("symbol_rate", 12'000'001), "symbol_rate");
    refused(with("symbol_rate", -6'900'000), "symbol_rate");
    refused(with("symbol_rate", 6'900'000.5), "symbol_rate");
    refused(with("symbol_rate", "6900000"), "symbol_rate");
    refused(with("symbol_rate", 4294967296ULL + 6'900'000ULL), "symbol_rate");
    refused(with("bandwidth_hz", 8'000'000), "bandwidth_hz");
    refused(with("plp", 0), "plp");
    refused(with("frequency_hz", 41'999'999), "frequency_hz");
    json terrestrial = tune_message();
    terrestrial["symbol_rate"] = 6'900'000;
    refused(terrestrial, "symbol_rate");
    check(running.tuner.tuned_hz == tuned_before, "no invalid request to reach the tuner");
    for (const std::uint32_t rate : {100'000U, 12'000'000U}) {
        check(ask(*control, with("symbol_rate", rate)).value("ok", false) && running.tuner.tuned_symbol_rate == rate, "the symbol rate " + std::to_string(rate));
    }
}

void cable_is_for_version_three_and_a_cable_tuner()
{
    Running running;
    running.tuner.cable = true;
    const json cable = {{"id", 9}, {"command", "tune"}, {"delivery_system", "DVBC"}, {"frequency_hz", 114'000'000}, {"symbol_rate", 6'900'000}};
    {
        const auto control = running.open("control", {}, 2);
        check(ask(*control, {{"command", "info"}})["delivery_systems"] == json({"DVBT", "DVBT2"}), "a version 2 client not to be told of cable");
        const json reply = ask(*control, cable);
        check(reply.value("error", std::string()) == "request.invalid" && reply.value("field", std::string()) == "delivery_system",
              "a version 2 client not to tune cable, got " + reply.dump());
        check(running.tuner.tuned_hz == 0, "and never to reach the tuner");
    }
    BridgeClient turned_away(running.folder.socket());
    const auto control = running.open("control", {}, 3);
    BridgeClient old_client(running.folder.socket());
    old_client.send(json{{"protocol", 2}, {"role", "control"}});
    const auto busy = old_client.receive();
    check(busy && busy->value("error", std::string()) == "control.busy" && (*busy)["delivery_systems"] == json({"DVBT", "DVBT2"}),
          "a version 2 client turned away to be told of the systems it knows, got " + (busy ? busy->dump() : "nothing"));
    BridgeClient new_client(running.folder.socket());
    new_client.send(json{{"protocol", 3}, {"role", "control"}});
    const auto busy_again = new_client.receive();
    check(busy_again && (*busy_again)["delivery_systems"] == json({"DVBT", "DVBT2", "DVBC"}), "a version 3 client turned away to be told of cable");

    Running terrestrial_only;
    const auto only = terrestrial_only.open("control");
    const json reply = ask(*only, cable);
    check(reply.value("error", std::string()) == "request.invalid" && reply.value("field", std::string()) == "delivery_system",
          "cable on a tuner that does not receive it to be refused, got " + reply.dump());
}

void quality_of_reception()
{
    Running running;
    running.tuner.quality = 87;
    const auto control = running.open("control");
    const auto old_control_check = [&](const json& status) { return status.contains("quality_percent"); };
    check(!old_control_check(ask(*control, {{"command", "status"}})), "no quality before a tune");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(ask(*control, {{"command", "status"}}).value("quality_percent", -1) == 87, "the quality of the driver");
    running.tuner.quality = 0;
    check(ask(*control, {{"command", "status"}}).value("quality_percent", -1) == 0, "a quality of zero is a quality");
    running.tuner.quality = 100;
    check(ask(*control, {{"command", "status"}}).value("quality_percent", -1) == 100, "a quality of one hundred");
    running.tuner.quality = -1;
    check(!old_control_check(ask(*control, {{"command", "status"}})), "no field where the driver states none");
}

void quality_is_not_told_to_version_two()
{
    Running running;
    running.tuner.quality = 87;
    running.tuner.measuring = true;
    const auto control = running.open("control", {}, 2);
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    const json status = ask(*control, {{"command", "status"}});
    check(!status.contains("quality_percent") && status.value("strength_mdbm", 0) == -42'000, "a version 2 client to read its fields alone, got " + status.dump());
}

void carrier_of_the_demodulator()
{
    Running running;
    running.tuner.reception = Signal::none;
    const auto control = running.open("control");
    check(!ask(*control, {{"command", "status"}}).contains("carrier"), "no carrier before a tune");
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    const auto carrier = [&] { return ask(*control, {{"command", "status"}}); };
    check(eventually([&] { return carrier().contains("carrier") && !carrier().value("carrier", true); }), "no carrier where the demodulator sees none");
    running.tuner.reception = Signal::carrier;
    check(eventually([&] { return carrier().value("carrier", false); }), "a carrier without a lock to be told");
    check(carrier().value("state", std::string()) != "locked", "a carrier that is no lock");
    running.tuner.reception = Signal::locked;
    check(eventually([&] { return carrier().value("state", std::string()) == "locked"; }), "the lock");
    check(carrier().value("carrier", false), "a carrier while locked");
    check(ask(*control, {{"command", "stop"}}).value("ok", false), "the stop");
    check(!carrier().contains("carrier"), "no carrier once stopped");
    running.tuner.reception = Signal::none;
    check(ask(*control, tune_message()).value("ok", false), "a new tune");
    check(!carrier().contains("carrier") || !carrier().value("carrier", true), "no carrier carried over from the tune before");
}

void carrier_is_not_told_to_version_two()
{
    Running running;
    running.tuner.reception = Signal::locked;
    const auto control = running.open("control", {}, 2);
    check(ask(*control, tune_message()).value("ok", false), "the tune");
    check(eventually([&] { return ask(*control, {{"command", "status"}}).value("state", std::string()) == "locked"; }), "the lock");
    check(!ask(*control, {{"command", "status"}}).contains("carrier"), "a version 2 client to read its fields alone");
}

void delivery_table_and_peer_protocol()
{
    using qvn::bridge::Delivery;
    using qvn::bridge::PeerProtocol;
    const qvn::bridge::DeliveryTable table;

    check(table.rows().size() == static_cast<std::size_t>(qvn::bridge::last_delivery) + 1, "a row for each system");
    for (std::size_t index = 0; index < table.rows().size(); ++index) {
        const auto& row = table.rows()[index];
        check(static_cast<std::size_t>(row.delivery) == index, "the rows to follow the order of the enumerators");
        check(!row.name.empty() && table.named(row.name) == &row, "each name to find its own row alone");
        check(&table.of(row.delivery) == &row, "each system to find its row");
    }
    check(table.named("DVBS") == nullptr && table.named("") == nullptr && table.named("dvbt") == nullptr && table.named("DVBT ") == nullptr,
          "a name no system has to find no row");

    const PeerProtocol two(2);
    const PeerProtocol three(3);
    check(two.knows(table.of(Delivery::dvbt)) && two.knows(table.of(Delivery::dvbt2)) && !two.knows(table.of(Delivery::dvbc)), "version 2 to know terrestrial systems alone");
    check(three.knows(table.of(Delivery::dvbt)) && three.knows(table.of(Delivery::dvbt2)) && three.knows(table.of(Delivery::dvbc)), "version 3 to know them all");
    check(!two.has_capabilities() && three.has_capabilities() && !two.has_quality() && three.has_quality(), "the capabilities and the quality for version 3 alone");
    check(!two.has_carrier() && three.has_carrier(), "the carrier for version 3 alone");
    check(PeerProtocol::speaks(2) && PeerProtocol::speaks(3), "the versions the server speaks");
    for (const std::int64_t refused : {std::int64_t{1}, std::int64_t{0}, std::int64_t{4}, std::int64_t{-2}, std::numeric_limits<std::int64_t>::min(),
             std::numeric_limits<std::int64_t>::max()}) {
        check(!PeerProtocol::speaks(refused), "version " + std::to_string(refused) + " not to be spoken");
    }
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
        {"overflows_of_the_driver_are_counted", overflows_of_the_driver_are_counted},
        {"a_tune_the_tuner_refuses_is_a_warning", a_tune_the_tuner_refuses_is_a_warning},
        {"a_client_that_leaves_while_tuned_is_told_with_what_it_carried", a_client_that_leaves_while_tuned_is_told_with_what_it_carried},
        {"a_tune_of_a_removed_tuner_is_a_warning", a_tune_of_a_removed_tuner_is_a_warning},
        {"an_invalid_tune_is_information_without_the_client_text", an_invalid_tune_is_information_without_the_client_text},
        {"a_read_that_fails_is_an_error", a_read_that_fails_is_an_error},
        {"a_read_that_finds_the_tuner_gone_is_a_warning_alone", a_read_that_finds_the_tuner_gone_is_a_warning_alone},
        {"a_slow_stream_client_is_a_warning", a_slow_stream_client_is_a_warning},
        {"a_stop_tells_what_the_session_carried", a_stop_tells_what_the_session_carried},
        {"bytes_nobody_receives_are_counted_apart", bytes_nobody_receives_are_counted_apart},
        {"a_read_that_is_early_changes_nothing_and_a_removed_one_ends", a_read_that_is_early_changes_nothing_and_a_removed_one_ends},
        {"a_tune_that_finds_the_device_gone_says_so", a_tune_that_finds_the_device_gone_says_so},
        {"a_refused_retune_stops_the_tuner", a_refused_retune_stops_the_tuner},
        {"requests_written_together_or_apart_are_each_answered", requests_written_together_or_apart_are_each_answered},
        {"a_control_client_that_does_not_read_is_dropped", a_control_client_that_does_not_read_is_dropped},
        {"slow_stream_client", slow_stream_client},
        {"stream_close_reasons", stream_close_reasons},
        {"client_that_leaves", client_that_leaves},
        {"silent_connections", silent_connections},
        {"socket_files", socket_files},
        {"a_socket_is_named_without_its_folder", a_socket_is_named_without_its_folder},
        {"a_run_that_cannot_wait", a_run_that_cannot_wait},
        {"versions_of_the_protocol", versions_of_the_protocol},
        {"capabilities_of_the_tuner", capabilities_of_the_tuner},
        {"capabilities_tell_where_the_device_is", capabilities_tell_where_the_device_is},
        {"capabilities_a_driver_does_not_give", capabilities_a_driver_does_not_give},
        {"cable_carriers", cable_carriers},
        {"cable_is_for_version_three_and_a_cable_tuner", cable_is_for_version_three_and_a_cable_tuner},
        {"quality_of_reception", quality_of_reception},
        {"quality_is_not_told_to_version_two", quality_is_not_told_to_version_two},
        {"carrier_of_the_demodulator", carrier_of_the_demodulator},
        {"carrier_is_not_told_to_version_two", carrier_is_not_told_to_version_two},
        {"delivery_table_and_peer_protocol", delivery_table_and_peer_protocol},
    });
}
