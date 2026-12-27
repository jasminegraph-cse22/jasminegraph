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

#pragma once

#include "../../frontend/core/executor/AbstractExecutor.h"
#include "../../metadb/SQLiteDBInterface.h"
#include "../../performancedb/PerformanceSQLiteDBInterface.h"

/**
 * GQSM executor for the "tgraphrag" job type (registered in ExecutorFactory). Runs
 * TemporalRagCoordinator::answer, records the run time as the graph's tgraphrag SLA when calibration is on,
 * and posts the JobResponse the frontend waits for.
 */
class TemporalGraphRagExecutor : public AbstractExecutor {
 public:
    TemporalGraphRagExecutor(SQLiteDBInterface* db, PerformanceSQLiteDBInterface* perfDb, JobRequest jobRequest);
    void execute() override;

 private:
    SQLiteDBInterface* sqlite;
    PerformanceSQLiteDBInterface* perfDB;
};
