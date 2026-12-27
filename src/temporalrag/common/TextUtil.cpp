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

#include "TextUtil.h"

#include <cctype>
#include <vector>

namespace TemporalText {

std::string trim(const std::string& text) {
    const char* whitespace = " \t\r\n\f\v";
    const size_t start = text.find_first_not_of(whitespace);
    if (start == std::string::npos) return "";
    const size_t end = text.find_last_not_of(whitespace);
    return text.substr(start, end - start + 1);
}

std::string toLower(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::string truncateUtf8(const std::string& text, size_t maxBytes) {
    if (text.size() <= maxBytes) return text;
    size_t cut = maxBytes;
    // Step back over UTF-8 continuation bytes (10xxxxxx) so the cut lands on a character boundary.
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) cut--;
    return text.substr(0, cut);
}

std::string canonicalKey(const std::string& text) {
    std::string out;
    bool pendingSeparator = false;
    for (unsigned char c : text) {
        const bool keep = c >= 0x80 || std::isalnum(c);
        if (!keep) {
            pendingSeparator = !out.empty();
            continue;
        }
        if (pendingSeparator) out.push_back('_');
        pendingSeparator = false;
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    return out;
}

bool startsWith(const std::string& text, const std::string& prefix) {
    return text.size() >= prefix.size() && text.compare(0, prefix.size(), prefix) == 0;
}

std::string normalizeRunner(const std::string& runner) {
    std::string first = trim(runner.substr(0, runner.find(',')));
    std::string scheme = "http://";
    const size_t schemeEnd = first.find("://");
    if (schemeEnd != std::string::npos) {
        scheme = first.substr(0, schemeEnd + 3);
        first = first.substr(schemeEnd + 3);
    }
    while (!first.empty() && first.back() == '/') first.pop_back();

    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        const size_t colon = first.find(':', start);
        parts.push_back(first.substr(start, colon - start));
        if (colon == std::string::npos) break;
        start = colon + 1;
    }
    const bool allDigits = parts.size() == 3 && !parts[2].empty() &&
                           parts[2].find_first_not_of("0123456789") == std::string::npos;
    if (allDigits) first = parts[0] + ":" + parts[1];
    return scheme + first;
}

}  // namespace TemporalText
