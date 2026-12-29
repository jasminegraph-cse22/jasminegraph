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

#include "../../../src/nativestore/NodeManager.h"

#include <sys/wait.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "../../../src/util/Utils.h"
#include "gtest/gtest.h"

class NodeManagerTest : public ::testing::Test {
 protected:
    const std::string folder = Utils::getJasmineGraphProperty("org.jasminegraph.server.instance.datafolder");
    const std::string prefix = "g987654_p0";
    const std::string indexPath = folder + "/" + prefix + "_nodes.index.db";
    const size_t entrySize = 43 + sizeof(unsigned int);

    void SetUp() override {
        std::filesystem::create_directories(folder);
        removeFiles();
    }

    void TearDown() override {
        NodeManager::closeFiles();
        removeFiles();
    }

    int countFiles(const std::string& start) {
        int count = 0;
        for (const auto& file : std::filesystem::directory_iterator(folder)) {
            count += file.path().filename().string().rfind(start, 0) == 0;
        }
        return count;
    }

    void removeFiles() {
        for (const auto& file : std::filesystem::directory_iterator(folder)) {
            if (file.path().filename().string().rfind(prefix, 0) == 0) std::filesystem::remove(file.path());
        }
    }

    static GraphConfig config() {
        GraphConfig gc;
        gc.graphID = 987654;
        gc.partitionID = 0;
        gc.maxLabelSize = 43;
        gc.openMode = NodeManager::FILE_MODE;
        return gc;
    }

    static std::string read(std::istream& file) { return std::string(std::istreambuf_iterator<char>(file), {}); }
};

TEST_F(NodeManagerTest, RequestProcessKeepsIndexFile) {
    NodeManager nodeManager(config());
    nodeManager.addCentralEdge({"1", "2"});
    std::ofstream(indexPath, std::ios::trunc) << "newer index";

    pid_t pid = fork();
    if (pid == 0) {
        nodeManager.close();
        _exit(0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    ASSERT_EQ(status, 0);

    std::ifstream index(indexPath);
    ASSERT_EQ(read(index), "newer index");
}

TEST_F(NodeManagerTest, WritingIndexDoesNotDisturbReaders) {
    NodeManager nodeManager(config());
    nodeManager.addCentralEdge({"1", "2"});
    nodeManager.edgeIndex.insert({"edge", 7});
    nodeManager.edgeIndex.insert({std::string(60, 'x'), 8});  // too long for the file
    std::ofstream(indexPath, std::ios::trunc) << "old index";

    std::ifstream reader(indexPath);
    nodeManager.close();
    ASSERT_EQ(read(reader), "old index");
    ASSERT_EQ(std::filesystem::file_size(indexPath), 2 * entrySize);
    ASSERT_EQ(countFiles(prefix + "_nodes.index.db"), 1);

    NodeManager reopened(config());
    ASSERT_EQ(reopened.nodeIndex, nodeManager.nodeIndex);
    ASSERT_EQ(reopened.edgeIndex, (std::unordered_map<std::string, unsigned int>{{"edge", 7}}));
}
