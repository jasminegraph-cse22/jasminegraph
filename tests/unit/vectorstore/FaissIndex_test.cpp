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

#include "../../../src/vectorstore/FaissIndex.h"

#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

class FaissIndexTest : public ::testing::Test {
 protected:
    const std::string path = "/tmp/faiss_index_test_" + std::to_string(getpid()) + ".index";

    void TearDown() override {
        FaissIndex::dropInstances(path);
        removeFiles();
    }

    void removeFiles() {
        std::remove(path.c_str());
        std::remove((path + ".map").c_str());
    }

    bool filesExist() { return std::ifstream(path).good() && std::ifstream(path + ".map").good(); }

    /** Forks a process like the one of a worker request, which optionally adds an embedding before it exits. */
    void runForkedProcess(bool addEmbedding) {
        pid_t pid = fork();
        if (pid == 0) {
            if (addEmbedding) {
                FaissIndex::getInstance(2, path)->add({3, 4}, "b");
            }
            exit(0);
        }
        int status = 0;
        ASSERT_EQ(waitpid(pid, &status, 0), pid);
        ASSERT_EQ(status, 0);
    }
};

TEST_F(FaissIndexTest, ForkedProcessDoesNotWriteAnIndexItDidNotChange) {
    FaissIndex::getInstance(2, path)->add({1, 2}, "a");
    runForkedProcess(false);
    ASSERT_FALSE(filesExist());
}

TEST_F(FaissIndexTest, ForkedProcessWritesAnIndexItChanged) {
    runForkedProcess(true);
    ASSERT_TRUE(filesExist());
    ASSERT_EQ(FaissIndex::getInstance(2, path)->getEmbeddingById("b"), std::vector<float>({3, 4}));
}

TEST_F(FaissIndexTest, NodeKeepsItsFirstEmbedding) {
    FaissIndex* index = FaissIndex::getInstance(2, path);
    ASSERT_EQ(index->add({1, 2}, "a"), 0);
    ASSERT_EQ(index->add({3, 4}, "a"), 0);
    ASSERT_EQ(index->search({3, 4}, 5).size(), 1);
}

TEST_F(FaissIndexTest, SearchSkipsEmbeddingsWithoutNode) {
    FaissIndex* index = FaissIndex::getInstance(2, path);
    index->add({1, 1}, "a");
    index->add({2, 2}, "b");
    index->add({3, 3}, "c");
    index->save();
    FaissIndex::dropInstances(path);

    // Leave only b and c in the map, like an index in which the first embedding lost its node
    std::ofstream map(path + ".map", std::ios::binary);
    auto writeNumber = [&map](size_t number) { map.write(reinterpret_cast<const char*>(&number), sizeof(number)); };
    writeNumber(2);
    for (size_t id : {1, 2}) {
        writeNumber(1);
        map.put(static_cast<char>('a' + id));
        writeNumber(id);
    }
    map.close();

    auto results = FaissIndex::getInstance(2, path)->search({1, 1}, 2);
    ASSERT_EQ(results.size(), 2);
    ASSERT_EQ(results[0].first, 1);
    ASSERT_EQ(results[1].first, 2);
}

TEST_F(FaissIndexTest, ReloadFindsEmbeddingsOfOtherProcess) {
    FaissIndex* index = FaissIndex::getInstance(2, path);
    index->add({1, 2}, "a");
    index->save();
    runForkedProcess(true);
    ASSERT_FALSE(index->isEmbeddingExist("b"));

    index->reloadIfChanged();
    ASSERT_EQ(index->getEmbeddingById("b"), std::vector<float>({3, 4}));
    ASSERT_EQ(index->search({1, 2}, 5).size(), 2);
}

TEST_F(FaissIndexTest, ReloadKeepsUnsavedEmbeddings) {
    FaissIndex* index = FaissIndex::getInstance(2, path);
    index->add({1, 2}, "a");
    index->save();
    runForkedProcess(true);
    index->add({5, 6}, "c");
    index->reloadIfChanged();
    ASSERT_EQ(index->getEmbeddingById("c"), std::vector<float>({5, 6}));
}
