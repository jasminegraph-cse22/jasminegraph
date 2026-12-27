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

/** Small text helpers shared by the temporal GraphRAG modules. All functions are pure. */
namespace TemporalText {

std::string trim(const std::string& text);

/** Lower-cases ASCII letters only; other bytes (including UTF-8) are kept. */
std::string toLower(const std::string& text);

/** Cuts text to at most maxBytes without splitting a UTF-8 character. */
std::string truncateUtf8(const std::string& text, size_t maxBytes);

/**
 * Key used for entity resolution: ASCII lower-cased, runs of ASCII non-alphanumerics become '_',
 * leading/trailing '_' removed. UTF-8 bytes are kept, so non-Latin names do not collapse to "".
 */
std::string canonicalKey(const std::string& text);

/**
 * Turns an LLM runner string into a base URL: takes the first of a comma-separated list, drops a trailing
 * ":N" parallelism suffix ("http://ollama:11434:2" -> "http://ollama:11434"), adds "http://" when no scheme
 * is given and removes a trailing '/'.
 */
std::string normalizeRunner(const std::string& runner);

bool startsWith(const std::string& text, const std::string& prefix);

}  // namespace TemporalText
