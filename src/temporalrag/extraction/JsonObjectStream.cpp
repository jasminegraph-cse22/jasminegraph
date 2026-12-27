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

#include "JsonObjectStream.h"

std::vector<std::string> JsonObjectStream::feed(const std::string& text) {
    std::vector<std::string> complete;
    for (char c : text) {
        if (depth_ == 0) {
            if (c == '{') {
                current_ = "{";
                depth_ = 1;
                inString_ = false;
                escaped_ = false;
            }
            continue;
        }
        current_.push_back(c);
        if (inString_) {
            if (escaped_) {
                escaped_ = false;
            } else if (c == '\\') {
                escaped_ = true;
            } else if (c == '"') {
                inString_ = false;
            }
        } else if (c == '"') {
            inString_ = true;
        } else if (c == '{') {
            depth_++;
        } else if (c == '}') {
            depth_--;
            if (depth_ == 0) {
                complete.push_back(current_);
                current_.clear();
            }
        }
        if (current_.size() > MAX_OBJECT_BYTES) reset();
    }
    return complete;
}

void JsonObjectStream::reset() {
    current_.clear();
    depth_ = 0;
    inString_ = false;
    escaped_ = false;
}
