/**
Copyright 2024 JasmineGraph Team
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

#include "../../../src/util/Utils.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

std::string testSample =
    "apiVersion: v1\n"
    "kind: Pod\n"
    "metadata:\n"
    "  labels:\n"
    "    service: <name>\n"
    "spec:\n"
    "  containers:\n"
    "    - name: <name>";

TEST(UtilsTest, TestGetJasmineGraphProperty) {
    ASSERT_EQ(Utils::getJasmineGraphProperty("org.jasminegraph.server.host"), "172.28.5.7");
}

TEST(UtilsTest, TestGetFileContentAsString) {
    auto actual = Utils::getFileContentAsString(TEST_RESOURCE_DIR "sample.yaml");
    ASSERT_EQ(testSample, actual);
}

TEST(UtilsTest, TestReplaceAll) {
    std::string expected =
        "apiVersion: v1\n"
        "kind: Pod\n"
        "metadata:\n"
        "  labels:\n"
        "    service: jasminegraph\n"
        "spec:\n"
        "  containers:\n"
        "    - name: jasminegraph";
    std::string actual = Utils::replaceAll(testSample, "<name>", "jasminegraph");
    ASSERT_EQ(actual, expected);
}

TEST(UtilsTest, TestWriteFileContent) {
    Utils::writeFileContent(TEST_RESOURCE_DIR "temp/sample.yaml", testSample);
    std::string actual = Utils::getFileContentAsString(TEST_RESOURCE_DIR "temp/sample.yaml");
    ASSERT_EQ(actual, testSample);
}

TEST(UtilsTest, TestGetJsonStringFromYamlFile) {
    std::string expected =
        R"({"apiVersion":"v1","kind":"Pod","metadata":{"labels":{"service":"<name>"}},"spec":{"containers":[{"name":"<name>"}]}})";
    std::string actual = Utils::getJsonStringFromYamlFile(TEST_RESOURCE_DIR "sample.yaml");
    ASSERT_EQ(actual, expected);
}

TEST(UtilsTest, TestParseLLMRunner) {
    using Runner = std::pair<std::string, int>;
    ASSERT_EQ(Utils::parseLLMRunner("http://ollama:11434"), Runner("http://ollama:11434", 1));
    ASSERT_EQ(Utils::parseLLMRunner(" http://ollama:11434:4\r\n"), Runner("http://ollama:11434", 4));
    ASSERT_EQ(Utils::parseLLMRunner("ollama:11434:2"), Runner("ollama:11434", 2));
    ASSERT_EQ(Utils::parseLLMRunner("http://ollama"), Runner("http://ollama", 1));
    ASSERT_EQ(Utils::parseLLMRunner("https://llm.example.com:3"), Runner("https://llm.example.com", 3));
    ASSERT_EQ(Utils::parseLLMRunner("https://llm.example.com:8443"), Runner("https://llm.example.com:8443", 1));
    ASSERT_EQ(Utils::parseLLMRunner("https://llm.example.com:8443:2"), Runner("https://llm.example.com:8443", 2));
}

TEST(UtilsTest, TestExpandLLMRunners) {
    std::vector<std::string> streams = {"http://a:1234", "http://a:1234", "http://b:1234"};
    ASSERT_EQ(Utils::expandLLMRunners("http://a:1234:2, http://b:1234,"), streams);
    std::vector<std::string> servers = {"http://a:1234", "http://b:1234"};
    ASSERT_EQ(Utils::getUniqueLLMRunners("http://a:1234:2,http://b:1234,http://A:1234"), servers);
    ASSERT_TRUE(Utils::getUniqueLLMRunners(" ").empty());
}

TEST(UtilsTest, TestGetGraphIDFromFileName) {
    ASSERT_EQ(Utils::getGraphIDFromFileName("7_centralstore_0"), "7");
    ASSERT_EQ(Utils::getGraphIDFromFileName("g12_p0_nodes.db"), "12");
    ASSERT_EQ(Utils::getGraphIDFromFileName("g12_p1_faiss.index.map"), "12");
    ASSERT_EQ(Utils::getGraphIDFromFileName("g12_notes.txt"), "");
    ASSERT_EQ(Utils::getGraphIDFromFileName("graph1_part0_nodes.dict"), "");
    ASSERT_EQ(Utils::getGraphIDFromFileName("catalog.txt"), "");
}

TEST(UtilsTest, TestResolveHostFromManyThreads) {
    std::atomic<int> wrong{0};
    std::vector<std::thread> threads;
    for (int t = 1; t <= 16; t++) {
        threads.emplace_back([t, &wrong] {
            const std::string host = "127.0.0." + std::to_string(t);
            for (int i = 0; i < 2000; i++) {
                sockaddr_in address = {};
                if (!Utils::resolveHost(host, address) || address.sin_addr.s_addr != inet_addr(host.c_str())) wrong++;
            }
        });
    }
    for (auto& thread : threads) thread.join();
    ASSERT_EQ(wrong, 0);

    sockaddr_in address = {};
    ASSERT_FALSE(Utils::resolveHost("no-such-host.invalid", address));
}

TEST(UtilsTest, TestResolveHostInForkedProcess) {
    std::atomic<bool> stop{false};
    std::vector<std::thread> lookups;
    for (int i = 0; i < 4; i++) {
        lookups.emplace_back([&stop]() {
            hostent entry;
            hostent* result;
            char buffer[4096];
            int error;
            while (!stop) {
                gethostbyname_r("127.0.0.1", &entry, buffer, sizeof(buffer), &result, &error);
            }
        });
    }

    int hanging = 0;
    for (int i = 0; i < 300 && hanging == 0; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            alarm(5);  // ends this process if it waits for a lock that nobody will release
            sockaddr_in address = {};
            _exit(Utils::resolveHost("127.0.0.1", address) ? 0 : 1);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        hanging += status != 0;
    }
    stop = true;
    for (auto& lookup : lookups) {
        lookup.join();
    }
    ASSERT_EQ(hanging, 0);
}
