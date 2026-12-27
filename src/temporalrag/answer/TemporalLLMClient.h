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

#include <optional>
#include <string>

/** Non-streaming text generation with Ollama or vLLM, at temperature 0. Never throws. */
class TemporalLLMClient {
 public:
    TemporalLLMClient(const std::string& runner, const std::string& engine, const std::string& model,
                      long timeoutSeconds = 180, int attempts = 3);

    /** The generated text (trimmed), or nullopt with *error set. */
    std::optional<std::string> generate(const std::string& prompt, std::string* error) const;

    static std::string requestUrl(const std::string& baseUrl, const std::string& engine);
    static std::string requestBody(const std::string& engine, const std::string& model, const std::string& prompt);

    /** Text from a complete (non-streamed) response body; nullopt if absent. Never throws. */
    static std::optional<std::string> parseResponse(const std::string& engine, const std::string& body);

    const std::string& baseUrl() const { return baseUrl_; }

 private:
    std::string baseUrl_;
    std::string engine_;
    std::string model_;
    long timeoutSeconds_;
    int attempts_;
};
