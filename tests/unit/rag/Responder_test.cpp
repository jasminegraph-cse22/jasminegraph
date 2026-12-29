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

#include "../../../src/rag/agent/Responder.h"

#include <gtest/gtest.h>

using json = nlohmann::json;

TEST(ResponderTest, DescribesEachPathInOneLine) {
    json result = json::parse(R"({"results": [
        {"score": 0.7, "pathObj": {
            "pathNodes": [{"id": "1", "name": "Pacific Edge Voices"}, {"id": "2", "name": "Der Lindberghflug"},
                          {"id": "3", "name": "Kurt Weill"}],
            "pathRels": [{"id": "4", "type": "performed", "direction": "right", "when": "2002", "where": "Berkeley"},
                         {"id": "5", "type": "created", "direction": "left"}]}},
        {"score": 0.6, "pathObj": {"pathNodes": [{"id": "6"}], "pathRels": []}}
    ]})");
    ASSERT_EQ(Responder::describePaths(result),
              "- Pacific Edge Voices --performed (when: 2002, where: Berkeley)--> Der Lindberghflug <--created-- "
              "Kurt Weill\n- 6\n");
}

TEST(ResponderTest, DescribesNothingWithoutResults) {
    ASSERT_EQ(Responder::describePaths(json::parse(R"({"results": []})")), "");
}
