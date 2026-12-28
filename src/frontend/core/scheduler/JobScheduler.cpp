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

#include "JobScheduler.h"
#include <memory>

#include "../../../util/Conts.h"
#include "../../../util/logger/Logger.h"
#include "../executor/AbstractExecutor.h"
#include "../factory/ExecutorFactory.h"

Logger jobScheduler_Logger;
std::vector<JobResponse> responseVector;
std::map<std::string, JobResponse> responseMap;
std::vector<std::future<void>> JobScheduler::intermRes;
bool workerResponded;
std::vector<std::string> highPriorityGraphList;

JobScheduler::JobScheduler(SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB) {
    this->sqlite = sqlite;
    this->perfSqlite = perfDB;
}

JobScheduler::JobScheduler() {}

JobScheduler::~JobScheduler() {
    {
        std::lock_guard<std::mutex> lock(jobQueueMutex);
        stopping = true;
    }
    jobQueueChanged.notify_all();
    if (schedulerThread.joinable()) {
        schedulerThread.join();
    }
}

void *startScheduler(void *dummyPt) {
    JobScheduler *refToScheduler = (JobScheduler *)dummyPt;
    PerformanceUtil::init();
    while (true) {
        std::vector<JobRequest> waitingJobs = refToScheduler->takeWaitingJobs();
        if (waitingJobs.empty()) {
            return NULL;
        }

        jobScheduler_Logger.info("##JOB SCHEDULER## Jobs Available for Scheduling");

        std::vector<JobRequest> pendingHPJobList;
        std::vector<std::string> highPriorityGraphList;

        for (const JobRequest &request : waitingJobs) {
            if (request.getPriority() == Conts::HIGH_PRIORITY_DEFAULT_VALUE &&
                (request.getJobType() == TRIANGLES || request.getJobType() == SHEEP_TRIANGLES)) {
                pendingHPJobList.push_back(request);
                highPriorityGraphList.push_back(request.getParameter(Conts::PARAM_KEYS::GRAPH_ID));
            } else if (request.getPriority() == Conts::HIGH_PRIORITY_DEFAULT_VALUE
                && request.getJobType() == CYPHER) {
                pendingHPJobList.push_back(request);
                highPriorityGraphList.push_back(request.getParameter(Conts::PARAM_KEYS::GRAPH_ID));
            } else if (request.getPriority() == Conts::HIGH_PRIORITY_DEFAULT_VALUE
                && request.getJobType() == SEMANTIC_BEAM_SEARCH) {
                pendingHPJobList.push_back(request);
                highPriorityGraphList.push_back(request.getParameter(Conts::PARAM_KEYS::GRAPH_ID));
            } else {
                JobScheduler::processJob(request, refToScheduler->sqlite, refToScheduler->perfSqlite);
            }
        }

        if (pendingHPJobList.empty()) {
            continue;
        }

        jobScheduler_Logger.info("##JOB SCHEDULER## High Priority Jobs in Queue: " +
                                 std::to_string(pendingHPJobList.size()));
        std::string masterIP = pendingHPJobList[0].getMasterIP();
        std::string jobType = pendingHPJobList[0].getJobType();
        std::string category = pendingHPJobList[0].getParameter(Conts::PARAM_KEYS::CATEGORY);

        std::vector<long> scheduleTimeVector = PerformanceUtil::getResourceAvailableTime(
            highPriorityGraphList, jobType, category, masterIP, pendingHPJobList);

        for (int index = 0; index != pendingHPJobList.size(); ++index) {
            JobRequest hpRequest = pendingHPJobList[index];
            long queueTime = scheduleTimeVector[index];

            if (queueTime < 0) {
                JobResponse failedJobResponse;
                failedJobResponse.setJobId(hpRequest.getJobId());
                failedJobResponse.addParameter(Conts::PARAM_KEYS::ERROR_MESSAGE,
                                               "Rejecting the job request because "
                                               "SLA cannot be maintained");
                responseVectorMutex.lock();
                responseMap[hpRequest.getJobId()] = failedJobResponse;
                responseVectorMutex.unlock();
                continue;
            }

            hpRequest.addParameter(Conts::PARAM_KEYS::QUEUE_TIME, std::to_string(queueTime));
            JobScheduler::processJob(hpRequest, refToScheduler->sqlite, refToScheduler->perfSqlite);
        }
    }
}

void JobScheduler::init() {
    schedulerThread = std::thread(startScheduler, this);
}

void JobScheduler::processJob(JobRequest request, SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB) {
    intermRes.push_back(std::async(std::launch::async, JobScheduler::executeJob, request, sqlite, perfDB));
}

void JobScheduler::executeJob(JobRequest request, SQLiteDBInterface *sqlite, PerformanceSQLiteDBInterface *perfDB) {
    ExecutorFactory executorFactory(sqlite, perfDB);
    std::unique_ptr<AbstractExecutor> abstractExecutor = executorFactory.getExecutor(request);
    if (abstractExecutor == nullptr) {
        jobScheduler_Logger.error("abstractExecutor is null");
        return;
    }
    abstractExecutor->execute();
}

void JobScheduler::pushJob(JobRequest jobDetails) {
    {
        std::lock_guard<std::mutex> lock(jobQueueMutex);
        jobQueue.push(jobDetails);
    }
    jobQueueChanged.notify_one();
}

std::vector<JobRequest> JobScheduler::takeWaitingJobs() {
    std::unique_lock<std::mutex> lock(jobQueueMutex);
    jobQueueChanged.wait(lock, [this] { return stopping || !jobQueue.empty(); });
    std::vector<JobRequest> jobs;
    while (!stopping && !jobQueue.empty()) {
        jobs.push_back(jobQueue.top());
        jobQueue.pop();
    }
    return jobs;
}

JobResponse JobScheduler::getResult(JobRequest jobRequest) {
    JobResponse jobResponse;
    bool responseFound = false;

    while (!responseFound) {
        responseVectorMutex.lock();
        if (responseMap.find(jobRequest.getJobId()) != responseMap.end()) {
            jobResponse = responseMap[jobRequest.getJobId()];
            responseFound = true;
        }
        responseVectorMutex.unlock();
        if (!responseFound) {
            usleep(50000);
        }
    }

    return jobResponse;
}
