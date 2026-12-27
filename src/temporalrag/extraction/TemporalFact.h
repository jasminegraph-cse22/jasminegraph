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
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>

#include "../time/TemporalDate.h"

/**
 * Converts one fact object produced by the temporal extraction prompt into the edge JSON that
 * Pipeline::processTupleAndSaveInPartition and JasmineGraphIncrementalLocalStore::addEdgeFromJson accept.
 *
 * Input:  {"s","s_type","p","o","o_type","time_type","from","to","time_text"}
 * Output: {"source":{...},"destination":{...},"properties":{"id","type",valid_from,...}}
 *
 * Every value is cut below the native store's fixed buffer sizes before it is returned, because the
 * store copies values with strcpy into fixed arrays.
 */
class TemporalFact {
 public:
    // Native store buffers: PropertyLink::MAX_VALUE_SIZE = 400, RelationBlock::MAX_TYPE_SIZE = 100,
    // NodeBlock::LABEL_SIZE = 118. Each cap leaves room for the terminating '\0'.
    static constexpr size_t MAX_VALUE_BYTES = 380;
    static constexpr size_t MAX_PREDICATE_BYTES = 90;
    static constexpr size_t MAX_LABEL_BYTES = 60;
    static constexpr size_t MAX_TIME_TEXT_BYTES = 120;

    /**
     * Returns the edge JSON, or nullopt when the fact must be dropped. Never throws.
     * When dropReason is not null it receives a short reason for a dropped fact.
     * When sourceText (the chunk the fact came from) is given, a date whose year does not occur in it was made
     * up by the model: the fact is kept without that date.
     */
    static std::optional<nlohmann::json> toEdgeJson(const nlohmann::json& fact, std::string* dropReason = nullptr,
                                                    const std::string* sourceText = nullptr);

    /**
     * The entity key the pipeline resolves nodes by (the edge JSON's source/destination "id"). The store keeps
     * the name, so an incremental update rebuilds the key -> node ID map with this.
     */
    static std::string nodeKey(const std::string& name);

    /**
     * The fact key the pipeline resolves edges by (the edge JSON's properties "id"): the same fact with the same
     * dates gets the same key, so it is stored once. Dates are ISO ("2006-07-07") or empty.
     */
    static std::string edgeKey(const std::string& subjectName, const std::string& predicate,
                               const std::string& objectName, const std::string& validFrom, const std::string& validTo);

    /** True if the year of the date occurs in the text ("2006", or "-06"/"–06" for a span such as "2005-06"). */
    static bool yearInText(const TemporalDate& date, const std::string& text);

    /** True if the whole text is a date ("2006", "7 July 2006", "2014-15"), not just text containing one. */
    static bool isPureDate(const std::string& text);

    static bool isPronoun(const std::string& text);

    /** True for a role held over time: ceoOf, chairmanOf, "director of" (a title followed by "of"). */
    static bool isRoleRelation(const std::string& relation);

    /** True for a bare common noun such as "station" or "its office": a stand-in, not a named entity. */
    static bool isGenericNoun(const std::string& text);

    /**
     * The place a common noun stands for, when the text says so right after it: "its station in Pune" gives
     * {"In", "Pune"}. The name is 1 to 4 capitalised words and not a month. nullopt otherwise.
     */
    static std::optional<std::pair<std::string, std::string>> namedPlaceFor(const std::string& noun,
                                                                            const std::string& text);
};
