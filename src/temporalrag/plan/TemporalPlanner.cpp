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

#include "TemporalPlanner.h"

#include <nlohmann/json.hpp>
#include <set>

#include "../common/TextUtil.h"
#include "../extraction/JsonObjectStream.h"

using json = nlohmann::json;

namespace {

const char* const PLANNER_PROMPT = R"PLAN(You prepare searches over a knowledge graph of dated facts.

Reply with one JSON object and nothing else:
{"plan": "DIRECT" or "DECOMPOSED", "objectives": ["...", "..."]}

Use "DECOMPOSED" only if the question needs facts about two or more different entities, for example:
- a comparison: "Which office opened first, Austin or Denver?" -> ["Lumen Labs Austin office", "Lumen Labs Denver office"]
- a chain: "Who led the company that bought Lumen Labs?" -> ["company that bought Lumen Labs", "leader of that company"]
Then give one short search phrase per entity or step, at most 3. Name the entity in each phrase. Leave out dates.

For every other question use "DIRECT" with an empty list: {"plan": "DIRECT", "objectives": []}

Question: )PLAN";

}  // namespace

std::string TemporalPlanner::buildPrompt(const std::string& question) {
    return std::string(PLANNER_PROMPT) + question + "\nJSON:";
}

TemporalPlanner::Plan TemporalPlanner::parsePlan(const std::string& modelText, const std::string& question) {
    Plan plan;
    plan.objectives.push_back(question);
    try {
        JsonObjectStream stream;
        const auto objects = stream.feed(modelText);
        if (objects.empty()) return plan;
        const json reply = json::parse(objects.front());
        if (!reply.is_object() || reply.value("plan", "") != "DECOMPOSED" || !reply.contains("objectives") ||
            !reply["objectives"].is_array()) {
            return plan;
        }
        std::set<std::string> seen = {TemporalText::toLower(TemporalText::trim(question))};
        for (const json& item : reply["objectives"]) {
            if (!item.is_string()) continue;
            const std::string objective = TemporalText::trim(item.get<std::string>());
            if (objective.empty() || objective.size() > MAX_OBJECTIVE_BYTES) continue;
            if (!seen.insert(TemporalText::toLower(objective)).second) continue;
            plan.objectives.push_back(objective);
            if (plan.objectives.size() > MAX_EXTRA_OBJECTIVES) break;
        }
        plan.decomposed = plan.objectives.size() > 1;
    } catch (const std::exception&) {
        plan.objectives.resize(1);
        plan.decomposed = false;
    }
    return plan;
}

TemporalPlanner::Plan TemporalPlanner::plan(const std::string& question, const TemporalLLMClient& client,
                                            std::string* note) {
    std::string error;
    const auto reply = client.generate(buildPrompt(question), &error);
    if (!reply) {
        if (note) *note = "planner did not respond (" + error + "); using the question as it is";
        return parsePlan("", question);
    }
    return parsePlan(*reply, question);
}
