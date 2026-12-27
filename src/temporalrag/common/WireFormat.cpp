/**
Copyright 2026 JasmineGraph Team
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at
    http://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
 */

#include "WireFormat.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>

#include <cerrno>
#include <cstdint>

namespace TemporalWire {

bool sendAll(int fd, const char* data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        const ssize_t n = send(fd, data + sent, length - sent, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool recvAll(int fd, char* data, size_t length) {
    size_t received = 0;
    while (received < length) {
        const ssize_t n = recv(fd, data + received, length - received, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        received += static_cast<size_t>(n);
    }
    return true;
}

bool sendFrame(int fd, const std::string& payload) {
    if (payload.size() > MAX_FRAME_BYTES) return false;
    const uint32_t lengthNet = htonl(static_cast<uint32_t>(payload.size()));
    return sendAll(fd, reinterpret_cast<const char*>(&lengthNet), sizeof(lengthNet)) &&
           sendAll(fd, payload.data(), payload.size());
}

std::optional<std::string> recvFrame(int fd, size_t maxBytes) {
    uint32_t lengthNet = 0;
    if (!recvAll(fd, reinterpret_cast<char*>(&lengthNet), sizeof(lengthNet))) return std::nullopt;
    const size_t length = ntohl(lengthNet);
    if (length > maxBytes) return std::nullopt;
    std::string payload(length, '\0');
    if (length > 0 && !recvAll(fd, &payload[0], length)) return std::nullopt;
    return payload;
}

bool setTimeouts(int fd, int seconds) {
    timeval tv{};
    tv.tv_sec = seconds;
    tv.tv_usec = 0;
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) == 0 &&
           setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) == 0;
}

}  // namespace TemporalWire
