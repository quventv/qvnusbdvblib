// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// A client of the local socket bridge, as small as the protocol allows.

#pragma once

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <optional>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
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
    ~BridgeClient() { close(); }

    [[nodiscard]] bool connected() const { return _descriptor >= 0; }

    void close()
    {
        if (_descriptor >= 0) {
            ::close(_descriptor);
            _descriptor = -1;
        }
    }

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

    void send(const nlohmann::json& message) { send_text(message.dump() + "\n"); }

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

    int _descriptor;
    bool _ended = false;
    std::string _buffered;
};

}  // namespace qvn::testing
