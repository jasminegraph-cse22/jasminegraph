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

#include "../../../src/server/JasmineGraphInstanceService.h"

#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "../../../src/knowledgegraph/construction/Pipeline.h"
#include "../../../src/server/JasmineGraphInstanceProtocol.h"
#include "gtest/gtest.h"

TEST(InstanceServiceTest, AcceptsAgentPlanBeforeReadingFields) {
    int sockets[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);

    pid_t pid = fork();  // the worker handles each question in its own process
    if (pid == 0) {
        close(sockets[0]);
        std::map<std::string, JasmineGraphIncrementalLocalStore*> stores;
        auto* arguments = new instanceservicesessionargs();
        arguments->connFd = sockets[1];
        arguments->cmd = JasmineGraphInstanceProtocol::AGENT_PLAN;
        arguments->incrementalLocalStore = &stores;
        instanceservicesession(arguments);
        _exit(0);
    }
    close(sockets[1]);

    timeval timeout = {5, 0};
    setsockopt(sockets[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    char reply[64] = {0};
    ssize_t size = recv(sockets[0], reply, sizeof(reply) - 1, 0);
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    close(sockets[0]);
    ASSERT_GT(size, 0) << "The worker sent nothing";
    ASSERT_EQ(std::string(reply), JasmineGraphInstanceProtocol::OK);
}

TEST(InstanceServiceTest, ContinuedBuildKnowsStoredEntities) {
    const std::string folder = Utils::getJasmineGraphProperty("org.jasminegraph.server.instance.datafolder");
    const std::string prefix = "g987653_p";
    auto removeFiles = [&]() {
        for (const auto& file : std::filesystem::directory_iterator(folder)) {
            if (file.path().filename().string().rfind(prefix, 0) == 0) std::filesystem::remove(file.path());
        }
    };
    std::filesystem::create_directories(folder);
    removeFiles();

    JasmineGraphIncrementalLocalStore store(987653, 0, NodeManager::FILE_MODE, false);
    store.addEdgeFromJson({{"EdgeType", "Local"},
                           {"source", {{"id", "3"}, {"pid", 0}, {"properties", {{"id", "3"}, {"name", "Lagos"}}}}},
                           {"destination", {{"id", "5"}, {"pid", 0}, {"properties", {{"id", "5"}, {"name", "N. A."}}}}},
                           {"properties", {{"id", "8"}, {"type", "is in"}}}});
    store.nm->close();

    json content = json::parse(JasmineGraphInstanceService::readKGPartition(987653, 0));
    std::sort(content["nodes"].begin(), content["nodes"].end());
    ASSERT_EQ(content["nodes"].dump(), R"([["3","Lagos"],["5","N. A."]])");
    ASSERT_EQ(content["edges"].dump(), R"([["3","5","8","is in"]])");
    ASSERT_EQ(JasmineGraphInstanceService::readKGPartition(987653, 1), R"({"edges":[],"nodes":[]})");
    ASSERT_FALSE(std::filesystem::exists(folder + "/" + prefix + "1_nodes.db"));

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr*>(&address), size), 0);
    ASSERT_EQ(listen(listener, 2), 0);
    ASSERT_EQ(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size), 0);
    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < 2; i++) {  // one connection per partition
            std::map<std::string, JasmineGraphIncrementalLocalStore*> stores;
            auto* arguments = new instanceservicesessionargs();
            arguments->connFd = accept(listener, nullptr, nullptr);
            arguments->cmd = JasmineGraphInstanceProtocol::HANDSHAKE;
            char data[INSTANCE_DATA_LENGTH + 1];
            Utils::read_str_wrapper(arguments->connFd, data, INSTANCE_DATA_LENGTH, true);
            arguments->incrementalLocalStore = &stores;
            instanceservicesession(arguments);
        }
        _exit(0);
    }
    close(listener);

    JasmineGraphServer::worker worker;
    worker.hostname = "127.0.0.1";
    worker.port = ntohs(address.sin_port);
    std::vector<JasmineGraphServer::worker> workers(2, worker);
    Pipeline pipeline(-1, "", 2, 987653, "127.0.0.1", workers, {}, "ollama", "model", "2048", "0", 1);
    testing::internal::CaptureStdout();
    bool loaded = pipeline.loadExistingGraph();
    bool loadedWithoutWorker = pipeline.loadExistingGraph();
    std::string log = testing::internal::GetCapturedStdout();
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    removeFiles();
    ASSERT_TRUE(loaded) << log;
    ASSERT_NE(log.find("2 entities, 1 facts, next entity ID 6"), std::string::npos) << log;
    ASSERT_FALSE(loadedWithoutWorker);
}
