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
#ifndef JASMINEGRAPH_TEXTCHUNKER_H
#define JASMINEGRAPH_TEXTCHUNKER_H

#include <cstdint>
#include <string>

/**
 * Cuts a text that is read block by block into chunks of complete lines. Every byte of the text ends up in a chunk:
 * a partial line is kept for the next chunk, and the last block sends everything that is left.
 */
class TextChunker {
 public:
    /** @param overlapBytes about how much of the end of a chunk to repeat at the start of the next (0: nothing) */
    explicit TextChunker(size_t overlapBytes) : overlapBytes(overlapBytes) {}

    /** Adds a block and returns the text to send now, or "" if there is no complete line yet. */
    std::string add(const std::string& block, bool isLastBlock);

    /** Bytes read since the previous call, for the upload progress of the chunk that was just returned. */
    int64_t takeBytesRead();

 private:
    size_t overlapBytes;
    std::string pending;       // the repeated text, then the text that was not sent yet
    size_t repeatedBytes = 0;  // length of the repeated text at the start of pending
    int64_t bytesRead = 0;
};

#endif  // JASMINEGRAPH_TEXTCHUNKER_H
