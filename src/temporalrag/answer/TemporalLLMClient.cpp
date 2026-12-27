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

#include "TemporalLLMClient.h"

#include <curl/curl.h>

#include <chrono>
#include <nlohmann/json.hpp>
#include <thread>

#include "../common/TextUtil.h"

using json = nlohmann::json;

namespace {

size_t appendToString(void* data, size_t size, size_t nmemb, void* userp) {
    static_cast<std::string*>(userp)->append(static_cast<char*>(data), size * nmemb);
    return size * nmemb;
}

}  // namespace

TemporalLLMClient::TemporalLLMClient(const std::string& runner, const std::string& engine, const std::string& model,
                                     long timeoutSeconds, int attempts)
    : baseUrl_(TemporalText::normalizeRunner(runner)),
      engine_(engine == "vllm" ? "vllm" : "ollama"),
      model_(model),
      timeoutSeconds_(timeoutSeconds),
      attempts_(attempts < 1 ? 1 : attempts) {}

std::string TemporalLLMClient::requestUrl(const std::string& baseUrl, const std::string& engine) {
    return baseUrl + (engine == "vllm" ? "/v1/chat/completions" : "/api/generate");
}

std::string TemporalLLMClient::requestBody(const std::string& engine, const std::string& model,
                                           const std::string& prompt) {
    json body;
    body["model"] = model;
    body["stream"] = false;
    if (engine == "vllm") {
        body["messages"] = json::array({{{"role", "user"}, {"content", prompt}}});
        body["temperature"] = 0;
        body["max_tokens"] = 512;
    } else {
        body["prompt"] = prompt;
        body["options"] = {{"temperature", 0}, {"num_ctx", 8192}, {"num_predict", 512}};
    }
    return body.dump(-1, ' ', false, json::error_handler_t::replace);
}

std::optional<std::string> TemporalLLMClient::parseResponse(const std::string& engine, const std::string& body) {
    try {
        const json response = json::parse(body);
        if (engine == "vllm") {
            if (response.contains("choices") && response["choices"].is_array() && !response["choices"].empty()) {
                // const operator[] on a missing key is undefined behaviour, so check with contains first.
                const json& choice = response["choices"][0];
                if (!choice.is_object() || !choice.contains("message")) return std::nullopt;
                const json& message = choice["message"];
                if (message.is_object() && message.contains("content") && message["content"].is_string()) {
                    return TemporalText::trim(message["content"].get<std::string>());
                }
            }
            return std::nullopt;
        }
        if (response.contains("response") && response["response"].is_string()) {
            return TemporalText::trim(response["response"].get<std::string>());
        }
    } catch (const std::exception&) {
        return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::string> TemporalLLMClient::generate(const std::string& prompt, std::string* error) const {
    const std::string url = requestUrl(baseUrl_, engine_);
    const std::string body = requestBody(engine_, model_, prompt);
    std::string lastError = "no attempt made";
    for (int attempt = 1; attempt <= attempts_; attempt++) {
        std::string response;
        CURL* curl = curl_easy_init();
        if (!curl) {
            lastError = "curl_easy_init failed";
            break;
        }
        struct curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, appendToString);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSeconds_);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        const CURLcode res = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        if (res != CURLE_OK) {
            lastError = std::string("cannot reach ") + url + ": " + curl_easy_strerror(res);
        } else if (httpCode != 200) {
            lastError = "HTTP " + std::to_string(httpCode) + " from " + url + ": " +
                        TemporalText::truncateUtf8(response, 200);
        } else {
            auto text = parseResponse(engine_, response);
            if (text && !text->empty()) return text;
            lastError = "empty or unreadable reply from " + url;
        }
        if (attempt < attempts_) std::this_thread::sleep_for(std::chrono::seconds(2 * attempt));
    }
    if (error) *error = lastError;
    return std::nullopt;
}
