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

/**
 * Finds complete top-level JSON objects in text that arrives in pieces (an LLM stream).
 * Braces are counted only outside JSON strings, with escapes handled, so text such as
 * {"s":"a {b}"} is one object. Text outside objects (markdown fences, commas, brackets) is ignored.
 * The returned strings are not validated; parse each one separately.
 */
class JsonObjectStream {
 public:
    /** Objects larger than this are dropped, so a runaway reply cannot grow memory without bound. */
    static constexpr size_t MAX_OBJECT_BYTES = 64 * 1024;

    std::vector<std::string> feed(const std::string& text);
    void reset();

 private:
    std::string current_;
    int depth_ = 0;
    bool inString_ = false;
    bool escaped_ = false;
};
