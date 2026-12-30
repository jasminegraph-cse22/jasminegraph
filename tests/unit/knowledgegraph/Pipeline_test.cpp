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

#include "../../../src/knowledgegraph/construction/Pipeline.h"

#include <arpa/inet.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

TEST(PipelineTest, LocalFileIsNotReadFromHDFS) {
    const std::string inputPath = "/tmp/pipeline_test_input.txt";
    const std::string logPath = "/tmp/pipeline_test_log.txt";
    std::ofstream(inputPath) << "Robin Barton is an art dealer.\n";

    pid_t pid = fork();  // init() waits for workers, so run it in a process that can be stopped
    if (pid == 0) {
        if (!freopen(logPath.c_str(), "w", stdout)) _exit(1);
        // New objects often get memory that was used before
        void* memory = ::operator new(sizeof(Pipeline));
        memset(memory, 0xAB, sizeof(Pipeline));
        std::vector<JasmineGraphServer::worker> workers;
        auto* pipeline = new (memory) Pipeline(-1, inputPath, 1, 987655, "127.0.0.1", workers, {}, "ollama", "model",
                                               "2048", "0", 0);
        pipeline->init();
        _exit(0);
    }

    std::string log;
    for (int i = 0; i < 100 && log.find("Successfully opened local file") == std::string::npos; i++) {
        usleep(100000);
        std::ifstream file(logPath);
        log.assign(std::istreambuf_iterator<char>(file), {});
    }
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    unlink(inputPath.c_str());
    unlink(logPath.c_str());
    ASSERT_NE(log.find("Successfully opened local file"), std::string::npos) << log;
}

namespace {
/** Answers every message in the way a worker or the master does, and returns the messages */
std::string answerMessages(int socket) {
    std::string messages;
    char data[4096];
    for (ssize_t size; (size = recv(socket, data, sizeof(data), 0)) > 0;) {
        const std::string message(data, size);
        messages += message;
        std::string answer = JasmineGraphInstanceProtocol::OK;
        if (message == JasmineGraphInstanceProtocol::HANDSHAKE) answer = JasmineGraphInstanceProtocol::HANDSHAKE_OK;
        if (message == "127.0.0.1") answer = JasmineGraphInstanceProtocol::HOST_OK;
        // The graph's totals get no answer, but the next message may arrive together with them
        if (message.back() != '}') send(socket, answer.c_str(), answer.size(), MSG_NOSIGNAL);
    }
    return messages;
}
}  // namespace

TEST(PipelineTest, ContinuedBuildWithoutNewTextEnds) {
    const std::string inputPath = "/tmp/pipeline_test_no_new_text.txt";
    const std::string text = "Robin Barton is an art dealer.\n";
    std::ofstream(inputPath) << text;

    int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t addressSize = sizeof(address);
    ASSERT_EQ(bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)), 0);
    ASSERT_EQ(listen(listener, 5), 0);
    ASSERT_EQ(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &addressSize), 0);
    int master[2];
    ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, master), 0);

    pid_t pid = fork();  // a build that hangs must not stop the other tests
    if (pid == 0) {
        alarm(30);
        std::thread([listener] {
            for (int worker; (worker = accept(listener, nullptr, nullptr)) >= 0;) {
                std::thread(answerMessages, worker).detach();
            }
        }).detach();
        close(master[0]);
        JasmineGraphServer::worker worker;
        worker.hostname = "127.0.0.1";
        worker.port = ntohs(address.sin_port);
        worker.dataPort = worker.port;
        std::vector<JasmineGraphServer::worker> workers = {worker};
        Pipeline pipeline(master[1], inputPath, 1, 987656, "127.0.0.1", workers, {"runner"}, "ollama", "model", "2048",
                          "1", text.size());
        pipeline.init();
        _exit(0);
    }
    close(listener);
    close(master[1]);
    const std::string messages = answerMessages(master[0]);
    close(master[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    unlink(inputPath.c_str());
    EXPECT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0) << messages;
    // The next build must continue at the same place
    EXPECT_NE(messages.find("}" + std::to_string(text.size()) + "done"), std::string::npos) << messages;
}
