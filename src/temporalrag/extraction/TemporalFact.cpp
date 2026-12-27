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

#include "TemporalFact.h"

#include <algorithm>
#include <cctype>
#include <regex>
#include <set>

#include "../common/TextUtil.h"
#include "../time/TemporalDate.h"

using json = nlohmann::json;

namespace {

/** A string field, or a number written as text (LLMs sometimes emit "from": 2006). "" otherwise. */
std::string field(const json& fact, const char* key) {
    if (!fact.is_object() || !fact.contains(key)) return "";
    const json& value = fact.at(key);
    if (value.is_string()) return TemporalText::trim(value.get<std::string>());
    if (value.is_number_integer()) return std::to_string(value.get<long long>());
    return "";
}

std::string oneLine(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    }
    return TemporalText::trim(out);
}

struct Bound {
    int32_t day;
    DatePrecision precision;
};

/** Case-insensitive search with runs of whitespace treated as one space. */
bool containsWords(const std::string& text, const std::string& words) {
    auto squash = [](const std::string& in) {
        std::string out;
        bool space = false;
        for (unsigned char c : in) {
            if (std::isspace(c)) {
                space = true;
                continue;
            }
            if (space && !out.empty()) out += ' ';
            space = false;
            out += static_cast<char>(std::tolower(c));
        }
        return out;
    };
    return squash(text).find(squash(words)) != std::string::npos;
}

bool drop(std::string* reason, const std::string& why) {
    if (reason) *reason = why;
    return false;
}

}  // namespace

bool TemporalFact::isPronoun(const std::string& text) {
    static const std::set<std::string> PRONOUNS = {"he",  "she",  "it",    "they",  "them", "this", "that",
                                                   "his", "her",  "its",   "their", "we",   "i",    "you",
                                                   "him", "these", "those", "us",   "our",  "me"};
    return PRONOUNS.count(TemporalText::toLower(TemporalText::trim(text))) > 0;
}

bool TemporalFact::isGenericNoun(const std::string& text) {
    // A bare common noun stands for an entity the text names elsewhere ("launched its station in Pune" ->
    // object "station"); stored, it becomes a node that every such fact shares and no question can reach.
    static const std::set<std::string> NOUNS = {"station", "office", "company", "branch", "service", "firm",
                                                "organization", "organisation", "channel", "network", "group",
                                                "business", "place", "city", "country", "person", "thing"};
    static const std::regex DETERMINER("^(its|their|his|her|our|the|a|an|this|that)\\s+");
    const std::string rest = std::regex_replace(TemporalText::toLower(TemporalText::trim(text)), DETERMINER, "");
    return NOUNS.count(rest) > 0;
}

std::optional<std::pair<std::string, std::string>> TemporalFact::namedPlaceFor(const std::string& noun,
                                                                               const std::string& text) {
    static const std::regex DETERMINER("^(its|their|his|her|our|the|a|an|this|that)\\s+");
    static const std::set<std::string> MONTHS = {"january", "february", "march",     "april",   "may",      "june",
                                                 "july",    "august",   "september", "october", "november", "december"};
    std::string bare = std::regex_replace(TemporalText::toLower(TemporalText::trim(noun)), DETERMINER, "");
    if (bare.empty() || !std::all_of(bare.begin(), bare.end(), [](unsigned char c) { return std::islower(c); })) {
        return std::nullopt;
    }
    // "[sS]tation" so a sentence may start with the noun; the name itself must be capitalised.
    const std::string first(1, bare[0]);
    const std::regex pattern("\\b[" + first + static_cast<char>(std::toupper(bare[0])) + "]" + bare.substr(1) +
                             "\\s+(in|at)\\s+([A-Z][A-Za-z'-]*(?:\\s+[A-Z][A-Za-z'-]*){0,3})");
    std::smatch match;
    if (!std::regex_search(text, match, pattern)) return std::nullopt;
    const std::string name = match[2].str();
    const std::string firstWord = TemporalText::toLower(name.substr(0, name.find(' ')));
    if (MONTHS.count(firstWord) || isPureDate(name)) return std::nullopt;
    std::string preposition = match[1].str();
    preposition[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(preposition[0])));
    return std::make_pair(preposition, name);
}

bool TemporalFact::isRoleRelation(const std::string& relation) {
    static const std::set<std::string> ROLES = {"ceo",      "cfo",       "cto",        "coo",       "cmo",
                                                "chairman", "chairwoman", "chairperson", "chair",    "president",
                                                "director", "head",      "manager",     "chiefexecutiveofficer",
                                                "chieffinancialofficer", "chieftechnologyofficer"};
    std::string key;
    for (unsigned char c : relation) {
        if (std::isalnum(c)) key += static_cast<char>(std::tolower(c));
    }
    if (key.size() <= 2 || key.compare(key.size() - 2, 2, "of") != 0) return false;
    return ROLES.count(key.substr(0, key.size() - 2)) > 0;
}

bool TemporalFact::isPureDate(const std::string& text) {
    if (!TemporalDate::parse(text)) return false;
    static const std::regex MONTHS(
        "\\b(january|february|march|april|may|june|july|august|september|october|november|december|"
        "jan|feb|mar|apr|jun|jul|aug|sept|sep|oct|nov|dec)\\b\\.?");
    static const std::regex ORDINALS("(\\d)(st|nd|rd|th)\\b");
    static const std::regex FILLERS("\\b(to|and|of|the|in|on|year|years|around|circa|early|late|mid)\\b");
    static const std::regex DIGITS_AND_PUNCT("[0-9\\s,./-]+");
    std::string rest = TemporalText::toLower(text);
    rest = std::regex_replace(rest, ORDINALS, "$1");
    rest = std::regex_replace(rest, MONTHS, " ");
    rest = std::regex_replace(rest, FILLERS, " ");
    rest = std::regex_replace(rest, std::regex("\u2013"), " ");
    rest = std::regex_replace(rest, DIGITS_AND_PUNCT, "");
    return rest.empty();
}

std::string TemporalFact::edgeKey(const std::string& subjectName, const std::string& predicate,
                                  const std::string& objectName, const std::string& validFrom,
                                  const std::string& validTo) {
    std::string key = nodeKey(subjectName) + "_" + TemporalText::canonicalKey(predicate) + "_" + nodeKey(objectName);
    if (!validFrom.empty()) key += "_" + validFrom;
    if (!validTo.empty()) key += "_" + validTo;
    return TemporalText::truncateUtf8(key, MAX_VALUE_BYTES);
}

std::string TemporalFact::nodeKey(const std::string& name) {
    return TemporalText::truncateUtf8(TemporalText::canonicalKey(name), 200);
}

bool TemporalFact::yearInText(const TemporalDate& date, const std::string& text) {
    const std::string year = TemporalDate::toIso(date.firstDay).substr(0, 4);
    if (text.find(year) != std::string::npos) return true;
    const std::string shortYear = year.substr(2);
    return text.find("-" + shortYear) != std::string::npos || text.find("\u2013" + shortYear) != std::string::npos;
}

std::optional<json> TemporalFact::toEdgeJson(const json& fact, std::string* dropReason, const std::string* sourceText) {
    try {
        const std::string subject = oneLine(field(fact, "s"));
        std::string predicate = oneLine(field(fact, "p"));
        std::string object = oneLine(field(fact, "o"));
        std::string objectType = oneLine(field(fact, "o_type"));
        if (subject.empty() || predicate.empty() || object.empty()) {
            drop(dropReason, "missing subject, predicate or object");
            return std::nullopt;
        }
        if (isPronoun(subject) || isPronoun(object)) {
            drop(dropReason, "pronoun as entity");
            return std::nullopt;
        }
        // Small models keep the noun even when told not to ("launched its station in Pune" -> o "station").
        // When the text names the place right after the noun, use it and keep the noun in the predicate.
        auto place = (!predicate.empty() && isGenericNoun(object) && sourceText)
                         ? namedPlaceFor(object, *sourceText) : std::nullopt;
        if (place) {
            std::string noun = std::regex_replace(TemporalText::toLower(object), std::regex("^\\S+\\s+"), "");
            if (TemporalText::toLower(predicate).find(noun) == std::string::npos) {
                noun[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(noun[0])));
                predicate += noun + place->first;
            }
            object = place->second;
            objectType = "Place";
        }
        if (isGenericNoun(subject) || isGenericNoun(object)) {
            drop(dropReason, "common noun as entity");
            return std::nullopt;
        }
        if (isPureDate(subject) || isPureDate(object)) {
            drop(dropReason, "date used as an entity");
            return std::nullopt;
        }
        const std::string subjectName = TemporalText::truncateUtf8(subject, MAX_VALUE_BYTES);
        const std::string objectName = TemporalText::truncateUtf8(object, MAX_VALUE_BYTES);
        const std::string subjectKey = nodeKey(subjectName);
        const std::string objectKey = nodeKey(objectName);
        if (subjectKey.empty() || objectKey.empty()) {
            drop(dropReason, "entity name has no letters or digits");
            return std::nullopt;
        }
        if (subjectKey == objectKey) {
            drop(dropReason, "subject equals object");
            return std::nullopt;
        }

        std::string subjectType = oneLine(field(fact, "s_type"));
        subjectType = TemporalText::truncateUtf8(subjectType.empty() ? "Thing" : subjectType, MAX_LABEL_BYTES);
        objectType = TemporalText::truncateUtf8(objectType.empty() ? "Thing" : objectType, MAX_LABEL_BYTES);
        const std::string relation = TemporalText::truncateUtf8(predicate, MAX_PREDICATE_BYTES);

        // ---- time ----
        std::string fromText = field(fact, "from");
        std::string toText = field(fact, "to");
        auto fromDate = fromText.empty() ? std::nullopt : TemporalDate::parse(fromText);
        auto toDate = toText.empty() ? std::nullopt : TemporalDate::parse(toText);
        // Small models invent dates (a "since 2008" for a fact the text does not date). Keep the fact, not the date.
        // A date-like time_text that is not the source's own words means the date was attached by the model, even
        // when its year occurs elsewhere in the chunk ("May 2008" in another sentence).
        const std::string modelTimeText = oneLine(field(fact, "time_text"));
        // A paraphrased range ("from 2009 to 2018" for "from 2009 until 2018") is kept when both dates are the
        // source's words. A single date is not: "2008" also occurs inside "May 2008" in another sentence.
        const bool datesInSource = sourceText && !fromText.empty() && !toText.empty() &&
                                   containsWords(*sourceText, fromText) && containsWords(*sourceText, toText);
        if (sourceText && TemporalDate::parse(modelTimeText) && !containsWords(*sourceText, modelTimeText) &&
            !datesInSource) {
            fromDate.reset();
            toDate.reset();
            fromText.clear();
            toText.clear();
        }
        if (sourceText && fromDate && !yearInText(*fromDate, *sourceText)) {
            fromDate.reset();
            fromText.clear();
        }
        if (sourceText && toDate && !yearInText(*toDate, *sourceText)) {
            toDate.reset();
            toText.clear();
        }
        // Small models often leave from/to empty and write the date only in time_text ("launched ... on 2 September
        // 2011" -> time_text "2 September 2011"). Use it when it is the source's own words.
        const auto textOnlyDate = TemporalDate::parse(modelTimeText);
        if (!fromDate && !toDate && textOnlyDate && (!sourceText || containsWords(*sourceText, modelTimeText))) {
            if (TemporalText::toLower(field(fact, "time_type")) == "end") {
                toDate = textOnlyDate;
                toText = modelTimeText;
            } else {
                fromDate = textOnlyDate;
                fromText = modelTimeText;
            }
        }
        std::string timeType = TemporalText::toLower(field(fact, "time_type"));
        if (timeType != "point" && timeType != "interval" && timeType != "start" && timeType != "end") {
            // Dates without a usable type: one date is an event, two different dates a period.
            if (fromDate && toDate) {
                timeType = (fromDate->firstDay == toDate->firstDay && fromDate->lastDay == toDate->lastDay)
                               ? "point" : "interval";
            } else {
                timeType = (fromDate || toDate) ? "point" : "";
            }
        }

        // An interval needs both ends; with one (the model gave one, or the other was dropped) it is a start or an end.
        if (timeType == "interval" && fromDate.has_value() != toDate.has_value()) timeType = fromDate ? "start" : "end";
        // A role is held for a while, never on one day: "became CEO in January 2016" is a start even when the model
        // calls it a point.
        if (timeType == "point" && isRoleRelation(relation) && fromDate.has_value() != toDate.has_value()) {
            timeType = fromDate ? "start" : "end";
        }
        // And a start or an end with two dates in order is a period ("start", from April 2012 to December 2019).
        if ((timeType == "start" || timeType == "end") && fromDate && toDate && fromDate->lastDay < toDate->firstDay) {
            timeType = "interval";
        }

        std::optional<Bound> validFrom;
        std::optional<Bound> validTo;
        const auto single = fromDate ? fromDate : toDate;
        if (timeType == "point" || timeType == "interval") {
            if (fromDate && toDate) {
                validFrom = Bound{fromDate->firstDay, fromDate->precision};
                validTo = Bound{toDate->lastDay, toDate->precision};
            } else if (single) {
                validFrom = Bound{single->firstDay, single->precision};
                validTo = Bound{single->lastDay, single->precision};
            }
        } else if (timeType == "start" && single) {
            validFrom = Bound{single->firstDay, single->precision};
        } else if (timeType == "end") {
            const auto end = toDate ? toDate : fromDate;
            if (end) validTo = Bound{end->lastDay, end->precision};
        }
        if (validFrom && validTo && validFrom->day > validTo->day) {
            validFrom.reset();  // contradictory range: keep only the source words
            validTo.reset();
        }

        // time_text must be the source's own time words: a date, and one the text contains (not "Chennai").
        std::string timeText = oneLine(field(fact, "time_text"));
        const auto textDate = TemporalDate::parse(timeText);
        if (!textDate || (sourceText && !yearInText(*textDate, *sourceText))) timeText.clear();
        if (timeText.empty()) {
            if (fromText.empty() || toText.empty() || toText == fromText) {
                timeText = fromText.empty() ? toText : fromText;
            } else {
                timeText = fromText + " to " + toText;
            }
            timeText = oneLine(timeText);
        }
        timeText = TemporalText::truncateUtf8(timeText, MAX_TIME_TEXT_BYTES);

        json properties = {{"type", relation}};
        if (validFrom || validTo) {
            properties["time_type"] = timeType;
            if (validFrom) {
                properties["valid_from"] = TemporalDate::toIso(validFrom->day);
                properties["valid_from_prec"] = TemporalDate::precisionName(validFrom->precision);
            }
            if (validTo) {
                properties["valid_to"] = TemporalDate::toIso(validTo->day);
                properties["valid_to_prec"] = TemporalDate::precisionName(validTo->precision);
            }
        }
        if (!timeText.empty() && (validFrom || validTo)) properties["time_text"] = timeText;
        properties["id"] = edgeKey(subjectName, relation, objectName, properties.value("valid_from", ""),
                                   properties.value("valid_to", ""));

        return json{
            {"source",
             {{"id", subjectKey}, {"properties", {{"id", subjectKey}, {"label", subjectType}, {"name", subjectName}}}}},
            {"destination",
             {{"id", objectKey}, {"properties", {{"id", objectKey}, {"label", objectType}, {"name", objectName}}}}},
            {"properties", properties}};
    } catch (const std::exception& e) {
        drop(dropReason, std::string("unexpected error: ") + e.what());
        return std::nullopt;
    }
}
