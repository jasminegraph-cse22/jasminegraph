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

#include "../../../src/frontend/core/scheduler/JobScheduler.h"

#include <future>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"

static JobRequest jobWith(const std::string& id, int priority = 1) {
    JobRequest job;
    job.setJobId(id);
    job.setPriority(priority);
    return job;
}

TEST(JobSchedulerTest, JobsAddedAtTheSameTimeAreAllKept) {
    const int threadCount = 16;
    const int jobsPerThread = 1000;
    JobScheduler scheduler(nullptr, nullptr);
    std::vector<std::thread> threads;
    for (int t = 0; t < threadCount; t++) {
        threads.emplace_back([&scheduler, t] {
            for (int i = 0; i < jobsPerThread; i++) {
                scheduler.pushJob(jobWith(std::to_string(t * jobsPerThread + i)));
            }
        });
    }

    std::multiset<std::string> ids;
    while (ids.size() < threadCount * jobsPerThread) {
        for (const auto& job : scheduler.takeWaitingJobs()) ids.insert(job.getJobId());
    }
    for (auto& thread : threads) thread.join();

    ASSERT_EQ(ids.size(), threadCount * jobsPerThread);
    ASSERT_EQ(std::set<std::string>(ids.begin(), ids.end()).size(), ids.size());
}

TEST(JobSchedulerTest, HighestPriorityComesFirst) {
    JobScheduler scheduler(nullptr, nullptr);
    scheduler.pushJob(jobWith("low", 1));
    scheduler.pushJob(jobWith("high", 5));
    scheduler.pushJob(jobWith("middle", 3));

    std::vector<std::string> ids;
    for (const auto& job : scheduler.takeWaitingJobs()) ids.push_back(job.getJobId());
    ASSERT_EQ(ids, (std::vector<std::string>{"high", "middle", "low"}));
}

TEST(JobSchedulerTest, NewJobIsTakenWithoutDelay) {
    JobScheduler scheduler(nullptr, nullptr);
    auto jobs = std::async(std::launch::async, [&scheduler] { return scheduler.takeWaitingJobs(); });
    ASSERT_EQ(jobs.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);

    auto start = std::chrono::steady_clock::now();
    scheduler.pushJob(jobWith("1"));
    ASSERT_EQ(jobs.get().size(), 1);
    ASSERT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(500));
}

TEST(JobSchedulerTest, IdleSchedulerCanBeStopped) {
    auto stopped = std::async(std::launch::async, [] {
        JobScheduler scheduler(nullptr, nullptr);
        scheduler.init();
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    });
    ASSERT_EQ(stopped.wait_for(std::chrono::seconds(20)), std::future_status::ready);
}
