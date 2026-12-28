/**
Copyright 2021 JasmineGraph Team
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

#ifndef JASMINEGRAPH_JOBSCHEDULER_H
#define JASMINEGRAPH_JOBSCHEDULER_H

#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "../../../metadb/SQLiteDBInterface.h"
#include "../../../performance/metrics/PerformanceUtil.h"
#include "../../../performancedb/PerformanceSQLiteDBInterface.h"
#include "../CoreConstants.h"
#include "../domain/JobRequest.h"
#include "../domain/JobResponse.h"

class JobScheduler {
 public:
    JobScheduler(SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB);

    JobScheduler();

    /** Stops the scheduler thread. */
    ~JobScheduler();

    void init();

    static void processJob(JobRequest request, SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB);

    static void executeJob(JobRequest request, SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB);

    void pushJob(JobRequest jobDetails);

    /**
     * Waits until there are jobs and removes all of them from the queue. Returns them with the highest priority
     * first, or nothing if the scheduler is stopping.
     */
    std::vector<JobRequest> takeWaitingJobs();

    JobResponse getResult(JobRequest jobRequest);

    SQLiteDBInterface *sqlite;
    PerformanceSQLiteDBInterface *perfSqlite;
    static std::vector<std::future<void>> intermRes;

 private:
    std::priority_queue<JobRequest> jobQueue;
    bool stopping = false;
    std::mutex jobQueueMutex;  // protects jobQueue and stopping
    std::condition_variable jobQueueChanged;
    std::thread schedulerThread;
};

inline bool operator<(const JobRequest& lhs, const JobRequest& rhs) { return lhs.priority < rhs.priority; }

#endif  // JASMINEGRAPH_JOBSCHEDULER_H
