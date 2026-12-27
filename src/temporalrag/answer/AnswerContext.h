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

#include "../query/TemporalQuestion.h"
#include "../query/TemporalRanker.h"

/** Builds the answer prompt from ranked facts, and reads the fact numbers an answer cites. All pure. */
class AnswerContext {
 public:
    static constexpr const char* NOT_FOUND = "Not found in the graph.";

    /**
     * Prompt order; numbering follows it: facts dated inside the question time, then the other dated facts (both
     * oldest first), then undated facts in rank order. Without a dated question all dated facts form one group.
     */
    static std::vector<FactRecord> displayOrder(const std::vector<FactRecord>& ranked,
                                                const TemporalQuestion& question);

    /**
     * True if the question names a time (AS_OF or BETWEEN, not "now") and the fact's own date (its start, or its
     * end when only that is known) falls inside it. "Launched in March 2006" is inside 2006; "since 2003" is not.
     */
    static bool insideQuestionTime(const FactRecord& fact, const TemporalQuestion& question);

    /** The time of a fact as shown to the LLM and the user: "2006", "2006-07-07", "2010 to 2015", ... */
    static std::string formatTime(const FactRecord& fact);

    /** "[n] <time> | subject | predicate | object | source time: "..."" */
    static std::string formatFact(size_t number, const FactRecord& fact);

    /** The complete prompt for the answer model; facts must already be in displayOrder. */
    static std::string buildPrompt(const std::string& question, const TemporalQuestion& parsed,
                                   const std::vector<FactRecord>& facts);

    /** Fact numbers cited as [n] in the answer, in order, without duplicates, limited to 1..factCount. */
    static std::vector<size_t> citedFacts(const std::string& answer, size_t factCount);
};
