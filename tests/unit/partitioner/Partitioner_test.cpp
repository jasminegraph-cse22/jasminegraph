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

#include "../../../src/partitioner/stream/Partitioner.h"

#include <string>

#include "gtest/gtest.h"

TEST(PartitionerTest, NewEdgesFollowRestoredEntities) {
    Partitioner partitioner(3, 1, spt::Algorithms::FENNEL, nullptr, true);
    for (const std::string neighbour : {"2", "6", "7", "8"}) {
        partitioner.addExistingEdge({"1", neighbour}, 2);
    }
    partitioner.addExistingEdge({"3", "4"}, 1);

    ASSERT_EQ(partitioner.addEdge({"1", "2"})[0].second, 2);
    ASSERT_EQ(partitioner.addEdge({"3", "4"})[0].second, 1);
    ASSERT_EQ(partitioner.addEdge({"1", "5"})[0].second, 2);  // next to the known neighbours
}
