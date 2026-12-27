/**
Copyright 2025 JasmineGraph Team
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
#ifndef TUPLE_STREAMER_H
#define TUPLE_STREAMER_H

#include <nlohmann/json.hpp>
#include <string>

#include "../../query/processor/cypher/util/SharedBuffer.h"
#include "../../util/Conts.h"

class TupleStreamer {
 public:
    virtual ~TupleStreamer() = default;

    virtual void streamChunk(const std::string& chunkKey, const std::string& chunkText, SharedBuffer& tupleBuffer) = 0;

    /** Copies the optional when / where fields. LLMs often send null or "" for an unknown value: skip those. */
    static void addWhenAndWhere(const nlohmann::json& tuple, nlohmann::json& properties) {
        const auto addField = [&](size_t index, const char* key) {
            if (tuple.size() > index && tuple[index].is_string() && tuple[index] != "") {
                properties[key] = tuple[index];
            }
        };
        addField(Conts::TUPLE_SIZE_WITH_ONLY_WHEN_FIELD - 1, "when");
        addField(Conts::TUPLE_SIZE_WITH_WHEN_AND_WHERE_FIELD - 1, "where");
    }
};
#endif
