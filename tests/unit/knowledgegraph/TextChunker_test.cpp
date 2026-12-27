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

#include "../../../src/knowledgegraph/construction/TextChunker.h"

#include <vector>

#include "../../../src/knowledgegraph/construction/TupleStreamer.cpp"
#include "gtest/gtest.h"

static std::vector<std::string> chunksOf(const std::string& text, size_t blockSize, size_t overlap) {
    TextChunker chunker(overlap);
    std::vector<std::string> chunks;
    int64_t bytesRead = 0;
    for (size_t i = 0; i < text.size(); i += blockSize) {
        std::string chunk = chunker.add(text.substr(i, blockSize), i + blockSize >= text.size());
        if (!chunk.empty()) {
            chunks.push_back(chunk);
            bytesRead += chunker.takeBytesRead();
        }
    }
    EXPECT_EQ(bytesRead, text.size());
    return chunks;
}

static std::string numberedLines(int count, int linesPerParagraph) {
    std::string text;
    for (int i = 0; i < count; i++) {
        text += "This is line " + std::to_string(i) + ((i + 1) % linesPerParagraph ? "\n" : "\n\n");
    }
    return text + "The last line has no newline.";
}

TEST(TextChunkerTest, SmallFileIsOneChunk) {
    const std::string text = "First line.\nSecond line.\nLast line without a newline.";
    ASSERT_EQ(chunksOf(text, 2048, 0), std::vector<std::string>{text});
}

TEST(TextChunkerTest, ChunksWithoutOverlapAddUpToTheText) {
    for (int linesPerParagraph : {1, 7, 1000}) {
        const std::string text = numberedLines(200, linesPerParagraph);
        const auto chunks = chunksOf(text, 256, 0);
        std::string joined;
        for (const auto& chunk : chunks) joined += chunk;
        ASSERT_EQ(joined, text);
        for (size_t i = 0; i + 1 < chunks.size(); i++) ASSERT_EQ(chunks[i].back(), '\n');
    }
}

TEST(TextChunkerTest, OverlapRepeatsTextAndLosesNone) {
    // One paragraph break near the start must not make the pending text grow, or be cut again and again.
    const std::string text = "Title\n\n" + numberedLines(200, 1000);
    const auto chunks = chunksOf(text, 256, 76);
    size_t covered = 0;
    for (const auto& chunk : chunks) {
        const size_t position = text.find(chunk);
        ASSERT_NE(position, std::string::npos);
        ASSERT_LE(position, covered);                 // no gap
        ASSERT_GT(position + chunk.size(), covered);  // every chunk adds new text
        ASSERT_LE(chunk.size(), 3 * 256);
        covered = position + chunk.size();
    }
    ASSERT_EQ(covered, text.size());
}

TEST(TupleStreamerTest, NullWhenOrWhereKeepsTheOtherField) {
    const auto propertiesOf = [](const std::string& tuple) {
        nlohmann::json properties = nlohmann::json::object();
        TupleStreamer::addWhenAndWhere(nlohmann::json::parse(tuple), properties);
        return properties.dump();
    };
    ASSERT_EQ(propertiesOf(R"(["a","b","c","d","e"])"), "{}");
    ASSERT_EQ(propertiesOf(R"(["a","b","c","d","e","7 July 2006",null])"), R"({"when":"7 July 2006"})");
    ASSERT_EQ(propertiesOf(R"(["a","b","c","d","e",null,"Chennai"])"), R"({"where":"Chennai"})");
    ASSERT_EQ(propertiesOf(R"(["a","b","c","d","e","",null])"), "{}");
    ASSERT_EQ(propertiesOf(R"(["a","b","c","d","e","2006","Chennai"])"), R"({"when":"2006","where":"Chennai"})");
}
