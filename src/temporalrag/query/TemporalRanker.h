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
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <vector>

#include "../time/TemporalDate.h"
#include "TemporalQuestion.h"

/** One retrieved fact, as sent by a worker (see TemporalRetriever) and ranked on the master. */
struct FactRecord {
    std::string subject;
    std::string predicate;
    std::string object;
    std::optional<int32_t> validFrom;  // day numbers
    std::optional<int32_t> validTo;
    DatePrecision fromPrecision = DatePrecision::DAY;
    DatePrecision toPrecision = DatePrecision::DAY;
    std::string timeType;  // point | interval | start | end | "" (no time)
    std::string timeText;
    std::string edgeId;
    int partition = -1;
    int hop = 1;
    double nodeSim = 0.0;
    std::optional<double> relSim;
    // Set by TemporalRanker.
    double timeWeight = 1.0;
    double score = 0.0;

    bool dated() const { return validFrom.has_value() || validTo.has_value(); }

    /** Parses a worker fact; nullopt if subject, predicate or object is missing. Never throws. */
    static std::optional<FactRecord> fromJson(const nlohmann::json& fact);
    nlohmann::json toJson() const;
};

class TemporalRanker {
 public:
    static constexpr double W_NODE = 0.6;
    static constexpr double W_REL = 0.4;
    static constexpr double HOP2_FACTOR = 0.8;
    static constexpr double UNDATED_WEIGHT = 0.5;
    static constexpr size_t TOP_K = 15;

    /** Merge, pair start/end facts, filter by time, score and order. Returns at most topK facts. */
    static std::vector<FactRecord> rank(std::vector<FactRecord> facts, const TemporalQuestion& question,
                                        size_t topK = TOP_K);

    /** Same fact from several partitions or chunks: keep one, with the best similarities. */
    static std::vector<FactRecord> dedupe(const std::vector<FactRecord>& facts);

    /** "start" + later "end" for the same subject, relation and object become one "interval" fact. */
    static std::vector<FactRecord> pairStartEnd(const std::vector<FactRecord>& facts);

    /** 1 = matches the question's time, 0.5 = no date (kept lower), 0 = drop. */
    static double timeWeight(const FactRecord& fact, const TemporalQuestion& question);

    /** W_NODE * node + W_REL * relation, both clamped to [0, 1]; node alone when relSim is missing. */
    static double combinedSimilarity(const FactRecord& fact);
};
