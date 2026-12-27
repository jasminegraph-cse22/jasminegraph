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

#include "TemporalGraphRagExecutor.h"

#include <chrono>
#include <string>

#include "../../frontend/JasmineGraphFrontEndProtocol.h"
#include "../../frontend/core/CoreConstants.h"
#include "../../util/Conts.h"
#include "../../util/Utils.h"
#include "../../util/logger/Logger.h"
#include "TemporalRagCoordinator.h"

Logger temporal_executor_logger;

TemporalGraphRagExecutor::TemporalGraphRagExecutor(SQLiteDBInterface* db, PerformanceSQLiteDBInterface* perfDb,
                                                   JobRequest jobRequest)
    : sqlite(db), perfDB(perfDb) {
    this->request = jobRequest;
}

void TemporalGraphRagExecutor::execute() {
    const auto begin = std::chrono::steady_clock::now();
    const std::string graphId = request.getParameter(Conts::PARAM_KEYS::GRAPH_ID);
    std::string error;
    int numberOfPartitions = 0;
    try {
        numberOfPartitions = std::stoi(request.getParameter(Conts::PARAM_KEYS::NO_OF_PARTITIONS));
        const int connFd = std::stoi(request.getParameter(Conts::PARAM_KEYS::CONN_FILE_DESCRIPTOR));
        error = TemporalRagCoordinator::answer(connFd, sqlite, std::stoi(graphId), numberOfPartitions,
                                               request.getParameter("query"), request.getParameter("llm_runner"),
                                               request.getParameter("llm_engine"),
                                               request.getParameter("llm_model"));
    } catch (const std::exception& e) {
        error = std::string("temporal graphrag failed: ") + e.what();
    }
    const long ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
    temporal_executor_logger.info("###TEMPORAL-GRAPHRAG-EXECUTOR### job " + request.getJobId() + " on graph " +
                                  graphId + " took " + std::to_string(ms) + " ms");

    const bool calibrate = Utils::parseBoolean(request.getParameter(Conts::PARAM_KEYS::CAN_CALIBRATE)) ||
                           Utils::parseBoolean(request.getParameter(Conts::PARAM_KEYS::AUTO_CALIBRATION));
    if (error.empty() && calibrate && perfDB) {
        Utils::updateSLAInformation(perfDB, graphId, numberOfPartitions, ms, TEMPORAL_GRAPHRAG,
                                    Conts::SLA_CATEGORY::LATENCY);
    }

    JobResponse response;
    response.setJobId(request.getJobId());
    if (!error.empty()) response.addParameter(Conts::PARAM_KEYS::ERROR_MESSAGE, error);
    responseVectorMutex.lock();
    responseMap[request.getJobId()] = response;
    responseVectorMutex.unlock();
}
