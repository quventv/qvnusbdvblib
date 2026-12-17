// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The local socket bridge: one client asks over a control connection and reads the transport stream
/// over a second one. Every decision is taken here; the client asks and reads.

#pragma once

#include "../log.hpp"
#include "peer_protocol.hpp"
#include "tuner.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <poll.h>
#include <stop_token>
#include <string>
#include <vector>

namespace qvn::bridge {

/// The longest control message accepted, its newline included.
inline constexpr std::size_t largest_message = 4096;

/// How the server behaves.
struct ServerOptions {
    /// Where the socket is created, readable and writable by its owner only.
    std::filesystem::path socket;
    /// How long after a tune the server waits for a lock before it says there is no signal.
    std::chrono::milliseconds lock_timeout{10'000};
    /// The stream bytes kept for a client that reads late; past them it is disconnected.
    std::size_t stream_backlog = 4U * 1024U * 1024U;
    /// How long the status of a tuned tuner must keep failing before the session is given up.
    std::chrono::milliseconds fault_grace{2'000};
    /// Whether serving ends once the device is gone and its client has been told, for a supervisor to start again.
    bool ends_with_device = false;
    /// How long a connection may stay silent before it loses its place among those that have yet to say who they are.
    std::chrono::milliseconds opening_limit{5'000};
    /// Tells the time the server measures its limits with; the steady clock unless a case sets its own.
    std::function<std::chrono::steady_clock::time_point()> clock = [] { return std::chrono::steady_clock::now(); };
};

/// Serves one tuner on a Unix domain socket.
class Server final {
public:
    /// Creates and listens on the socket. A socket file left by a server that is gone is replaced;
    /// anything else at the path is left alone. A lock file beside the socket, held while the server
    /// lives, tells a living server from a leftover: a system may refuse a connection to either.
    /// @param log Where events and refusals are written. It must outlive the server.
    /// @param tuner The tuner, which must outlive the server.
    /// @param options How to behave.
    /// @return The listening server, or why it cannot listen.
    [[nodiscard]] static std::expected<std::unique_ptr<Server>, std::string> listen(const Log& log, Tuner& tuner, ServerOptions options);

    /// What the session is doing, as the client is told.
    enum class State {
        /// Not tuned.
        idle,
        /// Tuned, without a lock yet.
        tuning,
        /// Packets flow.
        locked,
        /// No lock within the time allowed; it may still lock.
        no_signal,
        /// The demodulator or the stream failed.
        failed,
        /// The device is gone.
        removed,
    };

    Server(const Server&) = delete;
    Server& operator=(const Server&) = delete;
    ~Server();

    /// Serves until asked to stop or, where the options say so, until the device is gone; then stops the tuner.
    /// @param stop The request to stop, honoured within a few milliseconds.
    /// @return True when it ended as asked; false when it could not go on serving.
    bool run(const std::stop_token& stop);

private:
    class Connection;
    class Admission;
    class Request;

    /// Why a stream connection was closed, as the control client is told.
    enum class StreamEnd {
        /// The client closed the connection.
        client_left,
        /// The client wrote on a connection that only carries the stream.
        unexpected_data,
        /// The client left more unread than the server keeps.
        slow_consumer,
    };

    /// @param log Where events and refusals are written.
    /// @param tuner The tuner.
    /// @param options How to behave.
    /// @param listener The listening socket, which the server closes.
    /// @param lock The lock file, which the server closes last.
    Server(const Log& log, Tuner& tuner, ServerOptions options, int listener, int lock);

    /// @return The sockets one turn waits on.
    [[nodiscard]] std::vector<pollfd> watched() const;
    /// Waits for activity on the sockets.
    /// @param watched The sockets.
    /// @return False when waiting failed and the server cannot go on.
    [[nodiscard]] bool wait_for(std::vector<pollfd>& watched);
    /// Reads from the sockets that have something and takes in a new connection.
    /// @param watched The sockets as the wait left them.
    void read_ready(const std::vector<pollfd>& watched);
    /// Enters the removed state when an idle tuner has gone.
    void notice_removal();
    /// Sends what is queued and closes the connections that are done or have waited too long.
    void flush_connections();
    /// Accepts a connection, or refuses it when no place is free.
    void accept();
    /// Reads a connection and handles each line it completed.
    /// @param connection The connection.
    void receive(Connection& connection);
    /// Handles one line of a connection.
    /// @param connection The connection.
    /// @param line The line, without its end.
    void handle(Connection& connection, const std::string& line);
    /// Handles the opening line of a connection.
    /// @param connection The connection.
    /// @param line The line, without its end.
    void handle_opening(Connection& connection, const std::string& line);
    /// Answers one request of the control client.
    /// @param line The line, without its end.
    void handle_request(const std::string& line);
    /// Notes whether the status failed, so that a failure that lasts is told from one that passes.
    /// @param signal What the tuner answered when asked for its status.
    /// @return Whether the status has failed for longer than the grace, which is a fault of the tuner.
    [[nodiscard]] bool track_status_failure(const std::expected<Signal, TunerError>& signal);
    /// Asks the demodulator what it receives and moves the state with the answer.
    void follow_tuner();
    /// Reads the tuner and passes what it gave to the stream client.
    void pass_stream();
    /// Enters a state, tells the control client and stops the tuner where the state ends the tuning.
    /// @param state The state.
    void enter(State state);
    /// Closes the control connection and the stream with it, and stops the tuner.
    /// @param reason Why, in the words of the line.
    void drop_control(const char* reason);
    /// Writes what a tuning session carried, as it ends.
    /// @param how What ended it, in the words of the line.
    void tell_carried(std::string_view how) const;
    /// Closes the stream connection and tells the control client why.
    /// @param reason Why.
    void drop_stream(StreamEnd reason);

    /// Where events and refusals are written.
    const Log& _log;
    /// The tuner.
    Tuner& _tuner;
    /// How the server behaves.
    const ServerOptions _options;
    /// The version the control client opened with.
    PeerProtocol _control_protocol{PeerProtocol::newest};
    /// The listening socket.
    int _listener;
    /// The lock file beside the socket.
    int _lock;
    /// The connections that have yet to say who they are.
    std::vector<std::unique_ptr<Connection>> _opening;
    /// The control client, if any.
    std::unique_ptr<Connection> _control;
    /// The stream client, if any.
    std::unique_ptr<Connection> _stream;

    struct Session;
    /// What the control client is doing with the tuner.
    std::unique_ptr<Session> _session;
};

}  // namespace qvn::bridge
