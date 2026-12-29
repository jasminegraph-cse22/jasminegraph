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

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstring>
#include <fstream>
#include <iterator>
#include <new>
#include <string>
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
