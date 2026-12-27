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

#include <sys/socket.h>
#include <unistd.h>

#include <string>
#include <thread>

#include "../../../src/temporalrag/common/TextUtil.h"
#include "../../../src/temporalrag/common/WireFormat.h"
#include "../../../src/temporalrag/extraction/JsonObjectStream.h"
#include "gtest/gtest.h"

TEST(TemporalTextTest, CanonicalKeyKeepsLettersAndDigits) {
    EXPECT_EQ(TemporalText::canonicalKey("  Radio City (India) "), "radio_city_india");
    EXPECT_EQ(TemporalText::canonicalKey("Ashit Kukian"), "ashit_kukian");
    EXPECT_EQ(TemporalText::canonicalKey("--"), "");
    // Non-ASCII bytes are kept, so names in other scripts do not collapse to an empty key.
    EXPECT_EQ(TemporalText::canonicalKey("Bengal\xC3\xBAru"), "bengal\xC3\xBAru");
}

TEST(TemporalTextTest, TruncateUtf8NeverSplitsACharacter) {
    const std::string text = "ab\xC3\xA9";  // "abé": é is two bytes
    EXPECT_EQ(TemporalText::truncateUtf8(text, 10), text);
    EXPECT_EQ(TemporalText::truncateUtf8(text, 3), "ab");
    EXPECT_EQ(TemporalText::truncateUtf8(text, 4), text);
    EXPECT_EQ(TemporalText::truncateUtf8("", 0), "");
}

TEST(TemporalTextTest, NormalizeRunner) {
    EXPECT_EQ(TemporalText::normalizeRunner("http://ollama:11434:1"), "http://ollama:11434");
    EXPECT_EQ(TemporalText::normalizeRunner("ollama:11434"), "http://ollama:11434");
    EXPECT_EQ(TemporalText::normalizeRunner("https://llm.example:8000/"), "https://llm.example:8000");
    EXPECT_EQ(TemporalText::normalizeRunner(" http://a:1:2, http://b:3:4"), "http://a:1");
}

TEST(TemporalTextTest, TrimLowerStartsWith) {
    EXPECT_EQ(TemporalText::trim(" \t a b \r\n"), "a b");
    EXPECT_EQ(TemporalText::toLower("AbC1"), "abc1");
    EXPECT_TRUE(TemporalText::startsWith("temporal-ollama", "temporal-"));
    EXPECT_FALSE(TemporalText::startsWith("temp", "temporal-"));
}

TEST(TemporalWireTest, FramesSurviveASocket) {
    int fds[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    const std::string big(300000, 'x');  // larger than one socket buffer: needs the send/recv loops
    std::thread writer([&]() {
        EXPECT_TRUE(TemporalWire::sendFrame(fds[0], "hello"));
        EXPECT_TRUE(TemporalWire::sendFrame(fds[0], ""));
        EXPECT_TRUE(TemporalWire::sendFrame(fds[0], big));
    });
    EXPECT_EQ(TemporalWire::recvFrame(fds[1]).value_or("?"), "hello");
    EXPECT_EQ(TemporalWire::recvFrame(fds[1]).value_or("?"), "");
    EXPECT_EQ(TemporalWire::recvFrame(fds[1]).value_or("?"), big);
    writer.join();
    close(fds[0]);
    EXPECT_FALSE(TemporalWire::recvFrame(fds[1]).has_value());  // peer closed
    close(fds[1]);
}

TEST(TemporalWireTest, RejectsOversizedFrame) {
    int fds[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
    ASSERT_TRUE(TemporalWire::sendFrame(fds[0], std::string(100, 'y')));
    EXPECT_FALSE(TemporalWire::recvFrame(fds[1], 10).has_value());
    close(fds[0]);
    close(fds[1]);
}

TEST(JsonObjectStreamTest, FindsObjectsAcrossPieces) {
    JsonObjectStream stream;
    EXPECT_TRUE(stream.feed("```json\n{\"s\":\"a {b}\",").empty());
    auto objects = stream.feed("\"p\":\"x\\\"}\"}\n{\"s\":\"c\"}{\"s\"");
    ASSERT_EQ(objects.size(), 2u);
    EXPECT_EQ(objects[0], "{\"s\":\"a {b}\",\"p\":\"x\\\"}\"}");
    EXPECT_EQ(objects[1], "{\"s\":\"c\"}");
    objects = stream.feed(":{\"n\":1}}\n```");
    ASSERT_EQ(objects.size(), 1u);
    EXPECT_EQ(objects[0], "{\"s\":{\"n\":1}}");
}

TEST(JsonObjectStreamTest, DropsRunawayObjectAndRecovers) {
    JsonObjectStream stream;
    EXPECT_TRUE(stream.feed("{\"s\":\"" + std::string(JsonObjectStream::MAX_OBJECT_BYTES + 10, 'z')).empty());
    stream.reset();
    auto objects = stream.feed("{\"s\":\"ok\"}");
    ASSERT_EQ(objects.size(), 1u);
    EXPECT_EQ(objects[0], "{\"s\":\"ok\"}");
}
