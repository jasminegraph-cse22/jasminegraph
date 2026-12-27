# Bugs Found

Bugs found while working on the temporal GraphRAG storage, kept here to fix later.
Each entry says what happens, how to reproduce it, where the cause is in the code, and a suggested fix.

| # | Bug | Area | Severity | Status |
|---|---|---|---|---|
| B1 | [Graph cleanup leaves native-store and FAISS files behind](#b1-graph-cleanup-leaves-native-store-and-faiss-files-behind) | Worker storage cleanup | High: a new graph can mix in old data | Open |
| B2 | [`vcnt` on a graph that is still being built crashes the master](#b2-vcnt-on-a-graph-that-is-still-being-built-crashes-the-master) | Frontend | High: the whole master process dies | Open |
| B3 | [Triples with `null` in `when` / `where` are thrown away](#b3-triples-with-null-in-when--where-are-thrown-away) | KG construction (tuple streamer) | High: loses the dated facts temporal GraphRAG needs | Open |
| B4 | [Text chunker drops text and splits at the wrong place](#b4-text-chunker-drops-text-and-splits-at-the-wrong-place) | KG construction (pipeline) | High: sentences never reach the LLM | Open |
| B5 | [LLM runner address needs `:N` for `constructkgl` but breaks `graphrag`](#b5-llm-runner-address-needs-n-for-constructkgl-but-breaks-graphrag) | Frontend / RAG agent | Medium: every answer fails with a generic message | Open |

---

## B1. Graph cleanup leaves native-store and FAISS files behind

**Found:** 26 Dec 2026, branch `graph_storage` (commit `2025c0b1`), running image `jasminegraph:latest`
(18 Nov 2026) with Docker Compose.

### What happens

When a graph's fragments are deleted, only the files named `{graphId}_*` are removed. The native
store and vector store use a different name, `g{graphId}_p{partition}_*`, so those files stay in
the worker data folder (`/var/tmp/jasminegraph-localstore`).

If the meta database is later reset, graph IDs start again at 1. The next graph that gets ID 1 then:

- appends to the old `g1_p*` native-store files instead of starting empty;
- loads the old `g1_p*_faiss.index` and `g1_p*_faiss_edge.index` FAISS indexes;
- gets node-ID collisions with the old nodes, which produce wrong cross-links between the two
  graphs.

This is the same "stale worker stores" problem seen earlier in the Kubernetes integration tests,
where old worker stores corrupted the native-store index and caused false test failures.

### How it was seen

1. The meta database had no graphs (`lst` returned `empty`), but the data folder still had 26
   `g{id}_p*` files each for graphs 1, 2 and 3, dated 11 Dec and 23 Dec.
2. At start-up the master logged `/var/tmp/jasminegraph-localstore/7_* deleted successfully` and
   `Deleted graph fragments of graph ID 7`. Only the `7_*` files were removed.
3. `constructkgl` on `tests/integration/graphRAG/KG/gold/radio_city/text.txt` (713 bytes) created
   **graph 1**. The LLM extracted **26** triples.
4. `cypher` on graph 1 with `MATCH (n)-[r]-(m) RETURN n,r,m` returned **117** distinct facts:
   - the 26 Radio City facts;
   - about 90 facts from an older Messi graph (`Messi debutDate 16 November 2003`,
     `Messi joined Abanderado Grandoli 1995`, …);
   - wrong mixed facts such as `Major League Soccer plays Hindi`.
5. While loading the local store, worker 1 logged errors such as
   `Error while reading node property name from block = 4294967295` and
   `Error while reading nodeId data from block 13160`.

### How to reproduce

1. Build a knowledge graph (`constructkgl`) so that it gets graph ID *N*.
2. Reset the meta database (or remove the graph in a way that only runs `removeGraphFragments`),
   so that ID *N* can be given out again.
3. Check `/var/tmp/jasminegraph-localstore`: the `g{N}_p*` files are still there.
4. Build a different knowledge graph that gets the same ID *N*.
5. Query it with Cypher: the old graph's facts are mixed in.

### Cause in the code

There are three delete functions in
[JasmineGraphInstanceService.cpp](../src/server/JasmineGraphInstanceService.cpp). Only one of them
knows the `g{id}_p{p}` naming:

| Function | Deletes | Used by |
|---|---|---|
| `deleteGraphPartition` (line ~647) | `{id}_{p}`, `{id}_centralstore_{p}`, `{id}_centralstore_dp_{p}`, `{id}_attributes_{p}`, `{id}_centralstore_attributes_{p}` | per-partition delete (line ~2583) |
| `deleteStreamingGraphPartition` (line ~674) | `g{id}_p{p}*` | per-partition delete (line ~2584) |
| `removeGraphFragments` (line ~748) | **only** `{id}_*` | `DELETE_GRAPH_FRAGMENT` (line ~2609), sent by `JasmineGraphServer::deleteNON_OPERATIONALGraphFragment` ([JasmineGraphServer.cpp:~780-809](../src/server/JasmineGraphServer.cpp)) during start-up fragment resolution |

```cpp
void removeGraphFragments(std::string graphID) {
    // Delete all files in the datafolder starting with the graphID
    string partitionFilePath =
        Utils::getJasmineGraphProperty("org.jasminegraph.server.instance.datafolder") + "/" + graphID + "_*";
    Utils::deleteDirectory(partitionFilePath);
}
```

The files `removeGraphFragments` misses are created with the `g` prefix in:

- [NodeManager.cpp:43](../src/nativestore/NodeManager.cpp#L43): native store (`g{id}_p{p}_nodes.db`, `_relations.db`,
  `_properties.db`, `_edge_properties.db`, `_central_relations.db`, `_nodes.index.db`, …);
- [JasmineGraphInstanceService.cpp:~6076, ~6237, ~6763](../src/server/JasmineGraphInstanceService.cpp):
  `graphIdentifier = "g" + graphId + "_p" + partition`, used for the FAISS files
  (`g{id}_p{p}_faiss.index`, `_faiss.index.map`, `_faiss_edge.index`, `_faiss_edge.index.map`).

To check: the worker probably finds its graphs from `{id}_*` file names during fragment
resolution. If so, a graph that has only `g{id}_p*` files (a knowledge graph or a streamed
graph) is never even reported for cleanup.

To check: whether `rmgr` on a knowledge graph reaches the per-partition delete, which includes
`deleteStreamingGraphPartition`. That depends on the graph having partition rows in the meta
database.

### Suggested fix

1. In `removeGraphFragments`, also delete `g{id}_p*` files. `deleteStreamingGraphPartition` already
   does this for one partition; reuse it with a pattern that matches every partition, for example
   `g{id}_p*` via `Utils::deleteAllMatchingFiles`. Make sure the pattern for graph 1 does not also
   match graph 10 (`g1_p…` vs `g10_p…`: keep the `_p` in the pattern).
2. Call `deleteTemporalSnapshotFilesForGraph(graphID)` there as well, so the temporal files
   (`graph{id}_part*`) are removed on the same path.
3. During fragment resolution, also report graph IDs found from `g{id}_p*` file names.
4. Optional safety net: when a new graph is created, warn (or refuse) if `g{id}_p*` files for that
   ID already exist in the data folder.
5. Add an integration test: build a graph, reset the meta database, build another graph with the
   same ID, and check that the edge count matches the second graph only.

### Workaround until it is fixed

Before rebuilding after a meta-database reset, move the old graph files out of the data folder.
The files are owned by root, so use a throwaway container:

```bash
docker compose stop jasminegraph          # and remove the worker containers it started
docker run --rm -v /var/tmp/jasminegraph-localstore:/d alpine sh -c \
  'mkdir -p /d/stale-backup && mv /d/g[0-9]*_p* /d/[0-9]*_localstore_* /d/stale-backup/ 2>/dev/null'
docker compose up -d jasminegraph
```

---

## B2. `vcnt` on a graph that is still being built crashes the master

**Found:** 26 Dec 2026, branch `graph_storage` (commit `2025c0b1`), running image `jasminegraph:latest`
(18 Nov 2026) with Docker Compose.

### What happens

Running `vcnt` (vertex count) on a knowledge graph that is still being constructed kills the whole
master process. The telnet session ends with `Connection closed by foreign host`, the master
container exits with code 134, and the knowledge-graph construction that was running is lost.

Master log:

```
[MASTER] Command received: vcnt
terminate called after throwing an instance of 'std::invalid_argument'
  what():  stoi
run-docker.sh: line 92:     7 Aborted   (core dumped) ./JasmineGraph ...
```

### How to reproduce

1. `constructkgl` with any text file. It replies `Graph Id: 1`.
2. Before construction finishes, run `vcnt`, then enter `1`.
3. The master aborts.

### Cause in the code

- While a knowledge graph is being built, its row in the meta database has an empty `vertexcount`
  (the text `''`, not a number) and status `5`. `lst` shows the status as `nop`.
- The KG pipeline fills `vertexcount`, `edgecount` and the final status only when construction ends
  ([Pipeline.cpp:~1611](../src/knowledgegraph/construction/Pipeline.cpp)).
- `vertex_count_command`
  ([JasmineGraphFrontEnd.cpp:~6087-6090](../src/frontend/JasmineGraphFrontEnd.cpp)) checks only
  that the graph exists, then does:

  ```cpp
  std::vector<vector<pair<string, string>>> output = sqlite->runSelect(sqlStatement);
  int vertexCount = std::stoi(output[0][0].second);   // "" → std::invalid_argument
  ```

- Nothing catches the exception, so `std::terminate` aborts the entire server, not just this
  client session.
- `edge_count_command` (`ecnt`) very likely has the same pattern (not yet checked).

### Suggested fix

1. Check the graph status before reading the counts. If the graph is not operational, reply
   "Graph is still being constructed" (or similar) instead of reading the count.
2. Parse with a safe helper: treat an empty or non-numeric value as "unknown" instead of calling
   `std::stoi` directly.
3. Wrap each frontend command handler in a `try`/`catch` so one bad command closes only that
   client connection, never the whole master.
4. Apply the same fix to `ecnt` and any other command that runs `std::stoi` on meta-database
   values.

### Workaround until it is fixed

Don't run `vcnt` / `ecnt` on a knowledge graph until construction has finished (the master log shows
the worker's `Finished processing file` and `lst` no longer shows `nop`). To count while it is
being built, use Cypher instead:

```
cypher → <graph id> → MATCH (n)-[r]-(m) RETURN n,r,m
```

---

## B3. Triples with `null` in `when` / `where` are thrown away

**Found:** 26 Dec 2026, building graph 2 from `tests/integration/graphRAG/KG/gold/radio_city/text.txt`
with `gemma3:4b` on Ollama.

### What happens

When the LLM has no value for `when` or `where`, it often writes JSON `null` instead of leaving the
field out. The tuple streamer reads these fields as strings, so the `null` throws and the **whole
triple is dropped**, including its valid `when`.

In the test run, the first attempt on the second chunk returned 19 triples. **18 were rejected**,
each with:

```
JSON array parse failed: [json.exception.type_error.302] type must be string, but is null
```

Rejected triples included exactly the dated facts temporal GraphRAG needs:

```
["Radio City", "launchedIn", "Chennai",       "Organization", "Place", "7 July 2006",  null]
["Radio City", "launchedIn", "Visakhapatnam", "Organization", "Place", "October 2007", null]
["Radio City", "forayedInto", "New Media",    "Organization", "Concept", "May 2008",   null]
```

The retry produced worse versions: the dates became nodes
(`Radio City -[launchedOn]-> "7 July 2006" -[date]-> Chennai`) instead of a `when` on the edge.
Only 6 of the 40 stored edges have a `when`.

### Cause in the code

[OllamaTupleStreamer.cpp:143-149](../src/knowledgegraph/construction/OllamaTupleStreamer.cpp#L143-L149):

```cpp
if (tuple.size() == Conts::TUPLE_SIZE_WITH_ONLY_WHEN_FIELD) {
    formattedTriple["properties"]["when"] = tuple[5].get<std::string>();   // throws on null
}
if (tuple.size() == Conts::TUPLE_SIZE_WITH_WHEN_AND_WHERE_FIELD) {
    formattedTriple["properties"]["when"] = tuple[5].get<std::string>();   // throws on null
    formattedTriple["properties"]["where"] = tuple[6].get<std::string>();  // throws on null
}
```

The exception is caught at line ~156 for the whole triple. The same pattern applies to fields 0–4
(lines 111-115). Check whether `VLLMTupleStreamer.cpp` has the same code.

### Suggested fix

1. Read `when` / `where` only if they are strings; treat `null` or an empty string as "not given"
   and keep the rest of the triple.
2. Optionally log a warning per dropped *field*, not per dropped triple.
3. Tighten the prompt in [Prompt.h](../src/knowledgegraph/construction/Prompt.h): "omit `when` and
   `where` when unknown; never output null", and "put dates in `when`, never as the object".
4. Add a unit test with tuples containing `null` in positions 5 and 6.

---

## B4. Text chunker drops text and splits at the wrong place

**Found:** 26 Dec 2026, same run as B3.

### What happens

1. **The last line of the Radio City file never reached the LLM.** The file's last line is
   `Abraham Thomas is the CEO of the company.` (no newline after it). No triple was extracted from
   it, so the test's own gold question "Who is the CEO of Radio City?" is answered "The provided data
   does not contain the CEO".
2. **The first chunk was only the first line (85 bytes)** although the chunk size was 2048 and the
   whole file is 713 bytes. The remaining lines became a second 587-byte chunk.

Log (worker 1): `Sending QUERY_DATA_START for chunk of size: 85`, then `… size: 587`, then
`Received END_OF_STREAM_MARKER`. No third chunk with the last line.

### Cause in the code

`Pipeline::streamFromLocalFileIntoBuffer`
([Pipeline.cpp:~296-345](../src/knowledgegraph/construction/Pipeline.cpp)), for each block read
from the file:

```cpp
std::string chunk_text = leftover + std::string(buffer.data(), read_bytes);
size_t last_newline = chunk_text.find_last_of(Conts::LOW_LEVEL_CHUNK_SEPERATOR);
std::string full_lines_chunk = chunk_text.substr(0, last_newline + 1);
//   ^ the text after last_newline (a partial line) should become the next leftover ...

size_t overlap_start = (full_lines_chunk.size() > OVERLAP_BYTES) ? full_lines_chunk.size() - OVERLAP_BYTES : 0;
size_t newline_pos = full_lines_chunk.find(Conts::LOW_LEVEL_CHUNK_SEPERATOR, overlap_start);
if (newline_pos != std::string::npos && newline_pos + 1 < full_lines_chunk.size()) {
    leftover = full_lines_chunk.substr(newline_pos + 1);   // ... but it is overwritten here
    full_lines_chunk = full_lines_chunk.substr(0, newline_pos + 1);
}
```

- The partial line after `last_newline` is never kept, so it is **lost** whenever the "overlap"
  branch runs. In a large file this loses part of a line at every chunk boundary. In a small file
  with no final newline, it loses the whole last line.
- `OVERLAP_BYTES` is 1024. When the text is shorter than that, `overlap_start` is 0, so the split
  happens at the **first** newline. That gives an 85-byte first chunk.
- It is not really an overlap: the "overlap" region is moved to the next chunk, not repeated in
  both.
- The HDFS reader (`streamFromHDFSIntoBuffer`) has a similar "overlap like HDFS version" comment;
  check it too.

### Suggested fix

1. Keep `chunk_text.substr(last_newline + 1)` as the leftover in every case.
2. If an overlap is wanted, copy the last *k* lines into the next chunk *as well as* sending them in
   this one, instead of moving them.
3. At end of file, send the leftover even if it has no trailing newline (the code does this only when
   the overlap branch did not overwrite it).
4. Add a unit test: a file whose last line has no newline, and a file larger than the chunk size;
   check that the concatenation of all chunks (minus overlaps) equals the file.

---

## B5. LLM runner address needs `:N` for `constructkgl` but breaks `graphrag`

**Found:** 26 Dec 2026, asking `graphrag` questions on graph 2.

### What happens

| Command | Address that works | Address that fails |
|---|---|---|
| `constructkgl` / `constructkg` | `http://ollama:11434:1` (`:N` = parallel extraction streams) | `http://ollama:11434` (the port `11434` is read as N) |
| `graphrag` | `http://ollama:11434` | `http://ollama:11434:1` |

With `:1`, `graphrag` takes about 26 s and always answers
`I'm sorry, I couldn't generate a response at this time.` The worker log shows:

```
Initializing Agent for response | model=gemma3:4b | runner=http://ollama:11434:1 | engine=ollama
CURL error: URL using bad/illegal format or missing URL
LLM failed to generate a response after 3 attempts
```

The master accepts `:1` without complaint, because its model check strips the suffix
(`Utils::getUniqueLLMRunners`). It then sends the **raw** string to the worker.

### Cause in the code

- `agent_plan_command` in [JasmineGraphFrontEnd.cpp](../src/frontend/JasmineGraphFrontEnd.cpp) checks
  the model with the stripped address but forwards the original `llmRunner` string.
- [AgentProtocol.cpp](../src/rag/agent/AgentProtocol.cpp) passes `ctx.llmRunner` unchanged to the
  planner and responder, and `LLMUtils::callLLM` builds `host + "/api/generate"` from it.

### Suggested fix

1. Parse the address once (strip an optional `:N`) and pass the clean URL to the RAG agent, the same
   way the KG pipeline does.
2. Make `:N` optional for `constructkgl` (default 1), so the same address works for every command.
3. If the model check fails or the URL is invalid, tell the user immediately instead of retrying three
   times and returning a generic message.
