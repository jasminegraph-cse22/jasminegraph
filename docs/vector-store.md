# The Vector Store in JasmineGraph

**How it is built, how GraphRAG uses it today, and how you can use it**

Checked against the source on branch `graph_storage` (commit `1b0781a6`) on 13 Dec 2026.
Every claim points at the file it comes from, so you can re-check it as the code changes.

Companion to:

- [graph-structures.md](graph-structures.md): all the stores and what each one can represent;
- [temporal-graphrag-use-cases.md](temporal-graphrag-use-cases.md): where a time-aware GraphRAG
  pays off.

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install *Markdown Preview Mermaid Support* (`bierner.markdown-mermaid`) and open
> the preview with `Ctrl+Shift+V`.

---

## Summary

- **What it is.** Two small classes in [src/vectorstore/](../src/vectorstore/):
  - `TextEmbedder` turns text into vectors by calling an embedding server over HTTP
    (Ollama with `nomic-embed-text`, 768 dimensions, by default).
  - `FaissIndex` stores the vectors in a FAISS `IndexFlatL2` (exact, brute-force, all in RAM)
    and keeps a two-way map between FAISS's integer IDs and JasmineGraph's string keys.
- **Two indexes per partition, on every worker:**
  - a **node index**, keyed by node ID. The vector is the embedding of the node's property
    values;
  - an **edge-type index**, keyed by the relationship type text (`"worksFor"`). It holds **one
    vector per distinct type**, not one per edge.
- **Only the knowledge-graph builder (`constructkg`) fills it.** `adhdfs` reads the "enabled"
  setting but then passes `false`. Kafka streaming queues requests that nothing processes
  ([§7](#7-known-issues-and-limits)).
- **GraphRAG uses it in two places:**
  1. **Seeds.** Each worker embeds the question and takes the 5 nearest nodes from its own node
     index.
  2. **Scoring hops.** Semantic beam search walks out from the seeds through the native store.
     It scores each path by how similar its nodes and relationship types are to the question,
     and keeps the best 15 per hop for 3 hops.
- **Nothing is updated or deleted.** A key is embedded once. The index is written to disk only
  when the worker process exits normally.

---

## 1. Where the vector store sits

The vector store is not a separate service. It is a library used **inside each worker**, next to
that worker's native store partition. It only ever holds vectors for the partition it sits
beside.

```mermaid
flowchart LR
    subgraph MASTER["Master"]
        FE["Frontend<br/>constructkg, sbs, graphrag"]
        KGP["KG pipeline<br/>LLM extracts triples"]
    end

    subgraph W0["Worker, partition 0"]
        LS0["Incremental local store"]
        NS0["Native store<br/>g1_p0_nodes.db ..."]
        VN0["Node index<br/>g1_p0_faiss.index"]
        VE0["Edge-type index<br/>g1_p0_faiss_edge.index"]
        SBS0["Semantic beam search"]
    end

    EMB["Embedding server<br/>(Ollama, nomic-embed-text)"]

    FE --> KGP -->|"edges with isEmbedGraph = 1"| LS0
    LS0 --> NS0
    LS0 -->|"text to embed"| EMB
    EMB -->|"vectors"| VN0
    EMB -->|"vectors"| VE0
    FE -->|"sbs / graphrag"| SBS0
    SBS0 --> VN0
    SBS0 --> VE0
    SBS0 --> NS0
```

Every other worker has the same layout for its own partition.

---

## 2. Internal structure

### 2.1 The classes

| Class | File | Job |
|---|---|---|
| `HttpClient` | [TextEmbedder.h](../src/vectorstore/TextEmbedder.h) | A thin libcurl `POST` wrapper. Connect timeout 5 s, request timeout 300 s. |
| `TextEmbedder` | [TextEmbedder.cpp](../src/vectorstore/TextEmbedder.cpp) | `embed(text)` for one string, `batch_embed(texts)` for many. Retries 3 times with back-off of 1 s and then 2 s. |
| `FaissIndex` | [FaissIndex.cpp](../src/vectorstore/FaissIndex.cpp) | Holds one FAISS index and its ID maps. Adds, searches, looks up vectors and saves to disk. |

The two `TextEmbedder` methods call **different endpoints** on the same server:

| Method | Endpoint | Request body | Used for |
|---|---|---|---|
| `batch_embed` | `POST {endpoint}/v1/embeddings` (OpenAI style) | `{"model": m, "input": [texts]}` | Everything stored at ingestion time |
| `embed` | `POST {endpoint}/api/embeddings` (Ollama style) | `{"model": m, "prompt": text}` | The user's question at query time |

Ollama serves both, so this works with the default setup. If you swap in an embedding server
that only speaks the OpenAI API, `embed` will fail. Queries would then break, but ingestion
would keep working.

### 2.2 Inside a `FaissIndex`

```mermaid
flowchart LR
    subgraph FI["FaissIndex (one per file path)"]
        direction LR
        IDX["faiss::IndexFlatL2<br/>dim = 768<br/>row 0, row 1, row 2 ..."]
        M1["nodeIdToEmbeddingIdMap<br/>string → idx_t<br/>'17' → 0<br/>'42' → 1"]
        M2["embeddingIdToNodeIdMap<br/>idx_t → string<br/>0 → '17'<br/>1 → '42'"]
        MTX["std::mutex mtx"]
    end
    M1 -.-> IDX
    IDX -.-> M2
```

- **The FAISS index** is `IndexFlatL2`. It keeps every vector in one array in RAM and searches by
  comparing the query with every row (exact search, squared L2 distance). Nothing is trained and
  nothing is approximate.
- **IDs.** FAISS rows are numbered `0, 1, 2, …` in insertion order. `add` uses the current
  `ntotal` as the new ID ([FaissIndex.cpp](../src/vectorstore/FaissIndex.cpp) `add`), so the
  FAISS ID is simply the row number.
- **The two maps** translate between row numbers and JasmineGraph's string keys. FAISS itself
  only knows integers. For the node index the key is the node ID. For the edge-type index the
  key is the type text.
- **Locking.** One mutex guards the index and the maps in `add`, `search`, `save`, `load`,
  `isEmbeddingExist`, `getEmbeddingById` and `getEmbeddingsByIds`.
  `getNodeIdFromEmbeddingId` reads the map **without** taking the lock.

### 2.3 One instance per file: the factory

The constructor is private. You get an index from the factory:

```cpp
FaissIndex* idx = FaissIndex::getInstance(768, "/var/tmp/jasminegraph/g1_p0_faiss.index");
```

`getInstance` keeps a static `map<filepath, unique_ptr<FaissIndex>>`. Asking for the same path
twice returns the same object. This is how the ingestion thread and the query threads on one
worker end up sharing one index. When a path is first seen, the constructor calls `load`, which
either reads the file or creates an empty `IndexFlatL2(dim)`.

### 2.4 Two indexes per partition

Both are opened in the `JasmineGraphIncrementalLocalStore` constructor
([JasmineGraphIncrementalLocalStore.cpp](../src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp)),
using the native store's file prefix `<datafolder>/g<graphId>_p<partitionId>`
([NodeManager.cpp](../src/nativestore/NodeManager.cpp)).

| | Node index | Edge-type index |
|---|---|---|
| File | `g<G>_p<P>_faiss.index` + `.map` | `g<G>_p<P>_faiss_edge.index` + `.map` |
| Member | `faissNodeStore` | `faissEdgeStore` |
| Key | node `id` (string) | relationship `type` text, e.g. `worksFor` |
| Text that is embedded | Every property value of the node except `id`, one per line, in the order they appear in the JSON | The type string itself |
| One vector per | node seen on this partition | distinct type seen on this partition |

For example, a node arriving as:

```json
{"id": "17", "pid": 0, "properties": {"id": "17", "label": "Person", "name": "Tim Cook"}}
```

is embedded from the text `"Person\nTim Cook\n"`. The **keys are not embedded**, only the
values, so `name: Paris` and `city: Paris` give the same vector.

A node can appear in **more than one partition's** node index. When a worker stores a
cross-partition edge (an edge cut), it embeds both ends, including the end that belongs to
another partition.

### 2.5 On-disk format

`save` writes two files ([FaissIndex.cpp](../src/vectorstore/FaissIndex.cpp)):

1. `<path>`: the FAISS index, written with `faiss::write_index`;
2. `<path>.map`: the key map, in raw native byte order:

```text
size_t  count
repeat count times:
    size_t  keyLength
    char    key[keyLength]
    int64   faissId
```

Only `nodeId → faissId` is written. `load` rebuilds the reverse map. Keys longer than
1024 bytes are skipped on load.

**When it is saved:** only in `~FaissIndex()`. The instances live in a static map, so that
destructor runs only when the worker process exits normally. A killed or crashed worker
loses every vector added since it started (see [§7](#7-known-issues-and-limits)).

### 2.6 Configuration

From [conf/jasminegraph-server.properties](../conf/jasminegraph-server.properties):

| Property | Default | Meaning |
|---|---|---|
| `org.jasminegraph.vectorstore.enabled` | `true` | Read by `adhdfs`, but currently not acted on (see §3.1) |
| `org.jasminegraph.vectorstore.dimension` | `768` | Must match the model's output size, otherwise `add` and `search` throw "dimension mismatch" |
| `org.jasminegraph.vectorstore.embedding.model` | `nomic-embed-text` | Model name sent to the embedding server |
| `org.jasminegraph.vectorstore.embedding.ollama.endpoint` | `http://ollama:11434` | Base URL; the endpoint paths are added to it |

`docker-compose.yml` starts the `ollama` service that this URL points to.

**Memory.** 768 floats take 3 KB, so 1 million vectors need about 3 GB of RAM per index.
Each partition holds its own share.

---

## 3. Write path: how vectors get in

### 3.1 Which ingestion commands embed

| Command | Reaches the incremental local store? | Embeds? | Why |
|---|---|---|---|
| `constructkg` / `constructkgl` | Yes, through `HDFSMultiThreadedHashPartitioner` | **Yes** | [Pipeline.cpp](../src/knowledgegraph/construction/Pipeline.cpp) passes `isEmbedGraph = true` |
| `adhdfs` | Yes, same partitioner | **No** | [HDFSStreamHandler.cpp](../src/util/hdfs/HDFSStreamHandler.cpp) reads the property but passes `false` |
| `adstrmk` (Kafka) | Yes, through `InstanceStreamHandler` | **Queued, never processed** | `loadStreamingStore` always opens the store with embedding on, but the thread that processes the queue is only started for file uploads |
| `adgr`, `adrdf`, … | No (static store) | No | — |

### 3.2 The pipeline

On the worker, `processFile` in
[JasmineGraphInstanceService.cpp](../src/server/JasmineGraphInstanceService.cpp) reads the
partition file line by line. When `isEmbedGraph` is set, it first starts one background thread
running `getAndStoreEmbeddings()`.

```mermaid
sequenceDiagram
    participant F as processFile (reader)
    participant LS as IncrementalLocalStore
    participant Q as Request queues<br/>(nodes: map id→text,<br/>types: set)
    participant T as Embedding thread
    participant E as Embedding server
    participant NI as Node index
    participant EI as Edge-type index

    F->>LS: addLocalEdge / addCentralEdge (JSON line)
    LS->>LS: write node, edge, properties to native store
    LS->>NI: isEmbeddingExist(id)?
    LS->>Q: if new: queue (id, "value1\nvalue2\n")
    LS->>EI: isEmbeddingExist(type)?
    LS->>Q: if new: queue type
    LS-->>T: signal when a queue has more than 64 items
    T->>Q: take up to 64 nodes and up to 64 types
    T->>E: batch_embed(node texts)
    E-->>T: vectors
    T->>NI: add(vector, id)
    T->>E: batch_embed(type texts)
    T->>EI: add(vector, type)
    F->>LS: end of file: processing_done = true, broadcast
    T->>Q: process what is left, then exit
```

Points worth knowing:

- **Batch size** is 64 (`#define BATCH_SIZE 64` in
  [JasmineGraphIncrementalLocalStore.cpp](../src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp)).
- **Duplicates are skipped twice:** once if the key is already in the index, and once if it
  is already waiting in the queue. So a node or type is embedded only **the first time it is
  seen**, using the properties it had then.
- **Only `addLocalEdge` wakes the thread.** Central edges add requests but do not signal, so
  those are picked up on the next local-edge signal or at end of file.
- **Errors stop the thread.** An exception from the embedding server (after its 3 retries)
  ends the thread. Requests that arrive after that stay unprocessed, and the error is only
  logged at debug level.

---

## 4. Read path: how GraphRAG uses it

Two frontend commands use the vector store. Both end up running **semantic beam search (SBS)**
on every worker.

| Command | Executor | What it does |
|---|---|---|
| `sbs` | [SemanticBeamSearchExecutor.cpp](../src/frontend/core/executor/impl/SemanticBeamSearchExecutor.cpp) | Runs SBS for one question on all workers, merges the paths, returns the top 50 (`TOP_RELEVANT_INFORMATION_COUNT`) |
| `graphrag` | [AgentPlanExecutor.cpp](../src/frontend/core/executor/impl/AgentPlanExecutor.cpp) | An LLM splits the question into sub-questions. SBS runs for each one, the top 10 paths go back to the LLM, and its answer is streamed out |

### 4.1 `graphrag` end to end

```mermaid
sequenceDiagram
    actor U as Client
    participant M as Master (AgentPlanExecutor)
    participant D as Designated worker (graphrag_command)
    participant L as LLM
    participant Wi as Every worker i (SBS)

    U->>M: graphrag, graph ID, question
    M->>D: question, LLM settings, worker list
    D->>L: AgentProtocol::getPlan(question)
    L-->>D: plan with SBS objectives (sub-questions)
    loop each objective
        D->>Wi: initiate-semantic-beam-search(sub-question)
        Wi->>Wi: embed(sub-question) → q
        Wi->>Wi: seeds = node index search(q, 5)
        Wi->>Wi: 3 hops of beam search, width 15
        Wi-->>D: scored paths (JSON)
        D->>D: sort by score, keep top 10
        D->>L: AgentProtocol::getResponse(question, paths)
        L-->>D: answer
        D-->>U: answer_chunk ... end
    end
```

### 4.2 What each worker does in SBS

Code: [SemanticBeamSearch.cpp](../src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp).
The worker sets the parameters in `semantic_beam_search_command`
([JasmineGraphInstanceService.cpp](../src/server/JasmineGraphInstanceService.cpp)):
`numHops = 3`, `beamWidth = 15`.

**Step 1: embed the question.** `textEmbedder->embed(question)` gives the query vector `q`.

**Step 2: find seeds** (`getSeedNodes`).

- `faissNodeStore->search(q, 5)` returns the 5 closest node vectors **in this partition's
  index**.
- Each FAISS ID is mapped back to a node ID, and the node is loaded from the native store.
- The seed score is the cosine similarity `cos(q, node vector)`. Seeds with a score below
  `SEMANTIC_LOWER_THRESHOLD` are dropped.

So the whole cluster starts from up to 5 × *number of partitions* seeds.

**Step 3: expand, hop by hop.** For every path in the beam, the worker follows each local and
central edge of the last node and builds a new path. Edges and nodes already on the path are
skipped. When the last node is on **another partition**, the paths are batched and sent to that
worker with `EXPAND_NODE_BATCH`, and that worker expands them on its own native store.

**Step 4: score the new hop.**

```text
new path score = old path score
               + cos(q, vector of the relationship type)     ← from the edge-type index
               + cos(q, vector of the new node)              ← only on the remote path (see §7)
```

The type vectors come from `faissEdgeStore->getEmbeddingsByIds(...)`. They are cached per
search in `typeEmbeddingCache`, so each type is looked up once.

**Step 5: prune.** Sort the new paths by score and keep the best 15. Paths that cannot be
extended are sent to the output straight away, with their score divided by the hop number.

**Step 6: output.** After 3 hops, every surviving path goes to the output buffer with
`score / (numHops + 1)`. The master merges the buffers from all workers.

### 4.3 Worked example

The numbers are illustrative. Question: *"Who runs the company that makes the iPhone?"*

```mermaid
flowchart LR
    Q(["q = embed(question)"])
    TC["Tim Cook<br/>seed, cos = 0.71"]
    AP["Apple Inc."]
    IP["iPhone"]
    Q -.->|"node index search"| TC
    TC -->|"worksFor<br/>cos(q, 'worksFor') = 0.38"| AP
    AP -->|"manufactures<br/>cos(q, 'manufactures') = 0.52"| IP
```

| Hop | Path | Added | Score |
|---|---|---|---|
| 0 | Tim Cook | seed similarity 0.71 | 0.71 |
| 1 | Tim Cook → worksFor → Apple Inc. | type 0.38 | 1.09 |
| 2 | … → manufactures → iPhone | type 0.52 | 1.61 |

On the local path the node similarity of Apple Inc. and iPhone is **not** added. If Apple Inc.
lived on another partition, the remote worker would add `cos(q, Apple Inc.)` as well
([§7](#7-known-issues-and-limits)).

The returned path JSON carries every node's and edge's properties plus per-hop traces
(`hop`, `from`, `relation`, `to`, `relationScore`, `cumulativeScore`). This is the context
the LLM sees.

### 4.4 What the vector store is and is not doing here

- **It does pick the starting points.** SBS can only find an answer reachable within 3 hops of
  a node whose *text* is close to the question.
- **It does steer the walk**, but only through **relationship type names** and node text. The
  walk never reads edge properties such as `when` or `where` for scoring.
- **It is not used to rank the final context against the question** as one piece of text. The
  ranking is a sum of separate similarities along the path.

---

## 5. How to use it

### 5.1 Load a graph with embeddings

1. Make sure the embedding server is up and has the model:
   `ollama pull nomic-embed-text` inside the `ollama` container.
2. Check that `vectorstore.dimension` matches the model (768 for `nomic-embed-text`).
3. Build the graph with **`constructkg`** (or `constructkgl`). This is currently the only path
   that fills the index.
4. Stop the workers **cleanly** so the destructors write the `.index` and `.map` files. They
   appear in the worker's data folder next to `g<G>_p<P>_nodes.db`.

### 5.2 Query it

Over the frontend socket (port 7777), the same way the integration test
[tests/integration/graphRAG/test.py](../tests/integration/graphRAG/test.py) does:

```text
sbs
Graph ID:      → 1
Input query :  → Who runs the company that makes the iPhone?
(paths stream back as JSON lines, highest score first)
```

`graphrag` takes the graph ID, the question and the LLM settings, and streams
`{"type": "answer_chunk", ...}` lines followed by `{"type": "end"}`.

### 5.3 Use it from C++

Inside a worker, for a graph and partition you already have a `NodeManager` for:

```cpp
#include "vectorstore/FaissIndex.h"
#include "vectorstore/TextEmbedder.h"

int dim = std::stoi(Utils::getJasmineGraphProperty("org.jasminegraph.vectorstore.dimension"));
FaissIndex* nodes = FaissIndex::getInstance(dim, nm->getDbPrefix() + "_faiss.index");
FaissIndex* types = FaissIndex::getInstance(dim, nm->getDbPrefix() + "_faiss_edge.index");

TextEmbedder embedder(
    Utils::getJasmineGraphProperty("org.jasminegraph.vectorstore.embedding.ollama.endpoint"),
    Utils::getJasmineGraphProperty("org.jasminegraph.vectorstore.embedding.model"));

// k nearest nodes to a piece of text
std::vector<float> q = embedder.embed("electric car maker");
for (auto& [faissId, dist] : nodes->search(q, 10)) {
    if (faissId < 0) break;                       // fewer than 10 vectors in the index
    std::string nodeId = nodes->getNodeIdFromEmbeddingId(faissId);
    NodeBlock* n = nm->get(nodeId);               // full node from the native store
}

// How close is a relationship type to the question?
float s = Utils::cosineSimilarity(q, types->getEmbeddingById("manufactures"));
```

Rules of thumb:

- **Always go through `getInstance`** (the constructor is private). Use the exact same path
  string as the ingestion code. A different spelling of the same file gives a second object,
  and whichever is destroyed last overwrites the other's saved file.
- **Check for `-1` IDs.** FAISS fills missing results with `-1` when the index holds fewer than
  `k` vectors, and `getNodeIdFromEmbeddingId(-1)` throws.
- **A missing key returns a zero vector**, not an empty one. The cosine of a zero vector
  is 0.
- **Use `batch_embed` for bulk work.** It sends one HTTP request per batch, while `embed`
  sends one per string.

### 5.4 Ways it can be used for (temporal) GraphRAG

These need no change to `FaissIndex`. Each one only changes *what* is embedded, or *how* the
search results are used.

| Idea | What changes | Why it helps |
|---|---|---|
| **Time-filtered seeds** | Ask `search` for more than 5 (say 50). Drop seeds whose edges have no lifespan overlapping the question's time, then keep the best 5 | Stops the walk starting from facts that were not true at the time asked about |
| **Time-checked hops** | In step 4 of SBS, look up each edge's lifespan in the temporal store. Give zero (or a penalty) to hops that do not overlap the path so far | Keeps paths where every hop was true at the same time (the "false chain" problem in [temporal-graphrag-use-cases.md](temporal-graphrag-use-cases.md) §2.2) |
| **Embed the fact, not just the type** | Add a third index keyed by edge ID, embedding `"<source> <type> <target> <when>"` | Lets the beam tell apart two `worksFor` edges. Today they score the same |
| **Embed keys with values** | Build node text as `"name: Tim Cook"` instead of `"Tim Cook"` | Separates `city: Paris` from `name: Paris` |
| **Final rerank** | Embed each finished path as one sentence and rerank by `cos(q, path)` before sending it to the LLM | Ranks whole paths by meaning, not by a sum of separate parts |
| **Plain vector RAG baseline** | Answer from the top `k` nodes of `search` alone, with no walk | A cheap baseline to show what the graph walk adds in an evaluation |

---

## 6. File map

| File | What to read it for |
|---|---|
| [src/vectorstore/FaissIndex.h](../src/vectorstore/FaissIndex.h), [.cpp](../src/vectorstore/FaissIndex.cpp) | The index, ID maps, factory, save and load |
| [src/vectorstore/TextEmbedder.h](../src/vectorstore/TextEmbedder.h), [.cpp](../src/vectorstore/TextEmbedder.cpp) | HTTP calls to the embedding server |
| [src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp](../src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp) | What text is embedded, the request queues, the embedding thread |
| [src/server/JasmineGraphInstanceService.cpp](../src/server/JasmineGraphInstanceService.cpp) | `processFile` (starts the thread), `semantic_beam_search_command`, `EXPAND_NODE_BATCH` handler, `graphrag_command` |
| [src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp](../src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp) | Seeds, hop expansion, scoring, pruning |
| [src/knowledgegraph/construction/Pipeline.cpp](../src/knowledgegraph/construction/Pipeline.cpp) | The one ingestion path that turns embedding on |
| [.agents/rules/architecture/vectorstore_spec.md](../.agents/rules/architecture/vectorstore_spec.md) | The short architecture spec for agents |

---

## 7. Known issues and limits

Found while reading the code for this document. None of them has been fixed here.

| # | Issue | Where | Effect |
|---|---|---|---|
| 1 | `SEMANTIC_LOWER_THRESHOLD` is declared `const int` and set to `0.55`, so it becomes `0` | [Conts.cpp](../src/util/Conts.cpp) | Seed filtering only drops seeds with negative similarity. Any of the top 5 is accepted |
| 2 | Local hops do not add node similarity; remote hops (`EXPAND_NODE_BATCH`) do | `SemanticBeamSearch.cpp` vs. `JasmineGraphInstanceService.cpp` | Paths that cross partitions get higher scores. Results depend on how the graph was partitioned |
| 3 | The index is saved only in the destructor | `FaissIndex::~FaissIndex` | A killed or crashed worker loses its vectors. After a restart the native store still has the nodes, but they are never re-embedded |
| 4 | `adhdfs` reads `vectorstore.enabled` but passes `false` | [HDFSStreamHandler.cpp](../src/util/hdfs/HDFSStreamHandler.cpp) | The setting has no effect. Only `constructkg` embeds |
| 5 | `loadStreamingStore` hard-codes `embedNode = true`, but only `processFile` starts the embedding thread | `JasmineGraphInstanceService.cpp` | On the Kafka path, requests pile up in memory and are never embedded |
| 6 | No update or delete | `FaissIndex` | Changing a node's properties later does not change its vector. Removed nodes stay searchable |
| 7 | `getEmbeddingById` returns `dim` zeros for an unknown key, but callers test `.empty()` | `FaissIndex.cpp`, `EXPAND_NODE_BATCH` handler | The "no embedding found" branch never runs. Missing nodes silently score 0 |
| 8 | `getNodeIdFromEmbeddingId` reads the map without the lock | `FaissIndex.cpp` | A data race if ingestion and queries run at the same time |
| 9 | `add(embedding)`, `isNodeEmbeddingExist` and `getNodeIdFromEmbeddingId(std::string)` are declared but not defined | `FaissIndex.h` | Calling them fails at link time |
| 10 | `IndexFlatL2` is exact and fully in RAM | `FaissIndex` | Search time grows linearly with the number of vectors, at about 3 KB of RAM per vector. Fine for LLM-built graphs, not for millions of nodes per partition. An IVF or HNSW index would scale further, but needs training or more memory |
| 11 | FAISS ranks seeds by L2 distance, but SBS scores them by cosine | `getSeedNodes` | The two agree only for unit-length vectors. If the model does not normalise its output, the 5 nearest by L2 may not be the 5 most similar by cosine |
