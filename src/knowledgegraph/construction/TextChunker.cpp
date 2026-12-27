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
#include "TextChunker.h"

#include <algorithm>
#include <utility>

#include "../../util/Conts.h"

std::string TextChunker::add(const std::string& block, bool isLastBlock) {
    pending += block;
    bytesRead += block.size();
    if (isLastBlock) {
        repeatedBytes = 0;
        return std::exchange(pending, "");
    }

    // Prefer a paragraph end, but only in the second half: an earlier one would leave too much text pending.
    size_t end = pending.rfind(Conts::HIGH_LEVEL_CHUNK_SEPERATOR);
    if (end == std::string::npos || end < std::max(repeatedBytes, pending.size() / 2)) {
        end = pending.rfind(Conts::LOW_LEVEL_CHUNK_SEPERATOR);
    }
    if (end == std::string::npos || end < repeatedBytes) {
        return "";
    }

    std::string chunk = pending.substr(0, end + 1);
    size_t nextStart = chunk.size();
    if (overlapBytes > 0 && chunk.size() > overlapBytes) {
        // chunk ends with a newline, so this always finds one
        nextStart = chunk.find(Conts::LOW_LEVEL_CHUNK_SEPERATOR, chunk.size() - overlapBytes) + 1;
    }
    pending.erase(0, nextStart);
    repeatedBytes = chunk.size() - nextStart;
    return chunk;
}

int64_t TextChunker::takeBytesRead() { return std::exchange(bytesRead, 0); }
