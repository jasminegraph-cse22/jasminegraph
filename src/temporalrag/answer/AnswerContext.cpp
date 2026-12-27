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

#include "AnswerContext.h"

#include <algorithm>
#include <regex>
#include <set>

namespace {

const char* const ANSWER_RULES = R"RULES(You answer questions using facts from a temporal knowledge graph.

Rules:
1. Use ONLY the numbered facts below. Do not use outside knowledge.
2. Facts may have a time. Write every date exactly as shown: "2006" means some time in 2006 and
   "March 2006" some day in March 2006, so never add a day or month that is not shown.
3. A time "from X (end not given)" means the fact began at X and may still hold. It is not an event that
   happened later.
4. If the question names a time, use only facts that hold at that time. If it asks what happened (was
   launched, started, founded) at that time, use only the facts listed as dated inside the question time.
5. For "first", "earliest", "latest" or order questions, compare the dates of the facts.
6. Answer only what the question asks. If several facts answer it, include all of them; leave out the rest.
7. If the facts do not answer the question, reply exactly: Not found in the graph.
8. Answer in one sentence (two only if needed). End with the numbers of the facts you used, e.g. [1][3].
)RULES";

int32_t sortDay(const FactRecord& f) { return f.validFrom ? *f.validFrom : *f.validTo; }

}  // namespace

namespace {

bool splitsByTime(const TemporalQuestion& q) {
    return (q.filter == TimeFilter::AS_OF || q.filter == TimeFilter::BETWEEN) && !q.isCurrent;
}

}  // namespace

bool AnswerContext::insideQuestionTime(const FactRecord& f, const TemporalQuestion& q) {
    if (!f.dated() || !splitsByTime(q)) return false;
    const int32_t day = sortDay(f);
    return day >= q.rangeStart && day <= q.rangeEnd;
}

std::vector<FactRecord> AnswerContext::displayOrder(const std::vector<FactRecord>& ranked, const TemporalQuestion& q) {
    std::vector<FactRecord> inside;
    std::vector<FactRecord> otherDated;
    std::vector<FactRecord> undated;
    for (const FactRecord& f : ranked) {
        if (!f.dated()) {
            undated.push_back(f);
        } else if (!splitsByTime(q) || insideQuestionTime(f, q)) {
            inside.push_back(f);
        } else {
            otherDated.push_back(f);
        }
    }
    const auto byDay = [](const FactRecord& a, const FactRecord& b) { return sortDay(a) < sortDay(b); };
    std::stable_sort(inside.begin(), inside.end(), byDay);
    std::stable_sort(otherDated.begin(), otherDated.end(), byDay);
    inside.insert(inside.end(), otherDated.begin(), otherDated.end());
    inside.insert(inside.end(), undated.begin(), undated.end());
    return inside;
}

std::string AnswerContext::formatTime(const FactRecord& f) {
    if (!f.dated()) return "no date";
    // Words, not ISO: a small model reads "2006-03" as a cut-off day and invents one.
    const std::string from = f.validFrom ? TemporalDate::displayLong(*f.validFrom, f.fromPrecision) : "";
    const std::string to = f.validTo ? TemporalDate::displayLong(*f.validTo, f.toPrecision) : "";
    if (f.validFrom && f.validTo) return from == to ? from : from + " to " + to;
    if (f.validFrom) return "from " + from + " (end not given)";
    return "until " + to + " (start not given)";
}

std::string AnswerContext::formatFact(size_t number, const FactRecord& f) {
    std::string line = "[" + std::to_string(number) + "] " + formatTime(f) + " | " + f.subject + " | " + f.predicate +
                       " | " + f.object;
    if (!f.timeText.empty()) line += " | source time: \"" + f.timeText + "\"";
    return line;
}

std::string AnswerContext::buildPrompt(const std::string& question, const TemporalQuestion& parsed,
                                       const std::vector<FactRecord>& facts) {
    std::string prompt = ANSWER_RULES;
    prompt += "\nQuestion: " + question + "\n";
    prompt += "Question time: " + parsed.describe() + "\n";
    if (facts.empty()) {
        prompt += "\nFacts: (none)\n";
    } else {
        const bool split = splitsByTime(parsed);
        bool datedHeader = false;
        bool outsideHeader = false;
        bool undatedHeader = false;
        for (size_t i = 0; i < facts.size(); i++) {
            const bool inside = insideQuestionTime(facts[i], parsed);
            if (facts[i].dated() && !datedHeader && (!split || inside)) {
                prompt += split ? "\nFacts dated inside the question time (oldest first):\n"
                                : "\nFacts with a time (oldest first):\n";
                datedHeader = true;
            }
            if (facts[i].dated() && split && !inside && !outsideHeader) {
                prompt += "\nFacts dated outside the question time (they began earlier and may still hold):\n";
                outsideHeader = true;
            }
            if (!facts[i].dated() && !undatedHeader) {
                prompt += "\nFacts without a time:\n";
                undatedHeader = true;
            }
            prompt += formatFact(i + 1, facts[i]) + "\n";
        }
        if (!datedHeader && !outsideHeader && parsed.isTemporal()) {
            prompt += "\nNote: none of these facts has a time.\n";
        }
    }
    // Small models follow the last instruction best: repeat the question and the format at the end.
    prompt += "\nQuestion: " + question +
              "\nAnswer in one sentence with only what the question asks, then the fact numbers.\nAnswer:";
    return prompt;
}

std::vector<size_t> AnswerContext::citedFacts(const std::string& answer, size_t factCount) {
    static const std::regex CITATION("\\[(\\d{1,4})\\]");
    std::vector<size_t> cited;
    std::set<size_t> seen;
    for (std::sregex_iterator it(answer.begin(), answer.end(), CITATION), end; it != end; ++it) {
        const size_t n = std::stoul((*it)[1].str());
        if (n >= 1 && n <= factCount && seen.insert(n).second) cited.push_back(n);
    }
    return cited;
}
