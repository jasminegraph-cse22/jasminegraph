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

#include <optional>
#include <string>
#include <unordered_set>

#include "../../knowledgegraph/construction/TupleStreamer.cpp"
#include "../../query/processor/cypher/util/SharedBuffer.h"
#include "JsonObjectStream.h"

/**
 * Extracts temporal facts from one text chunk with Ollama or vLLM and writes edge JSON strings to the
 * tuple buffer, followed by exactly one "-1" end marker.
 *
 * Facts are written as soon as they are parsed, so the consumer thread keeps receiving data. A retry after a
 * transport error does not write the same fact twice: edge IDs already written for the chunk are remembered.
 */
class TemporalTupleStreamer : public TupleStreamer {
 public:
    static constexpr const char* MODE_PREFIX = "temporal-";
    static constexpr int MAX_ATTEMPTS = 3;

    /** engine is "ollama" or "vllm" (without the "temporal-" prefix). */
    TemporalTupleStreamer(const std::string& model, const std::string& host, const std::string& engine);

    void streamChunk(const std::string& chunkKey, const std::string& chunkText, SharedBuffer& tupleBuffer) override;

    /** The JSON request body for one chunk. */
    static std::string buildRequestBody(const std::string& model, const std::string& engine,
                                        const std::string& chunkText);

    /**
     * Text carried by one line of the LLM stream: Ollama NDJSON ({"response": ...}) or vLLM server-sent
     * events ("data: {...}"). Sets *done when the line marks the end of the stream. Never throws.
     */
    static std::optional<std::string> textFromStreamLine(const std::string& line, const std::string& engine,
                                                         bool* done);

    /** Feeds model text, writes new valid facts to the buffer; returns how many valid facts were seen. */
    struct ChunkState {
        JsonObjectStream objects;
        std::unordered_set<std::string>* emittedIds = nullptr;
        SharedBuffer* buffer = nullptr;
        std::string engine;
        const std::string* sourceText = nullptr;  // the chunk: dates not in it are dropped
        std::string pendingLine;
        int validFacts = 0;
        int droppedFacts = 0;
        bool sawDone = false;
    };
    static void consumeModelText(ChunkState& state, const std::string& text);

 private:
    std::string model_;
    std::string host_;
    std::string engine_;
};
