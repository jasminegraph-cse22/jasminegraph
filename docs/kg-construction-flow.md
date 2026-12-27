# How a Knowledge Graph Is Built in JasmineGraph

**What happens, and on which machine, when you run `constructkgl`**

Checked against the source on branch `graph_storage` (commit `2025c0b1`) and a live run on
26 Dec 2026 (Radio City text, 2 workers, `gemma3:4b` on Ollama).

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install the *Markdown Preview Mermaid Support* extension (`bierner.markdown-mermaid`)
> and open the preview with `Ctrl+Shift+V`.

---

## Summary

- **The master only coordinates.** It takes your request, gives the file to one worker, and saves
  the final counts. It never calls the LLM.
- **One worker runs the pipeline:** the *designated worker*. It splits the text, sends chunks out
  for extraction, merges the triples, and decides which partition each edge goes to.
- **Workers call the LLM.** The number of workers that extract in parallel is set by the
  `:N` at the end of the LLM runner address.
- **Each edge is stored by the worker that owns its partition.** That worker writes it to the native
  store and creates the embeddings for the vector store (FAISS).

---

## 1. Who does what

```mermaid
flowchart TB
    U(["You<br/>telnet localhost 7777"])

    subgraph MASTER["Master"]
        M1["① Create graph row<br/>pick a worker, send the file"]
        M6["⑥ Save vertex / edge counts<br/>and final status"]
    end

    subgraph DW["Designated worker (one worker)"]
        D2["② Split text into chunks"]
        D4["④ Merge triples, resolve entities,<br/>pick a partition for each edge"]
    end

    subgraph EW["Extraction workers (N of them)"]
        E3["③ Send each chunk to the LLM,<br/>get triples back"]
    end

    LLM[("Ollama<br/>gemma3:4b")]

    subgraph PW["Partition-owner workers"]
        P5["⑤ Write edges to the native store,<br/>create embeddings (FAISS)"]
    end

    U --> M1 --> D2 --> E3
    E3 <--> LLM
    E3 --> D4 --> P5
    D4 --> M6
```

The same worker can play several roles. In a 2-worker setup, the designated worker is usually also
an extraction worker and a partition owner.

---

## 2. Step by step

### ① Master: accept the request

- Asks for the file path, LLM runner, engine, model and chunk size.
- Creates the graph row in the meta database with status `5` and empty counts. `lst` shows it as
  `nop` until construction finishes.
- Picks the **designated worker**: the least-loaded worker according to Prometheus metrics. If no
  metrics are available it takes the last worker (log: `No valid metrics available; defaulting to
  last worker`).
- Sends that worker the file and the settings.
- **Code:** `constructKGStreamLocalTXTCommand` in
  [JasmineGraphFrontEnd.cpp](../src/frontend/JasmineGraphFrontEnd.cpp) →
  `Pipeline::streamLocalGraphToDesignatedWorker` in
  [Pipeline.cpp](../src/knowledgegraph/construction/Pipeline.cpp);
  `JasmineGraphServer::getDesignatedWorker` in [JasmineGraphServer.cpp](../src/server/JasmineGraphServer.cpp).

### ② Designated worker: split the text

- Reads the file into chunks of about the chosen size. It cuts at paragraph or line boundaries, so
  chunks can be smaller than the size you entered.
- Starts **N** extraction streams, one per LLM slot (see §3). Each stream sends chunks to a
  different worker.
- **Code:** `Pipeline::startStreamingFromBufferToWorkers` and `Pipeline::extractTuples`.
- **Log:** `Received chunksPerBatch : 1`, `Sending QUERY_DATA_START for chunk of size: 85`.

### ③ Extraction workers: call the LLM

- For each chunk, send the extraction prompt to Ollama and read back triples:
  `[subject, predicate, object, subjectType, objectType, when, where]`.
  `when` and `where` are included only when the text has them.
- Turn each triple into an edge: the IDs come from the names, and `type`, `when` and `where` become
  edge properties.
- Send the edges back to the designated worker.
- **Code:** `streaming_tuple_extraction` in
  [JasmineGraphInstanceService.cpp](../src/server/JasmineGraphInstanceService.cpp) →
  [OllamaTupleStreamer.cpp](../src/knowledgegraph/construction/OllamaTupleStreamer.cpp); the prompt is in
  [Prompt.h](../src/knowledgegraph/construction/Prompt.h).
- **Log:** `Connecting to Ollama server at: http://ollama:11434`, then one
  `Current: ["Radio City", "launchedIn", "Chennai", …]` line per triple.

### ④ Designated worker: merge and partition

- **Entity resolution:** gives each distinct name one node ID, so "Radio City" in every chunk becomes
  the same node.
- **Partitioning:** the Fennel streaming partitioner picks a partition for each edge.
  - Both ends in the same partition → a **local edge**.
  - Ends in different partitions → an **edge cut** (central store).
- Batches the edges into files and sends each batch to the worker that owns the partition.
- **Code:** `Pipeline::processTupleAndSaveInPartition`; [Partitioner.cpp](../src/partitioner/stream/Partitioner.cpp).

### ⑤ Partition-owner workers: store

- Write the edges and nodes (with their properties) to the **native store**: files
  `g{graph}_p{partition}_*.db`.
- Create embeddings with `nomic-embed-text` and add them to the **FAISS** indexes:
  `g{graph}_p{partition}_faiss.index` (nodes) and `_faiss_edge.index` (edge types).
- **Log:** `Node embedding batch size: 4`, `[Text Embedder] Model: nomic-embed-text`,
  `Finished processing file: …/1_1_localstore_0`.

### ⑥ Master: finish

- The designated worker sends the graph's vertex count, edge count and status.
- The master writes them to the meta database. Only now does `lst` stop showing `nop`, and only now
  is it safe to run `vcnt` / `ecnt` (see bug B2 in [bugs-found.md](bugs-found.md)).
- **Code:** end of `Pipeline::streamLocalGraphToDesignatedWorker`.

---

## 3. Settings that matter

| Prompt | Example | Effect |
|---|---|---|
| LLM runner hostname:port | `http://ollama:11434:1` | The **last number is required**: it is the number of parallel extraction streams (N). Without it, the port is read as N. |
| LLM inference engine | `ollama` | `ollama` or `vllm` |
| LLM model name | `gemma3:4b` | Must already be pulled in Ollama |
| Chunk size (Bytes) | `2048` | Upper limit per chunk. Smaller chunks mean more LLM calls, each with less context. |

**Running faster:**
- Use `:2` with 2 workers, so both extract at once. The Ollama container already serves two
  requests in parallel (`OLLAMA_NUM_PARALLEL=2`).
- Run Ollama on the GPU. In the test run it was on the CPU, at about one triple every 5 seconds.

---

## 4. Where the data ends up

| What | Where | Owner |
|---|---|---|
| Graph row: name, status, counts | `env/databases/metadb/jasminegraph_meta.db` | Master |
| Nodes, edges, properties (`type`, `when`, `where`, …) | `/var/tmp/jasminegraph-localstore/g{graph}_p{partition}_*.db` | Partition-owner worker |
| Node and edge-type embeddings | `/var/tmp/jasminegraph-localstore/g{graph}_p{partition}_faiss*.index` | Partition-owner worker |
| Temporal store | Not written by this pipeline | — |

Removing a graph does not delete the `g{graph}_p*` files (bug B1 in [bugs-found.md](bugs-found.md)).

---

## 5. Example run: Radio City text

| Step | Observed |
|---|---|
| ① | Graph ID 1 created. No metrics, so worker 1 was chosen. |
| ② | `chunksPerBatch : 1`. The first chunk was 85 bytes, the second 587 bytes. |
| ③ | Worker 1 extracted **26 triples** in about 3 minutes (CPU), for example `["Radio City", "launchedIn", "Chennai", "Organization", "City", "2006", "July 7"]`. |
| ⑤ | Worker 0 stored its partition's edges and created embeddings. |

---

What the stored graph looks like, and how GraphRAG answers questions on it, is in
[graphrag-walkthrough.md](graphrag-walkthrough.md).

---

## 6. Where the temporal store would fit (T5)

The temporal write should happen in **step ⑤**, on the partition-owner worker, right where each edge
is written to the native store. Then:

- each partition's temporal store sits next to its native store;
- the `when` that the LLM produced in step ③ is available on the edge being written;
- no extra network hop is needed.

The details are in [temporal-store-design.md §3.6](temporal-store-design.md#36-ingestion).
