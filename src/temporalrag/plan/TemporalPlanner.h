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
#include <string>
#include <vector>

#include "../answer/TemporalLLMClient.h"

/**
 * Decides whether a question needs more than one retrieval (the old graphrag's DIRECT / DECOMPOSED planning,
 * with its own prompt). "Which opened first, Chennai or Mumbai?" needs facts about two entities, and one
 * embedding of the whole question can miss one of them; each objective is retrieved separately and the facts
 * are merged.
 *
 * The original question is always the first objective, so a bad plan can add noise but never lose the facts a
 * DIRECT retrieval would find. The time limit of the question is always read from the original question.
 */
class TemporalPlanner {
 public:
    static constexpr size_t MAX_EXTRA_OBJECTIVES = 3;
    static constexpr size_t MAX_OBJECTIVE_BYTES = 200;

    struct Plan {
        bool decomposed = false;
        std::vector<std::string> objectives;  // objectives[0] is the original question
    };

    /** Asks the model; any failure gives a DIRECT plan. *note (if given) receives a reason for a fallback. */
    static Plan plan(const std::string& question, const TemporalLLMClient& client, std::string* note = nullptr);

    static std::string buildPrompt(const std::string& question);

    /** Validates the model's reply. Never throws; anything unusable gives a DIRECT plan. */
    static Plan parsePlan(const std::string& modelText, const std::string& question);
};
