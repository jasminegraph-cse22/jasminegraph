/**
Copyright 2018 JasmineGraph Team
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

#include "SQLiteDBInterface.h"

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../util/Utils.h"
#include "../util/logger/Logger.h"

using namespace std;
Logger db_logger;

SQLiteDBInterface::SQLiteDBInterface() {
    this->databaseLocation = Utils::getJasmineGraphProperty("org.jasminegraph.db.location");
}

SQLiteDBInterface::SQLiteDBInterface(string databaseLocation) {
    this->databaseLocation = databaseLocation;
}

int SQLiteDBInterface::init() {
    if (!Utils::fileExists(this->databaseLocation.c_str())) {
        if (Utils::createDatabaseFromDDL(this->databaseLocation.c_str(), ROOT_DIR "ddl/metadb.sql") != 0) {
            return -1;
        }
    }

    if (sqlite3_open(this->databaseLocation.c_str(), &database)) {
        db_logger.error("Cannot open database: " + string(sqlite3_errmsg(database)));
        return -1;
    }
    db_logger.info("Database opened successfully :" + this->databaseLocation);
    addMissingGraphColumns();
    return 0;
}

void SQLiteDBInterface::addMissingGraphColumns() {
    // The knowledge-graph columns of ddl/metadb.sql. A metadb created before they were added lacks them, and the
    // KG commands' INSERT then fails. ADD COLUMN keeps every existing row (the new column is NULL or its default).
    static const std::vector<std::pair<std::string, std::string>> LATER_COLUMNS = {
        {"llm_runner_string", "VARCHAR(1000)"},  {"inference_engine", "VARCHAR(50)"},
        {"model", "VARCHAR(100)"},                {"chunk_size_bytes", "BIGINT DEFAULT 0"},
        {"kg_construction_status", "VARCHAR(20)"}, {"hdfs_port", "INTEGER"},
        {"hdfs_host", "VARCHAR(200)"},            {"uploaded_bytes", "BIGINT DEFAULT 0"},
        {"file_size_bytes", "BIGINT DEFAULT 0"}};
    std::set<std::string> present;
    for (const auto& row : runSelect("PRAGMA table_info(graph);")) {
        for (const auto& [column, value] : row) {
            if (column == "name") present.insert(value);
        }
    }
    if (present.empty()) return;  // not a metadb (no graph table)
    for (const auto& [name, type] : LATER_COLUMNS) {
        if (present.count(name)) continue;
        runUpdate("ALTER TABLE graph ADD COLUMN " + name + " " + type + ";");
        db_logger.info("Added the missing column graph." + name + " to the metadb");
    }
}
