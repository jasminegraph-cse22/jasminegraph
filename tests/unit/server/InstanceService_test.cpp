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

#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <map>
#include <string>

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
