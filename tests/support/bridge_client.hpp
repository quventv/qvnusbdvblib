// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A client of the local socket bridge, as small as the protocol allows.

#pragma once

#include <nlohmann/json.hpp>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace qvn::testing {

/// One connection to the bridge.
class BridgeClient final {
public:
    /// @param socket The path the server listens on.
    explicit BridgeClient(const std::filesystem::path& socket) : _descriptor(::socket(AF_UNIX, SOCK_STREAM, 0))
    {
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        const std::string path = socket.string();
        std::memcpy(address.sun_path, path.data(), std::min(path.size(), sizeof(address.sun_path) - 1));
        if (::connect(_descriptor, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
            close();
        }
#ifdef SO_NOSIGPIPE
        const int on = 1;
        ::setsockopt(_descriptor, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
    }
    BridgeClient(const BridgeClient&) = delete;
    BridgeClient& operator=(const BridgeClient&) = delete;
    /// Closes the connection.
    ~BridgeClient() { close(); }

    /// @return Whether the connection was made and is still open.
    [[nodiscard]] bool connected() const { return _descriptor >= 0; }

    /// Closes the connection.
    void close()
    {
        if (_descriptor >= 0) {
            ::close(_descriptor);
            _descriptor = -1;
        }
    }

    /// Sends bytes as they are.
    /// @param bytes The bytes.
    void send_text(std::string_view bytes)
    {
#ifdef MSG_NOSIGNAL
        constexpr int flags = MSG_NOSIGNAL;
#else
        constexpr int flags = 0;
#endif
        while (!bytes.empty()) {
            const ssize_t count = ::send(_descriptor, bytes.data(), bytes.size(), flags);
            if (count <= 0) {
                return;
            }
            bytes.remove_prefix(static_cast<std::size_t>(count));
        }
    }

    /// Sends a message as one line.
    /// @param message The message.
    void send(const nlohmann::json& message) { send_text(message.dump() + "\n"); }

    /// @param within How long to wait.
    /// @return The next message, or nothing when the connection ends or the time passes.
    [[nodiscard]] std::optional<nlohmann::json> receive(std::chrono::milliseconds within = std::chrono::seconds(10))
    {
        const auto limit = std::chrono::steady_clock::now() + within;
        for (;;) {
            if (const std::size_t end = _buffered.find('\n'); end != std::string::npos) {
                const std::string line = _buffered.substr(0, end);
                _buffered.erase(0, end + 1);
                return nlohmann::json::parse(line, nullptr, false);
            }
            if (!fill(limit)) {
                return std::nullopt;
            }
        }
    }

    /// Reads messages until one has a field of a given value.
    /// @param field The name of the field.
    /// @param value The value it must have.
    /// @param within How long to wait for each message.
    /// @return That message, or nothing.
    [[nodiscard]] std::optional<nlohmann::json> receive_until(std::string_view field, std::string_view value,
                                                              std::chrono::milliseconds within = std::chrono::seconds(10))
    {
        while (auto message = receive(within)) {
            if (message->is_object() && message->value(std::string(field), std::string()) == value) {
                return message;
            }
        }
        return std::nullopt;
    }

    /// @param count How many bytes to wait for.
    /// @param within How long to wait.
    /// @return The raw bytes that arrive, up to a number of them or until the time passes.
    [[nodiscard]] std::vector<std::uint8_t> read(std::size_t count, std::chrono::milliseconds within = std::chrono::seconds(10))
    {
        const auto limit = std::chrono::steady_clock::now() + within;
        while (_buffered.size() < count && fill(limit)) {
        }
        const std::size_t taken = std::min(count, _buffered.size());
        std::vector<std::uint8_t> bytes(_buffered.begin(), _buffered.begin() + static_cast<std::ptrdiff_t>(taken));
        _buffered.erase(0, taken);
        return bytes;
    }

    /// @param within How long to wait.
    /// @return True when the server has closed the connection.
    [[nodiscard]] bool closed_by_server(std::chrono::milliseconds within = std::chrono::seconds(10))
    {
        const auto limit = std::chrono::steady_clock::now() + within;
        while (std::chrono::steady_clock::now() < limit) {
            if (!fill(limit)) {
                return _ended;
            }
        }
        return false;
    }

private:
    /// Reads what has arrived into the buffer.
    /// @param limit When to give up waiting.
    /// @return False when nothing came in time or the connection ended.
    bool fill(std::chrono::steady_clock::time_point limit)
    {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(limit - std::chrono::steady_clock::now());
        if (_descriptor < 0 || _ended || left.count() <= 0) {
            return false;
        }
        pollfd watched{_descriptor, POLLIN, 0};
        if (::poll(&watched, 1, static_cast<int>(left.count())) <= 0) {
            return false;
        }
        std::array<char, 65536> chunk;
        const ssize_t count = ::recv(_descriptor, chunk.data(), chunk.size(), 0);
        if (count <= 0) {
            _ended = true;
            return false;
        }
        _buffered.append(chunk.data(), static_cast<std::size_t>(count));
        return true;
    }

    /// The socket, or a negative number once closed.
    int _descriptor;
    /// Whether the server closed the connection.
    bool _ended = false;
    /// What has arrived and no message has taken.
    std::string _buffered;
};

}  // namespace qvn::testing
