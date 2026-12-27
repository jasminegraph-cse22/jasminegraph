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

#include "TemporalTupleStreamer.h"

#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <nlohmann/json.hpp>
#include <thread>

#include "../../util/logger/Logger.h"
#include "../common/TextUtil.h"
#include "ExtractionPrompt.h"
#include "TemporalFact.h"

using json = nlohmann::json;

Logger temporal_streamer_logger;

namespace {

const char END_MARKER[] = "-1";

struct CurlContext {
    TemporalTupleStreamer::ChunkState* state;
};

size_t onStreamData(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t total = size * nmemb;
    auto* ctx = static_cast<CurlContext*>(userdata);
    TemporalTupleStreamer::ChunkState& state = *ctx->state;
    state.pendingLine.append(ptr, total);
    size_t newline;
    while ((newline = state.pendingLine.find('\n')) != std::string::npos) {
        const std::string line = state.pendingLine.substr(0, newline);
        state.pendingLine.erase(0, newline + 1);
        bool done = false;
        auto text = TemporalTupleStreamer::textFromStreamLine(line, state.engine, &done);
        if (text) TemporalTupleStreamer::consumeModelText(state, *text);
        if (done) state.sawDone = true;
    }
    return total;  // never abort the transfer: bad facts are skipped, not retried
}

}  // namespace

TemporalTupleStreamer::TemporalTupleStreamer(const std::string& model, const std::string& host,
                                             const std::string& engine)
    : model_(model), host_(TemporalText::normalizeRunner(host)), engine_(engine == "vllm" ? "vllm" : "ollama") {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

std::string TemporalTupleStreamer::buildRequestBody(const std::string& model, const std::string& engine,
                                                    const std::string& chunkText) {
    const std::string prompt = TemporalPrompts::EXTRACTION + chunkText + "\n";
    json body;
    body["model"] = model;
    body["stream"] = true;
    if (engine == "vllm") {
        body["messages"] = json::array({{{"role", "user"}, {"content", prompt}}});
        body["temperature"] = 0;
        body["max_tokens"] = 4096;
    } else {
        body["prompt"] = prompt;
        body["options"] = {{"temperature", 0}, {"num_ctx", 8192}, {"num_predict", 4096}};
    }
    return body.dump(-1, ' ', false, json::error_handler_t::replace);  // chunk text may hold broken UTF-8
}

std::optional<std::string> TemporalTupleStreamer::textFromStreamLine(const std::string& rawLine,
                                                                     const std::string& engine, bool* done) {
    std::string line = TemporalText::trim(rawLine);
    if (line.empty()) return std::nullopt;
    try {
        if (engine == "vllm") {
            if (!TemporalText::startsWith(line, "data:")) return std::nullopt;
            line = TemporalText::trim(line.substr(5));
            if (line == "[DONE]") {
                if (done) *done = true;
                return std::nullopt;
            }
            const json event = json::parse(line);
            if (!event.contains("choices") || !event["choices"].is_array() || event["choices"].empty()) {
                return std::nullopt;
            }
            const json& choice = event["choices"][0];
            if (choice.contains("delta") && choice["delta"].contains("content") &&
                choice["delta"]["content"].is_string()) {
                return choice["delta"]["content"].get<std::string>();
            }
            if (choice.contains("text") && choice["text"].is_string()) return choice["text"].get<std::string>();
            return std::nullopt;
        }
        const json event = json::parse(line);
        if (event.contains("error")) {
            temporal_streamer_logger.error("LLM error: " + event["error"].dump());
            return std::nullopt;
        }
        if (event.value("done", false) && done) *done = true;
        if (event.contains("response") && event["response"].is_string()) {
            return event["response"].get<std::string>();
        }
    } catch (const std::exception& e) {
        temporal_streamer_logger.warn("Ignoring unreadable stream line: " + std::string(e.what()));
    }
    return std::nullopt;
}

void TemporalTupleStreamer::consumeModelText(ChunkState& state, const std::string& text) {
    for (const std::string& objectText : state.objects.feed(text)) {
        json fact;
        try {
            fact = json::parse(objectText);
        } catch (const std::exception&) {
            state.droppedFacts++;
            temporal_streamer_logger.warn("Skipping invalid JSON fact: " + objectText);
            continue;
        }
        std::string reason;
        auto edge = TemporalFact::toEdgeJson(fact, &reason, state.sourceText);
        if (!edge) {
            state.droppedFacts++;
            temporal_streamer_logger.debug("Dropped fact (" + reason + "): " + objectText);
            continue;
        }
        state.validFacts++;
        const std::string edgeId = (*edge)["properties"]["id"].get<std::string>();
        if (state.emittedIds && !state.emittedIds->insert(edgeId).second) continue;  // already written
        if (state.buffer) state.buffer->add(edge->dump(-1, ' ', false, json::error_handler_t::replace));
    }
}

void TemporalTupleStreamer::streamChunk(const std::string& chunkKey, const std::string& chunkText,
                                        SharedBuffer& tupleBuffer) {
    std::unordered_set<std::string> emittedIds;
    const std::string url = host_ + (engine_ == "vllm" ? "/v1/chat/completions" : "/api/generate");
    const std::string body = buildRequestBody(model_, engine_, chunkText);
    temporal_streamer_logger.info("Temporal extraction of chunk " + chunkKey + " (" +
                                  std::to_string(chunkText.size()) + " bytes) via " + url);

    for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
        ChunkState state;
        state.emittedIds = &emittedIds;
        state.buffer = &tupleBuffer;
        state.engine = engine_;
        state.sourceText = &chunkText;
        CurlContext ctx{&state};

        CURL* curl = curl_easy_init();
        if (!curl) {
            temporal_streamer_logger.error("curl_easy_init failed");
            break;
        }
        struct curl_slist* headers = curl_slist_append(nullptr, "Content-Type: application/json");
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onStreamData);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 240L);  // allows a cold model load
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        const CURLcode res = curl_easy_perform(curl);
        long httpCode = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &httpCode);
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);

        // A last line without a trailing newline.
        if (!state.pendingLine.empty()) {
            bool done = false;
            auto text = textFromStreamLine(state.pendingLine, engine_, &done);
            if (text) consumeModelText(state, *text);
            state.pendingLine.clear();
        }

        temporal_streamer_logger.info("Chunk " + chunkKey + " attempt " + std::to_string(attempt) +
                                      ": curl=" + curl_easy_strerror(res) + " http=" + std::to_string(httpCode) +
                                      " valid=" + std::to_string(state.validFacts) +
                                      " dropped=" + std::to_string(state.droppedFacts) +
                                      " written=" + std::to_string(emittedIds.size()));
        const bool transportOk = res == CURLE_OK && httpCode == 200;
        // Retry on transport errors, and once when a reply came back with no usable fact at all.
        const bool retry = !transportOk || (state.validFacts == 0 && state.droppedFacts > 0 && attempt == 1);
        if (!retry) break;
        if (attempt < MAX_ATTEMPTS) std::this_thread::sleep_for(std::chrono::seconds(2 * attempt));
    }
    tupleBuffer.add(END_MARKER);
}
