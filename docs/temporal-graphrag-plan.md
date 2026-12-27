# Temporal GraphRAG on the Native Store: Implementation Plan

**Status:** plan, not yet implemented (step M0 is done)
**Branch:** `Temporal-graphRAG`
**Code folder:** `src/temporalrag/`
**Date:** 2026-12-26

---

## Summary

We will add a temporal GraphRAG that runs **next to** the existing GraphRAG, not inside it.

- **Two new commands:**
  - `tconstructkgl` builds a temporal knowledge graph from a text file.
  - `tgraphrag` answers questions on it.
  - A third command, `tfacts`, shows the retrieved facts without calling the LLM. It is used for testing.
- **Storage:** only the native store, plus the two FAISS indexes it already keeps per partition. The node index picks the starting entities, and the edge index scores how well each relation type fits the question.
  - Every dated fact is one edge with these properties: `valid_from`, `valid_to`, `time_type`, precision, and the original time text.
  - The temporal bitmap store is not used.
- **No dependency on the current RAG:** nothing in `src/rag/`, `Prompt.h`, `OllamaTupleStreamer` or `SemanticBeamSearch` is used. All prompts, parsing, retrieval, ranking and the LLM client are new code in `src/temporalrag/`.
- **What is reused:** only infrastructure that is not RAG:
  - the file chunker and chunk distribution;
  - Fennel partitioning;
  - the native-store writer;
  - node embeddings in FAISS;
  - the worker list.
- **Changes to existing files are small hooks:** 1 branch in the extraction worker, 1 new worker command, and 3 new master commands. The rest is new files.
- **Size:** the work is split into milestones M0–M7. Each is under 200 lines and has its own tests.

---

## 1. Goals and non-goals

**Goals**

1. Answer time questions correctly:
   - "When was X launched in Chennai?"
   - "Where was X launched in 2006?"
   - "Which city came first?"
   - "Who was CEO in 2010?"
   - "What happened before 2004?"
2. Store time as structured, queryable values, not free text.
3. Run separately from `constructkgl` and `graphrag`. The old commands keep working, unchanged.
4. Never crash the master or a worker on bad LLM output, bad input or missing data. Every error has a defined behaviour (§9).

**Non-goals for this version**

- Graph algorithms on a date, such as PageRank or triangles. These need the bitmap store (Phase B in [temporal-store-design.md](temporal-store-design.md)).
- HDFS input. Only local files and URLs are supported, as with `constructkgl`. HDFS can be added later in the same way.
- Paths that cross partitions over several hops (§6.3).
- Calendar systems other than Gregorian, dates before 1900, and time of day.

---

## 2. What we reuse and what we build

| Part | Reuse or new | Where |
|---|---|---|
| Reading the file, chunking, sending chunks to extraction workers | **Reuse** `Pipeline` unchanged | `src/knowledgegraph/construction/Pipeline.cpp` |
| Extraction prompt | **New** | `src/temporalrag/TemporalPrompts.h` |
| Calling the LLM and parsing its stream into facts | **New** `TemporalTupleStreamer` | `src/temporalrag/TemporalTupleStreamer.*` |
| Turning time text into dates | **New** `TemporalDate` (done, M0) | `src/temporalrag/TemporalDate.*` |
| Turning a fact into the edge JSON the store accepts | **New** `TemporalFact` | `src/temporalrag/TemporalFact.*` |
| Entity resolution and Fennel partitioning | **Reuse** unchanged | `Pipeline::processTupleAndSaveInPartition` |
| Writing nodes, edges and properties | **Reuse** unchanged | `JasmineGraphIncrementalLocalStore::addEdgeFromJson` |
| Node and relation-type embeddings in FAISS (`_faiss.index`, `_faiss_edge.index`) | **Reuse** unchanged | `getAndStoreEmbeddings`, `FaissIndex`, `TextEmbedder` |
| Reading the question's time constraint | **New** `TemporalQuestion` | `src/temporalrag/TemporalQuestion.*` |
| Retrieving facts on each worker | **New** `TemporalRetriever` | `src/temporalrag/TemporalRetriever.*` |
| Filtering and ranking facts by time | **New** `TemporalRanker` | `src/temporalrag/TemporalRanker.*` |
| Answer prompt and LLM client | **New** | `src/temporalrag/TemporalAnswerer.*`, `TemporalLLMClient.*` |
| Master commands and the coordinator | **New** | `src/temporalrag/TemporalRagCoordinator.*` + hooks |

**Not used at all:** everything in `src/rag/`, `Prompt.h`, `OllamaTupleStreamer`, `VLLMTupleStreamer`, `SemanticBeamSearch`, `AgentPlanExecutor`.

---

## 3. Commands

### 3.1 `tconstructkgl`: build a temporal KG

The telnet dialogue matches `constructkgl` so that existing scripts can be reused:

```
tconstructkgl
Local TXT file absolute path/downloadable URI:   /tmp/radio_city.txt
LLM runner hostname:port:                        http://ollama:11434:1
LLM inference engine? ollama/vllm?               ollama
LLM model name:                                  gemma3:4b
Chunk size (Bytes):                              2048
Graph Id: 3
```

The graph is then built in the background. `lst` shows it as `nop` while it runs and as `op` when it is done, the same as for KG graphs today.

### 3.2 `tgraphrag`: ask a question

```
tgraphrag
Graph ID:                       3
Input natural language query:   Where was Radio City launched in 2006?
LLM runner hostname:port:       http://ollama:11434
LLM inference engine? ollama/vllm?   ollama
What is the LLM you want to use?:    gemma3:4b
Answer: Radio City was launched in Hyderabad (2006) and in Chennai on 7 July 2006. [1][2]
Facts used:
[1] 2006           Radio City —launchedIn→ Hyderabad      (time: "2006")
[2] 2006-07-07     Radio City —launchedIn→ Chennai        (time: "7 July 2006")
done
```

### 3.3 `tfacts`: retrieval only, no LLM

The same as `tgraphrag`, but it only asks for the graph ID and the question, and prints the ranked facts with their `node_sim`, `rel_sim` and final score. It is used to test retrieval and ranking without LLM noise, and is fast.

### 3.4 `tupdatekgl`: add a document to an existing temporal graph

```
tupdatekgl
Graph ID to update:             8
Local TXT file absolute path/downloadable URI:   /tmp/radio_city_update.txt
LLM runner hostname:port:       http://ollama:11434:1
LLM inference engine? ollama/vllm?   ollama
LLM model name:                 gemma3:4b
Chunk size (Bytes):             2048
Graph Id: 8
```

The new facts are appended to the graph's partitions in the incremental store. Entities that are already in the graph keep their node IDs, so a new fact about "Radio City" attaches to the existing Radio City node. See §5.6.

---

## 4. How time is stored in the native store

### 4.1 One fact = one edge

A fact is "subject, predicate, object, plus when it holds". It is stored as one edge. The native store already allows many edges between the same two nodes: `NodeManager::addLocalEdge` always appends a new relation and never looks for an existing one. So the same fact with two different periods becomes two edges, for example "Alice worksFor Acme 2010–2015" and "… 2018–2020".

### 4.2 Edge properties

| Property | Value | Example | Notes |
|---|---|---|---|
| `id` | edge ID (set by `Pipeline`) | `17` | Existing behaviour |
| `type` | predicate | `launchedIn` | Existing key. FAISS embeds it. At most 99 bytes. |
| `valid_from` | first valid day, ISO `YYYY-MM-DD`, or empty | `2006-07-07` | Empty means the start is unknown |
| `valid_to` | last valid day, ISO `YYYY-MM-DD`, or empty | `2006-07-07` | Empty means open or unknown |
| `valid_from_prec` | `day`, `month` or `year` | `day` | How exact the source text was |
| `valid_to_prec` | `day`, `month` or `year` | `day` | |
| `time_type` | `point`, `interval`, `start` or `end` | `point` | See §4.3 |
| `time_text` | time words from the source | `7 July 2006` | At most 120 bytes. Shown to the user. |

Facts with no time get only `id` and `type`, the same as today. No empty time properties are written, because each property costs one 434-byte block (§4.5).

**Why ISO text and not day numbers**

- ISO dates sort correctly as plain text.
- They read correctly in `cypher` output.
- They turn back into day numbers with one `TemporalDate::parse` call.
- The native store only holds string values anyway.

### 4.3 The four time types

| `time_type` | Meaning | Source sentence | `valid_from` | `valid_to` |
|---|---|---|---|---|
| `point` | Happened once, within this range | "launched in Chennai on 7 July 2006" | 2006-07-07 | 2006-07-07 |
| `point` | Same, with year precision | "launched in Hyderabad in 2006" | 2006-01-01 | 2006-12-31 |
| `interval` | True for the whole period | "worked at Acme from 2010 to 2015" | 2010-01-01 | 2015-12-31 |
| `start` | Became true then; end unknown | "has broadcast in Bengaluru since 2001", "became CEO in 2008" | 2001-01-01 | *(empty)* |
| `end` | Stopped being true then; start unknown | "left Acme in July 2015" | *(empty)* | 2015-07-31 |

A year or month in the text becomes the whole range it covers, using `TemporalDate::firstDay` and `lastDay`. Precision is kept so the answer can say "in 2006" and not a false "on 1 January 2006".

### 4.4 Nodes

Node properties are unchanged: `id`, `name` and `label` (the entity type). FAISS embeds the name and label of each node, as today. Dates are **never** stored as nodes. The new prompt forbids it, and `TemporalFact` drops any fact whose object is a date (§5.4). This fixes the "`2006` node" problem seen in graph 2.

### 4.5 Limits that must be enforced, and why

The native store copies values with `strcpy` into fixed buffers (`JasmineGraphIncrementalLocalStore.cpp` lines 239–546). A value that is too long overflows memory. So `TemporalFact` cuts every value **before** it reaches the store, never in the middle of a UTF-8 character:

| Field | Buffer in the store | Our cap |
|---|---|---|
| any property value | `PropertyLink::MAX_VALUE_SIZE` = 400 | 380 bytes |
| `type` (predicate) | `RelationBlock::MAX_TYPE_SIZE` = 100 | 90 bytes |
| node `label` (type) | `NodeBlock::LABEL_SIZE` = 118 | 60 bytes |
| property name | `PropertyLink::MAX_NAME_SIZE` = 30 | our longest is 15 (`valid_from_prec`) |
| `time_text` | (property value) | 120 bytes |

**Storage cost.** Each property is one block of 434 bytes (30 + 400 + 4). A dated fact uses up to 8 blocks, about 3.5 KB, against 2 blocks today. For the KG sizes in this project that is acceptable. It is also one more reason the bitmap store exists for large graphs.

---

## 5. Building the graph (`tconstructkgl`)

### 5.1 Flow

```mermaid
sequenceDiagram
    participant U as telnet user
    participant M as Master
    participant D as Designated worker
    participant E as Extraction worker(s)
    participant L as Ollama / vLLM
    participant O as Partition owner(s)

    U->>M: tconstructkgl + file, runner, engine, model, chunk size
    M->>M: insert graph row, inference_engine = "temporal-<engine>"
    M->>D: same protocol as constructkgl, engine field = "temporal-ollama"
    D->>E: chunks (Pipeline, unchanged; engine string forwarded as is)
    E->>E: engine starts with "temporal-" → TemporalTupleStreamer
    E->>L: TEMPORAL_EXTRACTION prompt + chunk (temperature 0)
    L-->>E: JSON lines, one fact per line
    E->>E: TemporalFact: validate, parse dates, cap sizes → edge JSON
    E-->>D: edge JSON (same shape as today)
    D->>D: entity resolution + Fennel (unchanged)
    D->>O: local edges and edge cuts (unchanged)
    O->>O: addEdgeFromJson → native store + FAISS (unchanged)
    D-->>M: meta → graph status = OPERATIONAL (unchanged)
```

### 5.2 How the "temporal" mode reaches the extraction worker without a protocol change

The engine string travels unchanged from the master to the extraction worker:

- master: `streamLocalGraphToDesignatedWorker`, `Pipeline.cpp:1511`;
- designated worker: `Pipeline` constructor, forwarded at `Pipeline.cpp:725`;
- extraction worker: `streaming_tuple_extraction`, `JasmineGraphInstanceService.cpp:4494`.

Nothing between these points reads it. So:

- The **master** command `tconstructkgl` sends `"temporal-" + engine`, for example `temporal-ollama`.
- The **extraction worker** gets one new branch, the only change in that function:

  ```cpp
  if (llmInferenceEngine.rfind("temporal-", 0) == 0) {
      streamer = std::make_unique<TemporalTupleStreamer>(llm, llmHost, llmInferenceEngine.substr(9));
  } else if (llmInferenceEngine == "ollama") { ...existing... }
  ```

- `constructkgl` never sends a string starting with `temporal-`, so its behaviour cannot change.

### 5.3 The extraction prompt (new, `TemporalPrompts.h`)

The prompt asks for **JSON Lines**: one object per line, with named fields. It does not ask for a positional array. Named fields remove the "null in field 5 drops the whole tuple" problem (B3). They also let the parser keep good lines when one line is bad.

```json
{"s":"Radio City","s_type":"Organization","p":"launchedIn","o":"Chennai","o_type":"Place","time_type":"point","from":"7 July 2006","to":"7 July 2006","time_text":"7 July 2006"}
```

Rules in the prompt:

1. One fact per line, and nothing else: no markdown and no surrounding array.
2. `s` and `o` must be named entities. They must never be a pronoun or a date. A date goes in `from`/`to`.
3. `time_type`:
   - `point` for one-off events (launched, founded, born, won, released);
   - `start` for "became, joined, since";
   - `end` for "left, resigned, closed, until";
   - `interval` for explicit ranges;
   - `none` if there is no time.
4. Copy the dates as written. Do not invent a day or month that the text does not give.
5. Resolve "the same year" or "later that year" **only** when that year is written in the same chunk. Otherwise use `none` and put the words in `time_text`.
6. If a sentence has a date that applies to several facts, give every one of those facts the date.

A worked example inside the prompt uses neutral text, not Radio City, so the evaluation is not contaminated.

### 5.4 `TemporalTupleStreamer` and `TemporalFact`: parsing and validation

**Stream parser** (`TemporalTupleStreamer`)

- It reads the LLM's streamed reply and finds each complete `{...}` object.
- It counts braces **outside strings only**, tracking `"` and `\` escapes.
- Only then does it call `json::parse` on that one object, as the KG spec requires.
- Invalid objects are logged and skipped. The chunk is **not** retried for one bad line.
- The chunk is retried only for transport errors (curl failure, HTTP not 200) or when zero valid facts were parsed. It uses the existing retry settings.

**`TemporalFact::fromJson(obj)`** returns `std::optional<json>` (edge JSON) and never throws. It drops the fact when:

- `s`, `p` or `o` is missing, `null`, not a string, or empty after trimming;
- `s` or `o` is a pronoun (the same list as the old prompt);
- `o` (or `s`) parses as a date by itself, such as `"2006"` or `"July 2006"`;
- `s == o`.

For time:

- It parses `from` and `to` with `TemporalDate::parse`. A field that is missing, `null`, or not a date counts as unknown.
- It applies `time_type`, using the table in §4.3 to decide which of `valid_from`/`valid_to` to fill.
- If the type is `point` and only one of `from`/`to` is given, it uses that one for both.
- If `valid_from > valid_to`, the time fields are **dropped**, but `time_text` is kept so the information is not lost. This is logged as a warning.
- If the type is unknown or `none`, it writes no time properties, but keeps `time_text` if it is not empty.

Repairs for small-model mistakes, found with the Corvane Foods test document (gemma3:4b):

- **Date only in `time_text`.** The model often leaves `from`/`to` empty and writes the date only in `time_text` ("launched ... on 2 September 2011"). When `time_text` is a date and the source's own words, it is used: as `to` for an `end` fact, as `from` otherwise.
- **`start` or `end` with two dates in order** ("start", April 2012 to December 2019) becomes an `interval`; before, the end date was discarded and the role looked as if it were still held.
- **A role relation with one date is a `start`** (or an `end` if the date is in `to`), whatever the model called it: "became CEO in January 2016" is not a one-month event. `TemporalFact::isRoleRelation` matches a title followed by "of" (`ceoOf`, `chairmanOf`, `director of`, ...).
- **A paraphrased range is kept.** A `time_text` that is not the source's words normally drops the dates (the model moved a date from another sentence). A two-date range whose `from` and `to` are each in the source is kept ("from 2009 to 2018" for "from 2009 until 2018"); a single date is still dropped, because "2008" also occurs inside "May 2008" elsewhere.
- **The prompt's example includes an interval** ("from April 2012 to 2016"). Without one, the model split ranges into a start and an end fact.

It also applies the size caps in §4.5. It builds the edge ID from subject, predicate, object, `valid_from` and `valid_to`, so the same fact with two periods gets two IDs. The output JSON has exactly the shape `Pipeline` and `addEdgeFromJson` accept today:

```json
{"source":{"id":"radio city","properties":{"id":"radio city","label":"Organization","name":"Radio City"}},
 "destination":{"id":"chennai","properties":{"id":"chennai","label":"Place","name":"Chennai"}},
 "properties":{"id":"radio city_launchedin_chennai_2006-07-07_2006-07-07","type":"launchedIn",
   "valid_from":"2006-07-07","valid_to":"2006-07-07","valid_from_prec":"day","valid_to_prec":"day",
   "time_type":"point","time_text":"7 July 2006"}}
```

`Utils::canonicalize` is used for IDs, the same as today, so entity resolution behaves the same.

### 5.5 Master side

`tconstructkgl` follows `constructKGStreamLocalTXTCommand`, with three differences:

1. It inserts `inference_engine = "temporal-<engine>"` into the graph row. The column exists in `ddl/metadb.sql:20`, and the final update at `Pipeline.cpp` (~1612) does not overwrite it. This is how `tgraphrag` knows that a graph is temporal.
2. The resume check matches `upload_path` **and** `inference_engine LIKE 'temporal-%'`. A temporal build therefore never resumes a normal KG built from the same file, and the reverse is also true.
3. It checks that the engine is `ollama` or `vllm` before starting. The existing local command does not check this.

To keep the change small, it is written as a thin wrapper. The shared steps (path, URL download, `stat`, prompts) are moved into a helper that both commands call. If moving them breaks the 200-line limit, M3 copies them, and a later PR merges the two.

---

### 5.6 Incremental updates (`tupdatekgl`, and resuming `tconstructkgl`)

KG construction keeps two pieces of state in memory for one run only, on the designated worker:
- the entity key → numeric node ID map (`Pipeline::nodeIndex`, from 0);
- the Fennel partitioner's view of which vertices are in which partition.

The native store resolves nodes only by numeric ID (`NodeManager::addNode`). So a second run into the same graph would hand out IDs from 0 again: its new entities would take over existing nodes (their `name` is overwritten and new facts attach to the wrong entity). Resuming an interrupted `tconstructkgl` had the same problem.

An update continues the stored state instead:

1. **Master (`tupdatekgl`).** `checkGraph` requires a temporal graph with status operational. `TemporalRagCoordinator::updateOwners` then finds, for every partition, the live worker whose `incrementalLocalStoreMap` holds it (the "holds" query). There is no fallback, unlike retrieval: a partition no live worker holds (for example after a worker restart) makes the update fail with a message. A changed partition count also fails it. The graph is set to non-operational for the duration (`tgraphrag` refuses it) and back to operational when the streaming thread returns, however it ended.
2. **Routing.** `streamLocalGraphToDesignatedWorker` takes the owner list and sends the worker string as one `host:port:1` entry per slot, in partition order. The designated worker expands entries in order, so slot p, and with it partition p, goes to the worker that holds p. It is sent as a resume (`isResume = "y"`, `uploaded_bytes` reset to 0).
3. **Seed (designated worker).** For a temporal resume, the worker asks each partition owner for `{"op":"seed"}` over the existing `initiate-temporal-retrieve` command. The owner reads the partition read-only and replies with each node's ID and `name`, its local edges, and the largest edge `id`. `TemporalGraphSeed` rebuilds `TemporalFact::nodeKey(name) → id` and the next free node and edge IDs. Any failure stops the update before anything is written.
4. **Pipeline.** `Pipeline::seed` installs the map and the next IDs. `Partitioner::seedEdge` replays the stored local edges into Fennel, so a new edge of a known entity is drawn to the partition that already holds it.
5. **Store.** The owner already has the partition open in append mode in its streaming store. New nodes get new IDs and new vectors; known nodes are not embedded again (`isEmbeddingExist`).
6. **Forked children no longer close the parent's stores** (fix in `JasmineGraphInstanceService.cpp`, accept loop). A worker runs most commands in a `fork()`ed child, and when the child finished, the shutdown cleanup deleted every store in the inherited map. Each delete called `NodeManager::close()`, which rewrote the partition's `nodes.index.db` and `edgeIndex.db` from the child's fork-time copy. During an update, the designated worker's construction child runs while the same worker's parent process appends the new nodes (when it also holds a partition), so its exit erased the new index entries. The new nodes stayed in `nodes.db` but could no longer be found. Found in the end-to-end test. The child now removes the inherited pointers from the map, without deleting them, before the cleanup; stores the child opened itself are still closed.

7. **No duplicate facts.** The seed also returns each local edge's key (`TemporalFact::edgeKey`: subject, predicate, object and dates), and a temporal pipeline skips an edge whose key it has already seen (`Pipeline::setSkipDuplicateEdges`). So a fact repeated in the new document, or a rerun of the same file, adds nothing.
8. **Counts.** The stored edges are replayed into the per-partition counters too (`HDFSMultiThreadedHashPartitioner::seedLocalEdge`), so the graph's vertex and edge counts cover the whole graph, not only the last run.
9. **Vectors are saved.** When construction or an update finishes, the master asks every worker for `{"op":"persist"}`. Each worker waits (up to 120 s) for its embedding queue of the graph's partitions to drain and writes both FAISS indexes to disk, so a later worker restart keeps the vectors.

Limits:
- a fact whose wording or dates differ between documents is a different key and is stored again; the ranker still merges facts with the same group key and dates;
- an update needs every partition held by a live worker (see step 1).

## 6. Answering questions (`tgraphrag`)

### 6.1 Flow

```mermaid
sequenceDiagram
    participant U as telnet user
    participant M as Master (TemporalRagCoordinator)
    participant W as Each worker (session thread)
    participant L as Ollama / vLLM

    U->>M: tgraphrag + graph, question, runner, engine, model
    M->>M: check graph exists, status = 3 (op), engine LIKE 'temporal-%'
    M->>M: TemporalQuestion.parse(question) → intent + date range
    par one request per partition
        M->>W: initiate-temporal-retrieve (graph, partition, question)
        W->>W: open g{G}_p{P} read-only, node-index seeds, 2-hop walk, edge-index rel_sim
        W-->>M: one length-prefixed JSON frame of facts
    end
    M->>M: merge, dedupe, TemporalRanker (filter + order), top 15
    M->>L: TEMPORAL_ANSWER prompt + numbered timeline (temperature 0)
    L-->>M: answer text
    M-->>U: Answer + "Facts used" + done
```

**Where the steps run**

- **Coordination runs on the master,** in the telnet session's own thread; each connection already has one (`pthread_create` at `JasmineGraphFrontEnd.cpp:2755`). It is not routed through a worker, as `graphrag` is.
- **Retrieval runs on each worker, in a thread.** `initiate-temporal-retrieve` is added to `MULT_THREADED_CMDS`, so the worker serves it on a new thread (`JasmineGraphInstanceService.cpp:593-612`), not in a forked child. A fork was the first plan and was dropped, for this reason:
  - `FaissIndex` keeps static instances whose destructor **saves** the index. A forked child's exit would run it and rewrite `_faiss.index` / `_faiss_edge.index` on disk, possibly while the parent is writing them.

  The thread is safe because:
  - native-store file handles are `thread_local`, so the thread opens its own, in `"app"` mode (never truncated);
  - the thread closes them itself and never calls `NodeManager::close()`, which would rewrite the index files;
  - it only reads FAISS (`search`, `getEmbeddingById`, `isEmbeddingExist`), never adds to it.
- **Each partition goes to the worker that holds it** (found in end-to-end testing). A partition's vectors live in the memory of the worker that built it; they reach disk only when a process exits. KG construction does not record which worker built which partition (`assignPartitionToWorker` is commented out in `HDFSMultiThreadedHashPartitioner`), and `getWorkers(n)` orders workers by current CPU load, so `getWorkers(n)[p]` can name the wrong worker. The coordinator therefore:
  1. asks every worker in the metadb `worker` table `{"op":"holds","graph_id":G}`; each answers with the partitions loaded in its `incrementalLocalStoreMap` (keys `G_P`);
  2. sends partition `p` to its holder, or to `getWorkers(n)[p]` if no worker holds it (after a restart the store is read from disk).

  A worker that does not hold a partition and finds no `_faiss.index` file returns a warning and does **not** create a FAISS instance: an empty instance would be saved over the real file when that process exits.

### 6.2 Reading the question (`TemporalQuestion`, no LLM)

Rules, not an LLM, so the result is fast, repeatable and unit-testable:

| Intent | Matched by (case-insensitive, whole words) | Example | Constraint |
|---|---|---|---|
| `AS_OF` | a date with "in", "during", "on", "as of", or a date alone | "Where was it launched **in 2006**?" | range of that date |
| `BEFORE` | "before", "prior to", "until" + date | "What happened **before 2004**?" | `to < date.first` |
| `AFTER` | "after", "since", "from" + date | "Where did it expand **after 2005**?" | `from > date.last` |
| `BETWEEN` | "between D1 and D2", "from D1 to D2" | "between 2001 and 2005" | `[D1.first, D2.last]` |
| `FIRST` | "first", "earliest", "initially", "originally" | "Which city came **first**?" | order by `valid_from` ascending |
| `LAST` | "latest", "most recent", "last", "newest" | "What was the **latest** launch?" | order by `valid_from` descending |
| `CURRENT` | "now", "currently", "today", "at present" | "Who is the CEO **now**?" | `AS_OF` today (system date) |
| `WHEN` | starts with "when", "what year", "what date" | "**When** was it launched in Chennai?" | no filter; dated facts ranked higher |
| `NONE` | none of the above | "Who owns Radio City?" | no filter |

`TemporalDate::parse` provides the dates. When rules overlap, the more specific one wins: BETWEEN > BEFORE/AFTER > AS_OF; FIRST/LAST and WHEN can combine with a date.

### 6.3 Retrieval on each worker (`TemporalRetriever`)

The worker receives: graph ID, partition ID and question text. It does the following:

1. **Check that the partition is here.** If `<datafolder>/g{G}_p{P}_nodes.db` does not exist, reply `{"error":"partition-not-found"}` and then `-1`.

   This check is required. `NodeManager` opens files with `Utils::openFile`, which **creates** missing files (`Utils.cpp:1223`), so opening a partition that is not on this worker would leave empty stray stores behind.

2. **Open the store read-only** with `GraphConfig.openMode = NodeManager::FILE_MODE` ("app"), set explicitly.

   Any other value opens every file with `std::ios::trunc` and **wipes the partition** (`NodeManager.cpp:70-75`). A unit test must check that this field is set.

   The store is opened through `JasmineGraphIncrementalLocalStore(g, p, "app", true)` in the child process, so FAISS and `TextEmbedder` come with it. The shared `incrementalLocalStoreMap` cache is not used.

3. **Seeds.** Embed the question with `TextEmbedder`, using the same model as the index (`nomic-embed-text`, 768 dimensions). Take the top `SEED_K = 8` nodes from `faissNodeStore->search`, and keep those with cosine similarity ≥ `SEED_MIN_SIM = 0.35`.

4. **Walk 2 hops.** For each seed, read **every** incident relation:
   - local relations: `RelationBlock::getLocalRelation(node->edgeRef)`, then `nextLocalSource()` when the node is the source, or `nextLocalDestination()` when it is the destination;
   - central relations: `RelationBlock::getCentralRelation(node->centralEdgeRef)`, then `nextCentralSource()` / `nextCentralDestination()`. Note that the current SBS uses the *local* next-pointers on central relations (`SemanticBeamSearch.cpp:363-386`). We do not copy that.

   Then repeat once from each neighbour reached through a local relation, which gives hop 2. Every relation address is visited once. The walk stops at `MAX_FACTS_PER_PARTITION = 300`.

5. **Build each fact.** Read the relation properties with `RelationBlock::getAllProperties()`, which reads both local and central edges from the same `_edge_properties.db`. Read the names of the two endpoints with `NodeBlock::getAllProperties()`. Each fact contains:
   - subject, predicate, object (names);
   - every time property;
   - the partition and the edge ID;
   - `hop`;
   - `node_sim` = cosine(question, the endpoint nearest the question), from the node index;
   - `rel_sim` = cosine(question, the relation type), from the edge index (step 6), or `null` if no vector could be found.

   The worker sends both similarities and does not combine them. Combining is done by `TemporalRanker` on the master (§6.4), where it is pure code and covered by unit tests.

6. **Relation similarity from the edge index.** The edge index (`g{G}_p{P}_faiss_edge.index`) holds one vector per distinct relation type. Its key is the exact `type` string: `addLocalEdgeProperties` and `addCentralEdgeProperties` queue `type` for embedding before copying it. Because `TemporalFact` caps `type` at 90 bytes before it is stored (§4.5), the stored value and the index key are always the same string.

   For each distinct `type` met during the walk:
   1. If it is already in this request's cache (`std::unordered_map<std::string, std::optional<float>>`), use the cached value. A query sees few distinct types, so this is a handful of lookups per partition.
   2. Otherwise, if `faissEdgeStore->isEmbeddingExist(type)` is true, `rel_sim = Utils::cosineSimilarity(questionVec, faissEdgeStore->getEmbeddingById(type))`.
   3. Otherwise, the vector is missing; this happens when the embedding thread had not finished or failed for that type. Embed `type` once with `textEmbedder->embed(type)`, and use it if it returns a vector of the index dimension (768).
   4. If that also fails, cache `std::nullopt` and send `rel_sim: null`.

   Why the explicit `isEmbeddingExist` check: `getEmbeddingById` does not fail on a missing key. It returns a zero vector of the index dimension (`FaissIndex.cpp:274-275`), and `cosineSimilarity` returns 0 for a zero vector (`Utils.cpp:2574`). Without the check, a missing vector would quietly score 0 and push the fact down instead of falling back.

   The on-the-fly embedding is used only for this request. Nothing is written to the index: the retriever is read-only.

7. **Send.** Each fact goes as one JSON line, followed by `-1`.

**Memory:** every `NodeBlock*` and `RelationBlock*` returned by the store is deleted after use, as `addEdgeFromJson` does. Valgrind must report no "definitely lost" bytes for the retriever's unit test.

**Coverage in this version**

- Every edge lives in exactly one partition: a local edge in its own partition, an edge cut in the source's partition (`addEdgeCut(obj, sourceIndex)`).
- Both endpoints of every edge are embedded in that partition's FAISS index (`addSourceProperties`, `addDestinationProperties`).
- So a fact is found whenever one of its endpoints is close to the question, whichever partition it lives in.
- A path of 2 or more hops that crosses partitions is covered by the expansion round: every fact carries `subject_id` and `object_id`, and the master sends those node IDs to the other partitions (most similar facts first, at most `MAX_EXPAND_NODES` per partition), which walk them as hop 2. This works because the KG pipeline gives an entity the same node ID in every partition it is copied into; a node a partition does not hold is skipped. Far ends of cut edges (`far_node`) go the same way.

**Worker-to-partition mapping:** `JasmineGraphServer::getWorkers(numberOfPartitions)[i]` owns partition `i`. KG construction (`Pipeline.cpp:1437`) and graphrag (`AgentPlanExecutor.cpp:119`) both use this. The check in step 1 catches a mismatch, and the error is shown to the user.

### 6.4 Filtering and ranking (`TemporalRanker`, no LLM)

**Steps**

1. **Merge** the facts from all partitions, **removing duplicates** by (subject, predicate, object, valid_from, valid_to).
2. **Pair start/end facts.** For the same (subject, predicate, object), a `start` fact and a later `end` fact become one `interval` fact. "Became CEO in 2008" plus "left in 2015" becomes 2008–2015.
3. **Temporal match**, giving `tw` (1 = keep, 0.5 = keep lower, 0 = drop). Let `F` be `valid_from` and `T` be `valid_to`, with empty treated as open, and `[A, B]` be the question's range:

| Intent | `point` / `interval` | `start` (no end) | `end` (no start) | no time |
|---|---|---|---|---|
| AS_OF, CURRENT | `F ≤ B` and `T ≥ A` → 1, else 0 | `F ≤ B` → 1, else 0 | `T ≥ A` → 0.5, else 0 | 0.5 |
| BEFORE | `F < A` → 1, else 0 | `F < A` → 1, else 0 | `T < A` → 1, else 0 | 0.5 |
| AFTER | `T > B` (or `F > B`) → 1, else 0 | 1 | `T > B` → 1, else 0 | 0.5 |
| BETWEEN | overlap → 1, else 0 | `F ≤ B` → 1, else 0 | `T ≥ A` → 1, else 0 | 0.5 |
| WHEN, FIRST, LAST | 1 | 1 | 1 | 0.5 |
| NONE | 1 | 1 | 1 | 1 |

4. **Score.** Drop facts with `tw = 0`. For the rest:

   ```
   sim   = W_NODE × node_sim + W_REL × rel_sim      if rel_sim is present
         = node_sim                                 if rel_sim is null
   score = sim × tw × (hop == 1 ? 1.0 : 0.8)
   ```

   - **Weights:** `W_NODE = 0.6`, `W_REL = 0.4`, constants in `TemporalRanker.h`. The entity match counts more than the relation match. The relation decides between facts about the same entities: for example `broadcastFrom · 2004 → Mumbai` against `foundingDate · 3 July 2001` for "When did Radio City start broadcasting in Mumbai?"
   - **Tuning:** the weights are checked on the evaluation questions in M7 and changed there if needed. `tfacts` prints both similarities, so their effect is visible without the LLM.
   - **Clamping:** cosine can be negative. Both similarities are clamped to `[0, 1]` before weighting, so a negative relation score cannot push a fact with a strong entity match below unrelated facts.
   - **Fallback:** a fact with `rel_sim` null is not penalised. It is scored by its node match alone, the same as if the edge index did not exist.
5. **Order:**
   - FIRST: dated facts by `valid_from` ascending, then by score.
   - LAST: by `valid_from` descending.
   - Otherwise: by score.
   - Ties are broken by finer precision first, then by edge ID, so the order is stable.
6. **Keep the top 15.** If no dated fact is left after filtering, the answer prompt is told so (§6.5), and the facts without time are still sent.

### 6.5 The answer (new `TEMPORAL_ANSWER` prompt and `TemporalLLMClient`)

**Context given to the LLM:** a numbered timeline with dated facts first, sorted by date, then the facts without time:

```
Question: Where was Radio City launched in 2006?
Question time: 2006 (year)
Facts (dated):
[1] 2006 (year)          Radio City | launchedIn | Hyderabad     source time: "2006"
[2] 2006-07-07 (day)     Radio City | launchedIn | Chennai       source time: "7 July 2006"
Facts (no date):
[3] Radio City | type | radio station
```

**Rules in the prompt**

- Use only these facts.
- Keep each date at the precision given: write "in 2006", never "on 1 January 2006".
- When the question has a time, answer for that time only.
- For "first" or "latest", compare the dates.
- If the facts do not answer the question, reply exactly `Not found in the graph.`
- End with the fact numbers used, for example `[1][2]`.

**`TemporalLLMClient`** (new; it does not use `LLMUtils`):

- Ollama: `POST {host}/api/generate` with `{"model","prompt","stream":false,"options":{"temperature":0}}`.
- vLLM: `POST {host}/v1/chat/completions`.
- It removes a trailing `:N` parallelism suffix from the runner before building the URL. That suffix is what broke graphrag (B5).
- 120-second timeout and 2 retries with back-off. An empty or failed reply gives a clear error line, never a crash.

**Output to telnet:** `Answer: …`, then `Facts used:` with only the facts the answer cited (all 15 if it cited none), then `done`.

---

## 7. New files and changed files

**New files in `src/temporalrag/`**

| File | Job | Milestone |
|---|---|---|
| `TemporalDate.h/.cpp` | Time text → day range. **Done.** | M0 |
| `TemporalFact.h/.cpp` | LLM object → validated edge JSON | M1 |
| `TemporalPrompts.h` | Extraction and answer prompts | M2 |
| `TemporalTupleStreamer.h/.cpp` | Streams the LLM reply and parses JSON lines safely | M2 |
| `TemporalQuestion.h/.cpp` | Question → intent + date range | M4 |
| `TemporalRanker.h/.cpp` | Merge, pair, filter, order | M4 |
| `TemporalRetriever.h/.cpp` | Worker-side seeds + 2-hop walk on the native store | M5 |
| `TemporalLLMClient.h/.cpp` | Ollama/vLLM call for the answer | M6 |
| `TemporalRagCoordinator.h/.cpp` | Master side of `tgraphrag` / `tfacts` | M5–M6 |

**Small hooks in existing files**

| File | Change | Milestone |
|---|---|---|
| `server/JasmineGraphInstanceService.cpp` ~4494 | Branch to `TemporalTupleStreamer` | M3 |
| `frontend/JasmineGraphFrontEndProtocol.*` | `TCONSTRUCT_KG_LOCAL`, `TEMPORAL_GRAPHRAG`, `TEMPORAL_FACTS` | M3, M5, M6 |
| `frontend/JasmineGraphFrontEnd.cpp` ~2580 | Three `else if` lines + the `tconstructkgl` handler | M3, M5, M6 |
| `server/JasmineGraphInstanceProtocol.*` | `TEMPORAL_RETRIEVE = "initiate-temporal-retrieve"` | M5 |
| `server/JasmineGraphInstanceService.cpp` ~450 | One `else if` calling `TemporalRetriever` | M5 |
| `CMakeLists.txt`, `tests/unit/CMakeLists.txt` | New sources and tests | each |

---

## 8. Milestones

Each milestone is one PR: under 200 changed lines, with its own tests, reviewed by @miyurud, and never auto-merged.

| # | Scope | Tests that must pass | Done when |
|---|---|---|---|
| **M0** ✅ | `TemporalDate` | 6 gtests; valgrind clean | Done (unit image built, tests pass) |
| **P1** | Fix B4: the chunker loses the last line of a file | Unit test on the chunker with a 3-line file | `tconstructkgl` would inherit the bug otherwise |
| **M1** | `TemporalFact`: validation, date mapping, caps, pronoun/date-object rejection, edge ID | gtests for every row of §4.3 and every drop rule in §5.4; UTF-8-safe cut | Pure code; no network |
| **M2** | `TemporalPrompts.h` (extraction) + `TemporalTupleStreamer` | Parser gtests on recorded streams: split objects, braces inside strings, a bad line among good lines, `null` fields, no newline at the end | Parser never throws; bad lines skipped |
| **M3** | `tconstructkgl` + worker branch + metadb marker + resume rule | E2E in the sandbox: build from `radio_city.txt`; `cypher` shows `valid_from` etc.; no date nodes; `constructkgl` still works | Graph is `op` with dated edges |
| **M4** | `TemporalQuestion` + `TemporalRanker` | gtests for every intent row in §6.2 and every cell in §6.4, including start/end pairing and stable order; score tests for: both similarities present, `rel_sim` null (node-only fallback), negative cosine clamped to 0 | Pure code |
| **M5** | `TemporalRetriever` + `initiate-temporal-retrieve` + `tfacts` | E2E: `tfacts` on the M3 graph returns the Chennai and Hyderabad facts for "launched in 2006"; a missing partition gives a clean error; a unit test checks openMode is "app"; a unit test on the relation-similarity lookup covers a type in the index, a type missing from the index (falls back to `embed`), and `embed` failing (`rel_sim` null) | Retrieval correct without the LLM |
| **M6** | `TemporalLLMClient` + answer prompt + `tgraphrag` | E2E: the 5 questions in §10 | ≥ 4 of 5 correct (target 5/5) |
| **M7** | Spec `.agents/rules/architecture/temporalrag_spec.md` + evaluation script | — | Spec reviewed |

**Order and dependencies:** M1 and M4 depend on nothing and can be done in parallel. M2 needs M1. M3 needs M2 and P1. M5 needs M3 (for data) and M4. M6 needs M5.

---

## 9. Error handling: every failure has a defined result

| Situation | Where | Result |
|---|---|---|
| LLM unreachable or model missing | master, before starting | Message to the user; nothing is created |
| LLM line is not valid JSON, or has missing/`null` fields | `TemporalTupleStreamer` / `TemporalFact` | Line skipped and logged; the rest of the chunk is kept |
| Chunk gives 0 valid facts | streamer | Chunk retried (existing retry settings), then skipped |
| Value longer than the store's buffer | `TemporalFact` | Cut at a UTF-8 boundary before the store sees it |
| Unparseable date, date before 1900, or `from > to` | `TemporalFact` | Time fields left out; `time_text` kept |
| Object or subject is a date | `TemporalFact` | Fact dropped and logged |
| Same file already used by `constructkgl` | master | New temporal graph ID (resume filter in §5.5) |
| `tgraphrag` on an unknown graph ID | master | "Graph not found" |
| Graph still building (`nop`) | master | "Graph is not ready", with no `stoi("")` (see B2) |
| Graph is not temporal | master | "Graph N was not built with tconstructkgl" |
| Partition files not on the asked worker | worker | Error line + `-1`; master reports which partition |
| Worker down or no reply | master | 60-second socket timeout per worker; answer from the other partitions, with a warning line |
| FAISS node index empty or missing | worker | 0 facts + `-1` |
| Relation type has no vector in the edge index | worker | Embedded once for this request; nothing written to the index |
| That embedding call also fails | worker | `rel_sim: null`; the ranker scores the fact by its node match alone |
| No facts after filtering | master | Answer prompt told; reply is "Not found in the graph." |
| LLM answer empty or failed | master | "The answer model did not respond" + the facts list |
| Telnet client disconnects | master | Write fails → session ends cleanly, the same as other commands |
| Non-numeric or empty input to a prompt | master | Checked before use; no `stoi` on raw input |

---

## 10. Test plan

**Unit tests** (gtest, in `tests/unit/temporalrag/`): `TemporalDate`, `TemporalFact`, `TemporalTupleStreamer` (on recorded streams), `TemporalQuestion`, `TemporalRanker`, and the `TemporalRetriever` open-mode and partition-check guards.

**For every PR**, using the commands in `.agents/rules/02_agent_behavior.md`:

1. `docker build -f ./tests/unit/Dockerfile -t jasminegraph:unit .` and run the new tests.
2. `docker build -t jasminegraph:test .` with no new warnings.
3. `cpplint` with the CI flags.
4. Valgrind on the new tests.
5. End-to-end tests run **only in the sandbox container** (`jg-docker-sandbox2`), never with `test-docker.sh` on the host.

**End-to-end questions** (Radio City text, built with `tconstructkgl`):

| Question | Correct answer | Old `graphrag` gave |
|---|---|---|
| When was Radio City launched in Chennai? | 7 July 2006 | ✅ 7 July 2006 |
| Who is the CEO of Radio City? | Ashit Kukian (needs P1) | ❌ not in data |
| Where was Radio City launched in 2006? | Hyderabad and Chennai | ⚠️ Hyderabad only |
| Which city did Radio City launch in first? | Bengaluru (2001) | ❌ Hyderabad 2006 |
| When did Radio City start broadcasting in Mumbai? | 2004 | ❌ 3 July 2001 |

A second, longer text with real intervals (a person's career, or a club's managers) is added in M7, to test `start`/`end` pairing and AS_OF questions.

---

## 11. Known limits of this version, and later work

- **Cross-partition expansion is one extra hop.** The Fennel variant used by KG construction places both endpoints of an edge in the same partition (`secondIndex = firstIndex`), so an entity is copied into each partition its edges reach and `central_relations.db` stays empty. Expansion therefore follows shared node IDs (§6.3), one round only.
- **One day is the finest time unit.** There is no time of day or time zone.
- **Relative dates** across chunks ("two years later") are not resolved.
- **No graph algorithms on a date.** That is Phase B, the bitmap store in [temporal-store-design.md](temporal-store-design.md). The edge properties defined here are the input for it: `valid_from` and `valid_to` map directly to the `added` and `ended` bits.
- **No source tracking** (which chunk a fact came from). A `src_chunk` property could be added later.
- **Routed through the job scheduler (GQSM)** as `TemporalGraphRagExecutor` (job type `tgraphrag`), with SLA recording under the `tgraphrag` command. The executor still fans out directly to the partition owners.
- **Vectors are saved only at the end of a temporal construction or update** (§5.6 step 9). The plain `constructkgl` path still writes them only at worker exit. Updates still need a live holder, because the worker that holds a partition's streaming store is the one that appends to it (§5.6).
- **AFTER cannot tell an event from a state.** "Which cities did Radio City enter after 2008?" keeps "startedIn Lucknow, since 2003", because an open `start` fact is still true after 2008 (§6.4), and the answer model may then list it. Telling "entered" (the start must be after the date) from "operated" (the fact must reach past it) needs the question's verb, which the rule-based parser does not read.
- **Common nouns as entities are repaired only from the text right after them.** Small models write "launched its station in Pune" as object "station" even when the prompt says not to, and a retry at temperature 0 repeats it. `TemporalFact::namedPlaceFor` takes the place from "station in/at <Name>" in the chunk and moves the noun into the predicate (`launchedStationIn` Pune); other cases are dropped.
- **Small extraction models invent dates.** A date whose year does not occur in the source chunk is dropped (the fact is kept); a wrong date with a year that does occur cannot be caught.

---

## 12. Found while planning (fixed on this branch)

These were in existing code. Each is fixed on this branch; the fix is given after the problem:

- **`SemanticBeamSearch` walks central relations with local next-pointers** (`SemanticBeamSearch.cpp:363-386`). This can skip or misread edge cuts. **Fixed:** the central-relation walk uses `nextCentralSource`/`nextCentralDestination`.
- **`SemanticBeamSearchExecutor` read threads call `results.push_back` without a lock.** This is a data race when there are 2 or more partitions. **Fixed:** pushes are under a mutex, and bad lines are skipped instead of throwing.
- **The SBS store cache never hits.** The worker looks up `g{G}_p{P}` (`JasmineGraphInstanceService.cpp:6237`), but `loadStreamingStore` saves the store under `{G}_{P}` (line 900). Each query loads a new store and leaks the old pointer. If the key ever did match, that branch builds a `GraphConfig` with an empty `openMode`, which **truncates** the partition files. **Fixed:** each query opens a private read-only store (`openQueryStore`) and deletes it afterwards; the shared map is not touched. The stray `delete NodeBlock::nodesDB` at the end of the handlers is removed.
- **An old metadb lacks the KG columns** (`llm_runner_string`, `inference_engine`, `model`, ...). They are in `ddl/metadb.sql`, but a metadb created before they were added never gets them, and the HDFS `constructkg` insert fails on it. The temporal commands add `inference_engine` if it is missing. **Fixed:** `SQLiteDBInterface::init` adds every missing KG column to `graph`.
- **`cypher` relationship queries return nothing on the current build** (`MATCH (n)-[r]->(m) RETURN n,r,m`) for streaming KG graphs, while node queries work. The 5-week-old image returned edges for the same graph. **Fixed:** `DirectedAllRelationshipScan` (sequential and parallel) compared every relation's type with the plan's `relType`, which an untyped pattern does not have, so all were skipped. The type check now runs only when the plan has a type.
- **A forked worker child saves its copy of every FAISS index at exit.** `FaissIndex::instances` is a static map, so each `fork()`ed command inherits the parent's indexes and its `exit()` writes them to disk as they were at fork time. The parent's memory stays correct, and its own exit writes the current state, but the files on disk can be older than the parent's indexes. **Fixed:** `FaissIndex` records its owner PID, and a forked child's copy is freed without saving.
- **`strcpy` into fixed buffers in `JasmineGraphIncrementalLocalStore`** (lines 239–546) overflows for long values. Our code caps values before this point, but the existing KG path does not. **Fixed:** all 12 copies use a bounded, UTF-8-safe copy.

Also fixed on this branch, found during the implementation:

- **Resume read `result[0][0]` of an empty `uploaded_bytes` query** (`Pipeline.cpp`, HDFS and local paths). It now defaults to 0.
- **Plain `constructkgl` accepted an empty or non-numeric chunk size, runner or model**, and an empty chunk size hung the master and the worker. The frontend now refuses them.
- **Fennel divided 0 by 0 on the first edge** (alpha with no vertices yet); LDG had the same case. Both now use a neutral value.
- **`NodeManager::getAdjacencyList` leaked every relation** and did not check for missing endpoints.
- **The old graphrag planner's fallback used the prompt as the objective**, and its JSON parse failed on text around the object.
- **`AgentPlanExecutor` recorded graphrag latency as `cypher`**, mixing it into the Cypher SLA. It now uses `graphrag`. Neither `graphrag` nor `tgraphrag` had a row in `sla_category`, so their SLAs were never stored; `ddl/perfdb.sql` has them now, and `PerformanceSQLiteDBInterface::init` adds them to an older performance DB.
