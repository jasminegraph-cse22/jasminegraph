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

#include "TemporalRanker.h"

#include <algorithm>
#include <limits>
#include <map>
#include <unordered_map>

#include "../common/TextUtil.h"

using json = nlohmann::json;

namespace {

std::string str(const json& j, const char* key) {
    return (j.contains(key) && j.at(key).is_string()) ? j.at(key).get<std::string>() : "";
}

DatePrecision precisionOf(const json& j, const char* key) {
    return TemporalDate::precisionFromName(str(j, key)).value_or(DatePrecision::DAY);
}

int precisionRank(const FactRecord& f) {
    if (!f.dated()) return 3;
    return static_cast<int>(f.validFrom ? f.fromPrecision : f.toPrecision);  // DAY=0 < MONTH=1 < YEAR=2
}

double clamp01(double v) { return std::max(0.0, std::min(1.0, v)); }

std::string groupKey(const FactRecord& f) {
    return TemporalText::toLower(f.subject) + "\x1f" + TemporalText::toLower(f.predicate) + "\x1f" +
           TemporalText::toLower(f.object);
}

void keepBest(FactRecord& into, const FactRecord& other) {
    into.nodeSim = std::max(into.nodeSim, other.nodeSim);
    if (other.relSim) into.relSim = into.relSim ? std::max(*into.relSim, *other.relSim) : *other.relSim;
    into.hop = std::min(into.hop, other.hop);
    if (into.timeText.empty()) into.timeText = other.timeText;
}

bool byScore(const FactRecord& a, const FactRecord& b) {
    if (a.score != b.score) return a.score > b.score;
    if (precisionRank(a) != precisionRank(b)) return precisionRank(a) < precisionRank(b);
    if (a.edgeId != b.edgeId) return a.edgeId < b.edgeId;
    return a.subject < b.subject;
}

int32_t dateKey(const FactRecord& f) { return f.validFrom ? *f.validFrom : *f.validTo; }

}  // namespace

std::optional<FactRecord> FactRecord::fromJson(const json& fact) {
    try {
        if (!fact.is_object()) return std::nullopt;
        FactRecord f;
        f.subject = str(fact, "subject");
        f.predicate = str(fact, "predicate");
        f.object = str(fact, "object");
        if (f.subject.empty() || f.predicate.empty() || f.object.empty()) return std::nullopt;
        f.validFrom = TemporalDate::fromIso(str(fact, "valid_from"));
        f.validTo = TemporalDate::fromIso(str(fact, "valid_to"));
        f.fromPrecision = precisionOf(fact, "valid_from_prec");
        f.toPrecision = precisionOf(fact, "valid_to_prec");
        f.timeType = f.dated() ? str(fact, "time_type") : "";
        f.timeText = str(fact, "time_text");
        f.edgeId = str(fact, "edge_id");
        if (fact.contains("partition") && fact["partition"].is_number_integer()) f.partition = fact["partition"];
        if (fact.contains("hop") && fact["hop"].is_number_integer()) f.hop = fact["hop"];
        if (fact.contains("node_sim") && fact["node_sim"].is_number()) f.nodeSim = fact["node_sim"];
        if (fact.contains("rel_sim") && fact["rel_sim"].is_number()) f.relSim = fact["rel_sim"].get<double>();
        return f;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

json FactRecord::toJson() const {
    json j = {{"subject", subject}, {"predicate", predicate}, {"object", object}, {"time_type", timeType},
              {"time_text", timeText}, {"edge_id", edgeId},     {"partition", partition}, {"hop", hop},
              {"node_sim", nodeSim},   {"rel_sim", nullptr},    {"time_weight", timeWeight}, {"score", score}};
    if (relSim) j["rel_sim"] = *relSim;
    if (validFrom) {
        j["valid_from"] = TemporalDate::toIso(*validFrom);
        j["valid_from_prec"] = TemporalDate::precisionName(fromPrecision);
    }
    if (validTo) {
        j["valid_to"] = TemporalDate::toIso(*validTo);
        j["valid_to_prec"] = TemporalDate::precisionName(toPrecision);
    }
    return j;
}

std::vector<FactRecord> TemporalRanker::dedupe(const std::vector<FactRecord>& facts) {
    std::vector<FactRecord> out;
    std::unordered_map<std::string, size_t> seen;
    for (const FactRecord& f : facts) {
        const std::string key = groupKey(f) + "\x1f" + std::to_string(f.validFrom.value_or(-1)) + "\x1f" +
                                std::to_string(f.validTo.value_or(-1)) + "\x1f" + f.timeType;
        auto it = seen.find(key);
        if (it == seen.end()) {
            seen.emplace(key, out.size());
            out.push_back(f);
        } else {
            keepBest(out[it->second], f);
        }
    }
    return out;
}

std::vector<FactRecord> TemporalRanker::pairStartEnd(const std::vector<FactRecord>& facts) {
    std::map<std::string, std::vector<size_t>> starts;
    std::map<std::string, std::vector<size_t>> ends;
    for (size_t i = 0; i < facts.size(); i++) {
        const FactRecord& f = facts[i];
        if (f.timeType == "start" && f.validFrom && !f.validTo) starts[groupKey(f)].push_back(i);
        if (f.timeType == "end" && f.validTo && !f.validFrom) ends[groupKey(f)].push_back(i);
    }
    std::vector<bool> used(facts.size(), false);
    std::vector<FactRecord> intervals;
    for (auto& [key, startIdx] : starts) {
        auto endIt = ends.find(key);
        if (endIt == ends.end()) continue;
        std::vector<size_t>& endIdx = endIt->second;
        std::sort(startIdx.begin(), startIdx.end(),
                  [&](size_t a, size_t b) { return *facts[a].validFrom < *facts[b].validFrom; });
        std::sort(endIdx.begin(), endIdx.end(),
                  [&](size_t a, size_t b) { return *facts[a].validTo < *facts[b].validTo; });
        for (size_t s : startIdx) {
            for (size_t e : endIdx) {
                if (used[e] || *facts[e].validTo < *facts[s].validFrom) continue;
                FactRecord merged = facts[s];
                merged.validTo = facts[e].validTo;
                merged.toPrecision = facts[e].toPrecision;
                merged.timeType = "interval";
                const std::string endText = facts[e].timeText;
                if (!endText.empty()) merged.timeText += (merged.timeText.empty() ? "" : " / ") + endText;
                keepBest(merged, facts[e]);
                used[s] = used[e] = true;
                intervals.push_back(merged);
                break;
            }
        }
    }
    std::vector<FactRecord> out;
    for (size_t i = 0; i < facts.size(); i++) {
        if (!used[i]) out.push_back(facts[i]);
    }
    out.insert(out.end(), intervals.begin(), intervals.end());
    return out;
}

double TemporalRanker::timeWeight(const FactRecord& f, const TemporalQuestion& q) {
    if (!f.dated()) return q.isTemporal() ? UNDATED_WEIGHT : 1.0;
    const int64_t from = f.validFrom ? *f.validFrom : std::numeric_limits<int64_t>::min();
    const int64_t to = f.validTo ? *f.validTo : std::numeric_limits<int64_t>::max();
    const int64_t a = q.rangeStart;
    const int64_t b = q.rangeEnd;
    switch (q.filter) {
        case TimeFilter::AS_OF:
            if (!f.validFrom) return to >= a ? UNDATED_WEIGHT : 0.0;  // only an end is known
            return (from <= b && to >= a) ? 1.0 : 0.0;
        case TimeFilter::BEFORE:
            return (f.validFrom ? from < a : to < a) ? 1.0 : 0.0;
        case TimeFilter::AFTER:
            if (!f.validTo) return 1.0;  // started and still open
            return to > b ? 1.0 : 0.0;
        case TimeFilter::BETWEEN:
            return (from <= b && to >= a) ? 1.0 : 0.0;
        default:
            return 1.0;
    }
}

double TemporalRanker::combinedSimilarity(const FactRecord& f) {
    const double node = clamp01(f.nodeSim);
    if (!f.relSim) return node;
    return W_NODE * node + W_REL * clamp01(*f.relSim);
}

std::vector<FactRecord> TemporalRanker::rank(std::vector<FactRecord> facts, const TemporalQuestion& q,
                                             size_t topK) {
    facts = pairStartEnd(dedupe(facts));
    std::vector<FactRecord> kept;
    for (FactRecord& f : facts) {
        f.timeWeight = timeWeight(f, q);
        if (f.timeWeight <= 0.0) continue;
        f.score = combinedSimilarity(f) * f.timeWeight * (f.hop >= 2 ? HOP2_FACTOR : 1.0);
        kept.push_back(f);
    }
    std::sort(kept.begin(), kept.end(), byScore);

    if (q.wantsFirst || q.wantsLast) {
        // Order the most relevant candidates by date, so an early but unrelated fact does not win.
        kept.resize(std::min(kept.size(), 2 * topK));
        std::stable_sort(kept.begin(), kept.end(), [&](const FactRecord& a, const FactRecord& b) {
            if (a.dated() != b.dated()) return a.dated();
            if (!a.dated()) return false;  // keep score order among undated facts
            if (dateKey(a) != dateKey(b)) return q.wantsFirst ? dateKey(a) < dateKey(b) : dateKey(a) > dateKey(b);
            return false;
        });
    }
    if (kept.size() > topK) kept.resize(topK);
    return kept;
}
