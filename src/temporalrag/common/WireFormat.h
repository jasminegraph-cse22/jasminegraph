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

#pragma once

#include <cstddef>
#include <optional>
#include <string>

/**
 * Length-prefixed messages between the master and workers for the temporal GraphRAG commands:
 * a 4-byte big-endian length followed by that many bytes. Partial reads and writes are handled,
 * and writes never raise SIGPIPE.
 */
namespace TemporalWire {

constexpr size_t MAX_FRAME_BYTES = 64 * 1024 * 1024;

bool sendAll(int fd, const char* data, size_t length);
bool recvAll(int fd, char* data, size_t length);

bool sendFrame(int fd, const std::string& payload);

/** nullopt on a closed socket, a timeout, an error, or a length above maxBytes. */
std::optional<std::string> recvFrame(int fd, size_t maxBytes = MAX_FRAME_BYTES);

/** Sets both send and receive timeouts on a socket. */
bool setTimeouts(int fd, int seconds);

}  // namespace TemporalWire
