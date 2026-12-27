# JasmineGraph for a Temporal GraphRAG: Findings and Discussion Summary

This summarises our study of JasmineGraph as the base for our final-year project, a **temporal
graph RAG system**. It covers what the code can represent today, how each storage layer works,
how the temporal store works in detail, what is broken or missing, and the options and decisions
we discussed for making the system temporal.

- **Period:** 28 Nov – 8 Dec 2026
- **Code checked:** branch `fix-nov25-26`, commit `2b2826ae`
- **Companion document:** [graph-structures.md](graph-structures.md), with Mermaid diagrams of
  every structure and a value-versus-effort chart of the options

**Conventions in this document:**
- Line counts are rough estimates from reading the code, not measurements.
- Items not yet confirmed are marked **(to verify)**.
- File references are relative to the repository root.
- Examples about "Alice" and "Acme" are fictional.

---

## Questions we discussed

| # | Question | Where |
|---|---|---|
| 1 | Which graph structures can JasmineGraph represent, and which are easy to add? | [graph-structures.md](graph-structures.md), §1, §5 |
| 2 | What does "labelled" mean? | §2.1 |
| 3 | Are labels, edge types and property keys predefined? | §2.2 |
| 4 | Are directed edges useful? | §2.3 |
| 5 | Why are parallel edges allowed? | §2.4 |
| 6 | What are attributed graphs? | §2.5 |
| 7 | What is a "vector index over nodes"? Do only nodes have one? Is it per partition? | §2.6 |
| 8 | Is `when`/`where` in the KG builder properly implemented? | §4 |
| 9 | How does the temporal store work? | §3 |
| 10 | What does "use the data's own timestamps for snapshots" mean, compared with today? | §5.2 |
| 11 | What does "add the relationship type to the temporal key" mean? | §5.3 |
| 12 | Why can't we answer "When did Alice work for Acme?", and what has to change? | §6 |
| 13 | What does "let edges end" mean? | §5.5 |
| 14 | How do we connect the KG builder to the temporal store? | §5.6 |
| 15 | Isn't time stored redundantly in both the native and temporal stores? | §7 |

---

## 0. Key takeaways

1. **JasmineGraph's main structure is a directed labelled property graph.**
   - Parallel edges are allowed, and nothing is predefined (schema-free).
   - Every graph is split across workers.
   - There is a vector index for semantic search.
2. **The four storage layers are not linked.** A graph built from text (`constructkg`) has **no
   temporal history** at all.
3. **The temporal store is a "growing snapshot graph":**
   - time = when an edge *arrived* (300 s / 5 M-edge windows), not when the fact happened;
   - edges never end;
   - only (source, destination) is stored, with no type or properties;
   - only Kafka feeds it, and it is off by default.
4. **The KG builder already extracts `when` and `where`**, but only as free text. The
   implementation has real bugs: a place stored as time, unbounded retries, duplicate edges on
   retry, and inconsistent de-duplication.
5. **"When did Alice work for Acme?" can't be answered reliably today.** Every layer misses
   something: extraction, storage, query and the RAG planner.
6. **Two routes fix it:**
   - **Route A:** dated "event edges" in the native store. Small, and demo-able soon.
   - **Route B:** a real temporal knowledge graph in the temporal store. Built from event-time
     snapshots (T1), the relationship type in the key (T2), edges that can end (T4), and the KG
     builder connected to the store (T5).
7. **Recommendation:** do Route A first, then Route B as the main research contribution. Keep
   normalised time **only** in the temporal store, and keep the raw time text in the native store
   as evidence.

---

## 1. Architecture: how JasmineGraph stores graphs

### 1.1 Ingestion commands and stores

```
 Ingestion command                        Store written                     Queried by
 ─────────────────                        ─────────────                     ──────────
 adgr / adgr-cust   (edge-list file)  ─▶  Static store                 ─▶  trian, pgrnk, idd, odd,
 adrdf              (RDF file)        ─▶  Static store                      egnt, train, predict

 adstrmk / adstrmkcsv (Kafka stream)  ─▶  Native store                 ─▶  cypher, sbs, graphrag
                                      └▶  Temporal store (if enabled)  ─▶  tmpq, tmprn, tmpsn,
                                                                            hisbfs, histrian(t),
                                                                            histpgr(t)
 adhdfs             (edge list, HDFS) ─▶  Native store

 constructkg / constructkgl (text+LLM) ─▶ Native store ─▶ Vector store  ─▶  sbs, graphrag
```

| Store | Data structure | Fed by | Queried by |
|---|---|---|---|
| **Static** (`src/localstore`, `src/centralstore`) | In-memory `map<long, unordered_set<long>>` per partition, plus `map<long, vector<string>>` for node attributes | `adgr`, `adgr-cust`, `adrdf` | Algorithms and GraphSAGE |
| **Native** (`src/nativestore`) | On-disk property graph | Kafka, HDFS, `constructkg` | Cypher, semantic search, GraphRAG |
| **Temporal** (`src/temporalstore`) | One Roaring bitmap per (source, destination) | Kafka only, when enabled | History commands |
| **Vector** (`src/vectorstore`) | FAISS `IndexFlatL2`, per partition | Native ingestion with embedding on | Semantic search, GraphRAG |

### 1.2 The native store on disk

Files are named `<datafolder>/g<graphId>_p<partitionId>_*`:

| File | Contents |
|---|---|
| `_nodes.db` | Fixed **140-byte** node blocks: ID, label (118 bytes), pointer to the first local edge, the first cross-partition edge, the property chain and the meta-property chain |
| `_relations.db` | Local relation blocks: source, destination, next/previous pointers for both endpoints, type (≤ 100 chars), property pointers |
| `_central_relations.db` | The same, for edges that cross partitions, plus partition IDs |
| `_properties.db`, `_edge_properties.db` | Linked lists of fixed **434-byte** property blocks (30-byte key + 400-byte value + pointer) |
| `_nodes.index.db`, `_edgeIndex.db` | Node ID → block index; edge index |

```
NodeBlock ──propRef──▶ PropertyLink(name) ──▶ PropertyLink(label) ──▶ …
    │
    └──edgeRef──▶ RelationBlock ──next──▶ RelationBlock ──▶ …
                      │
                      └──propertyAddress──▶ PropertyEdgeLink(type = worksFor) ──▶ …
```

### 1.3 The ingest JSON format

A Kafka JSON message (`adstrmk`) looks like this:

```json
{
  "source":      {"id": "17", "properties": {"label": "Person",       "name": "Tim Cook"}},
  "destination": {"id": "42", "properties": {"label": "Organization", "name": "Apple Inc."}},
  "properties":  {"type": "worksFor", "role": "CEO"}
}
```

- **IDs** must be numeric strings.
- **Property values** must be JSON strings; the store reads them with `get<std::string>()`.
- **The master adds routing fields:** `pid` (partition), `EdgeType` (`Local` or `Central`) and
  `graphId`, before sending the edge to its worker.
- **CSV mode** (`adstrmkcsv`) accepts `src,dst` lines and makes up placeholder properties: node
  `name` = `Node_<id>`, and edge properties `publication: "1"`, `title: "CSV"`
  (`normalizeKafkaPayloadToEdgeJson` in `StreamHandler.cpp`).

### 1.4 Partitioning

```
   Partition 0 (worker 1)          Partition 1 (worker 2)
   ┌───────────────────┐           ┌───────────────────┐
   │  1 ──▶ 2 ──▶ 3 ───┼── edge ──▶┼─▶ 4 ──▶ 5         │
   └───────────────────┘   cut     └───────────────────┘
     local edges            stored on both sides       local edges
```

- **Partitioners:** METIS for static uploads; Hash, FENNEL and LDG for streams. The KG pipeline
  uses **FENNEL** (`Pipeline.cpp:446`).
- **Two code paths for everything.** Each feature needs a local-edge path and an edge-cut path.
  The temporal store mirrors this with `localTemporalStores[p]` + one `centralTemporalStore`.

### 1.5 The Cypher subset

| Supported | Not supported |
|---|---|
| `MATCH` with labels and types, directed `->` or undirected `-` | Variable-length paths `*1..3` (parsed, but a TODO in `QueryPlanner.cpp`) |
| `WHERE` with `AND`, `OR`, `=`, `<>` | `<` / `>` on strings or dates |
| `<`, `>`, `<=`, `>=` against **numbers** | |
| `RETURN`, `ORDER BY`, `SKIP`, `LIMIT`, `DISTINCT`, aggregations, `UNION`, `CREATE` | |
| Inline property match `(m {id:6})` (in the tests) | |

**Numeric comparison detail:** when a property is compared with a number, the property string is
converted with `stoi` (`Helpers.cpp`, `evaluatePropertyLookup`).

- `r.year >= 2010` works.
- `r.date >= '2010-01-01'` always returns false: ordering is only implemented for arithmetic types.
- `YYYYMMDD` digits fit in a 32-bit int, and so do epoch seconds until 2038.

---

## 2. Graph concepts we clarified

### 2.1 Labelled property graph

```
Unlabelled:  (17) ──────────▶ (42)
Labelled:    (17 : Person) ──worksFor──▶ (42 : Organization)
```

- **Node label:** the category of a node.
- **Edge type:** the name of a relationship.
- **Properties:** extra key–value data on a node or an edge.

| Item | Rule | Source |
|---|---|---|
| Node label | **One per node**, max 117 chars, first write wins | `NodeBlock::addLabel` (`NodeBlock.cpp:55`) |
| Where the label comes from | The node's `label` property. In `constructkg`, the LLM's `subjectType`/`objectType` | `JasmineGraphIncrementalLocalStore.cpp` |
| Default label | The node ID | `NodeManager::addNode` |
| Edge type | One per edge, max 100 chars, from `properties.type` | `RelationBlock::MAX_TYPE_SIZE` |
| Property | Key ≤ 30 bytes, value ≤ 400 bytes, always a string, fixed 434-byte block | `PropertyLink.h`, `PropertyEdgeLink.h` |
| Property update | **Ignored** (a second write of the same key logs a warning; TODO) | `PropertyLink::insert` |
| Node ID | Numeric string (`std::stoul`) | `NodeManager::addNode` |

**Consequence:** something that is both a `Person` and an `Author` can only get one label. Put
the second category in a property, e.g. `role: Author`.

### 2.2 Schema-free: nothing is predefined

- **No predefined names.** Labels, edge types and property keys are not declared anywhere, and
  no code validates them. The "schema" is whatever names the data uses.
- **Exact, case-sensitive matching** in Cypher (`OperatorExecutor.cpp:394` for labels, `:747`
  for types). `Person` ≠ `person`.
- **Fixed limits** on sizes only (§2.1).
- **Keys with special meaning:**

  | Key | Effect |
  |---|---|
  | `label` (node property) | Becomes the node's label |
  | `type` (edge property) | Becomes the edge type; also embedded for semantic search |
  | `id` | Node ID (must be numeric). On cross-partition edges, edges with the same `id` are de-duplicated |
  | `pid` | Partition ID, set by the system and stored as a meta-property (`MetaPropertyLink.h:25`) |
  | `graphId` | Added by the stream handler to every streamed edge |
  | `isNode` | In worker-side ingest JSON, marks a node-only record |

- **schema.org is only a prompt instruction.** The KG prompt (`Prompt.h`) asks the LLM for
  schema.org predicates and general types (`Person` rather than `Actor`). Nothing checks this, so
  these become **three separate edge types**:

  ```
  Alice ──worksFor──▶ Acme
  Alice ──works_for─▶ Acme
  Alice ──employedBy▶ Acme
  ```

  This breaks Cypher (`[:worksFor]` misses two of them), splits temporal histories once T2
  exists, and adds noise to semantic search. **We need our own normalisation step** that maps
  predicates and types onto a fixed vocabulary.

- **Semantic search needs `id` and `name` on every node.** `SemanticBeamSearch.cpp` reads
  `nodeData["id"]` and logs `nodeData["name"]` unconditionally (~line 102). A seed node without
  `name` throws, which stops the seed loop and loses the remaining seeds. The code computes a
  `displayName` fallback but never uses it, so this looks like a bug. `constructkg` always sets
  both keys; Kafka graphs must too.

### 2.3 Directed edges

**Direction carries meaning in a knowledge graph:**

| Directed fact | With direction lost |
|---|---|
| Google → acquired → YouTube | Did YouTube acquire Google? |
| Apple → founder → Steve Jobs | Is Apple the founder of Steve Jobs? |
| Alice → parentOf → Bob | Who is the parent? |

**How JasmineGraph handles it:**
- Edges are always stored as source → destination.
- **The per-graph `is_directed` flag** (metadb, default false) changes only how Cypher matches:
  - `constructkg` sets it to `"TRUE"` (hardcoded in `JasmineGraphFrontEnd.cpp`);
  - `adstrmk` and `adhdfs` ask "Is this a directed graph (y/n)?";
  - on an undirected graph, Cypher returns every edge in both directions
    (`OperatorExecutor.cpp:535`).
- **On a directed graph,** `(a)-[r]-(b)` still ignores direction when needed.
- **Semantic search follows edges both ways,** but records `"direction": "right"` or `"left"` for
  each hop, so the LLM sees the true direction.

**Symmetric relations** (`marriedTo`, `siblingOf`, `collaboratesWith`, `competesWith`):

| Option | Problem |
|---|---|
| Store both A→B and B→A | Twice the edges, and **two temporal histories** that can drift apart |
| **Store once, in a fixed order** (e.g. lower node ID first), query with `-[r]-` | One fact, one history. The better choice |

**Inverse predicates:** one chunk may give `(Steve Jobs, founded, Apple)` and another
`(Apple, founder, Steve Jobs)`. That is one fact stored twice, pointing opposite ways. The
normalisation step should give each predicate one name and one direction.

### 2.4 Parallel edges (multigraph)

```
Steve Jobs ──founder──▶ Apple
Steve Jobs ──worksFor─▶ Apple      ← two edges between the same pair, same direction
```

- **Why they are allowed: by omission.** `NodeManager::addLocalRelation` has the duplicate check
  commented out, with a TODO: *"implement get edge support and return existing edge/relation if
  already exist"*. Every insert creates a new edge, so implementing the TODO later could quietly
  remove parallel edges.
- **Useful for us:**
  1. Several relations between one pair.
  2. The same fact over several periods. Native properties can't be updated, so extra edges are
     the only way to store a fact that started and stopped more than once:
     ```
     Steve Jobs ──worksFor {valid_from: 19760401, valid_to: 19850917}──▶ Apple
     Steve Jobs ──worksFor {valid_from: 19970916, valid_to: 20110824}──▶ Apple
     ```
- **Downsides:**
  - Accidental duplicates: the same fact from two chunks becomes two identical local edges,
    which inflates GraphRAG context, degree counts and PageRank.
  - The stores don't agree:

    | Store | Parallel edges |
    |---|---|
    | Native store, local edges | Kept |
    | Native store, cross-partition edges | Merged if they share `properties.id` (`addCentralEdge`) |
    | Static store | Merged (neighbours are a set) |
    | Temporal store | Merged: key is (source, destination), one shared lifespan |

### 2.5 Attributed graphs (for ML)

An attributed graph gives every node a fixed-length list of features (usually numbers), where
position *i* means the same thing for every node. Example: Cora, in
`tests/integration/env_init/data/cora`.

- **Graph:** 2,708 papers and 5,429 citations (`cora.cites`).
- **Attributes:** 1,433 word features per paper, `1` if the word appears (`cora.content`).
- **Class label:** the paper's topic.

```
cora.content  →  31336   0 0 1 0 0 ... 0 1 0   Neural_Networks
                 paper   1,433 word features    class label
```

| | Property graph | Attributed graph |
|---|---|---|
| Node data | Named key–value pairs | One feature vector |
| Per-node shape | Varies by node | Same for every node |
| Purpose | Querying and reading | Training models |

**In JasmineGraph:**
- `adgr-cust` takes an edge list plus an attribute file (text, JSON or XML).
- METIS writes each node's attribute row to its partition as `<graphId>_attributes_<part>`
  (`MetisPartitioner::writeTextAttributeFilesForPartitions`).
- GraphSAGE federated training (`train`) and link prediction (`predict`) use them.
- They live in the **static store**, so Cypher, semantic search and GraphRAG don't see them.

**Relevance to us:** not needed for the core RAG. Possibly for temporal link prediction later.

### 2.6 Vector index

**How a node gets a vector:** when the node is first stored, the values of its properties (all
except `id`) are joined into text and embedded with `nomic-embed-text` via Ollama, giving 768
numbers. The vector is stored in FAISS under the node ID.

```
Node 17 {label: Person, name: Tim Cook}  →  "Person\nTim Cook"  →  [0.12, -0.03, …]  (768)
```

Similar meanings give nearby vectors. So "Who runs Apple?" finds `Tim Cook` and `Apple Inc.`,
even though "runs" appears nowhere in the graph.

**Two indexes, both per partition and per graph:**

| Index | File | One vector per | Used for |
|---|---|---|---|
| Node index | `g<G>_p<P>_faiss.index` | **Node** | Choosing seed nodes |
| Edge-type index | `g<G>_p<P>_faiss_edge.index` | **Distinct edge type** (all `worksFor` edges share one vector) | Scoring which edges to follow |

`FaissIndex::getInstance` keeps one in-memory instance per file path. A 4-partition graph
therefore has 4 + 4 indexes.

**How semantic search (`sbs`, and `graphrag`) uses them:**

```
              master
     ┌──────────┼──────────┐
     ▼          ▼          ▼
  worker 1   worker 2   worker 3    each worker:
     │          │          │          1. embed the question
     │          │          │          2. top-5 seeds from ITS node index (skipping low similarity)
     │          │          │          3. per hop: follow local + cross-partition edges, score each
     │          │          │             path using the edge-TYPE vectors, keep the best beamWidth
     └──────────┼──────────┘
                ▼
   master merges all paths, sorts by score, keeps the top k  (SemanticBeamSearchExecutor.cpp:113-116)
                ▼
   Responder LLM writes the answer from the paths (edge properties included)
```

**Consequences:**
- "Top-5 seeds" is per partition: up to 5 × (number of partitions) seeds in total.
- Edge-type vectors are duplicated in every partition that has that type.
- Boundary nodes can be indexed in two partitions, because a cross-partition edge is stored on
  both sides and each side queues both endpoints for embedding.

**Gaps for a temporal GraphRAG:**
- **Edge properties are never embedded.** `when` and `where` are invisible to semantic matching.
- **A node is embedded once,** at first sight. Later properties don't update its vector.
- **Only KG uploads are embedded.** Plain Kafka graphs can't use `sbs`/`graphrag`.
- **Nothing in retrieval considers time.**

---

## 3. The temporal store in depth

### 3.1 Components

| Part | File | Job |
|---|---|---|
| `SnapshotManager` | `SnapshotManager.h` | Decides when a window closes (modes: `TIME_BASED`, `COUNT_BASED`, `HYBRID`) |
| `EdgeLifespanBitmap` | `EdgeLifespanBitmap.h` | One Roaring bitmap per edge: the snapshots in which it was seen |
| `TemporalStore` | `TemporalStore.h` | Map from `EdgeKey{sourceId, destId}` to its bitmap, behind one mutex |
| `TemporalStorePersistence` | `TemporalStorePersistence.h` | Writes closed windows to delta files; replays them for queries |
| `TemporalQueryExecutor` | `TemporalQueryExecutor.h` | `getEdgesAtSnapshot`, `trackEdgeEvolution`, `getEdgesInTimeRange`, `aggregateEdgeStats` |
| `PropertyIntervalDictionary` | `PropertyIntervalDictionary.h` | Property value intervals (implemented but unused, §3.9) |

### 3.2 The attendance-register idea

```
              snapshot 0   snapshot 1   snapshot 2
   A → B          ✓
   B → C          ✓
   A → C                       ✓
```

There is one row (bitmap) per edge and one column per time window. `A → B` is stored as the set
`{0}`. Roaring bitmaps are compact, and intersecting them is fast:
`countTrianglesAtSnapshot` counts common neighbours with a bitmap AND.

### 3.3 Worked example of ingestion

With defaults, a window closes after 300 s **or** 5,000,000 edges in a store, whichever comes
first. The check runs as each edge is processed.

```
10:00:00  snapshot 0 opens
10:00:01  A→B arrives          bitmap(A→B) = {0}
10:02:30  B→C arrives          bitmap(B→C) = {0}
10:05:00  300 s passed       → snapshot 0 closes:
                                 written to graph1_part0_snap0.delta, memory cleared
          snapshot 1 opens
10:06:10  A→B arrives again    bitmap(A→B) = {1}   (in memory)
10:07:00  A→C arrives          bitmap(A→C) = {1}
10:10:00  snapshot 1 closes  → graph1_part0_snap1.delta
```

**"Graph as of *S*"** replays every window from 0 to *S*:

```
graph as of snapshot 0 = { A→B, B→C }
graph as of snapshot 1 = { A→B, B→C, A→C }    ← snapshot 0's edges carry forward
```

An edge, once seen, is in every later snapshot. That is why it's a *growing* snapshot graph.

### 3.4 How an edge gets in

```
Kafka message
   │
   ▼  master: StreamHandler (consumer threads)
   ├─ 1. parse source/destination (JSON, or CSV in adstrmkcsv)
   ├─ 2. partition (hash / FENNEL / LDG)
   ├─ 3. temporal write (StreamHandler.cpp:935-960, under temporalMutex_):
   │        same partition → localTemporalStores[p].addEdge(src, dst, globalSnapshotId)
   │        different      → centralTemporalStore.addEdge(src, dst, globalSnapshotId)
   ├─ 4. threshold reached? → createGlobalSnapshot()  (StreamHandler.cpp:581):
   │        every store saves its window with the SAME ID, opens a new one, ID++
   └─ 5. batch the edge to its worker's native store
          (skipped if streaming.temporal.only = true)
```

At the end of a stream, `finalizeAllSnapshots()` (`StreamHandler.cpp:489`) saves the last
window.

### 3.5 Where it runs

- **On the master.** The Kafka relay path holds the temporal stores for **every** partition.
- **A newer worker-direct path exists** (`WorkerKafkaConsumer`, hash partitioning only). In it,
  each worker reads all messages, keeps the edges that touch its partitions, and maintains its own
  temporal stores. However, `StreamHandler::listenViaDirectWorkers` (`StreamHandler.cpp:1183`)
  is **never called**: the frontend always starts `listen_to_kafka_topic`
  (`JasmineGraphFrontEnd.cpp:4186`).
- **Memory** holds only the current window; closed windows are on disk.
- **Restart:** the stores reload from disk and continue at the highest snapshot ID + 1. A new
  graph deletes old snapshot files for its ID first.

### 3.6 Files and format

Location: `org.jasminegraph.server.instance.temporalsnapshotfolder` (default
`/var/tmp/jasminegraph-localstore/temporal_snapshots`).

| File | Contents |
|---|---|
| `graph{G}_part{P}_snap{S}.delta` | Edges seen in window *S* (magic `JGBDELTA`) |
| `graph{G}_part{P}_snapmeta.bin` | One record per snapshot: edge counts, **close time** (ns since epoch) |
| `graph{G}_part{P}_nodes.dict` | Node-ID string → small integer |
| `graph{G}_part{P}_bitmaps.ebm` | Older single-file format (still readable) |

- **The cross-partition store** is saved as partition *N*, where *N* is the number of partitions.
- **Delta records** are `sourceIndex, destIndex` (dictionary-encoded), followed by the bitmap.
- **Space-saving flag:** if every edge in the window belongs only to that window's snapshot, the
  file sets `FLAG_DELTA_SINGLE_SNAPSHOT` and omits the bitmaps.

### 3.7 Commands

| Command | Asks for | Returns |
|---|---|---|
| `tmpsn` | Graph ID | All snapshots, with edge counts and creation times |
| `tmpq` | Graph ID, snapshot ID | Edges at that snapshot (first 10 shown) |
| `tmprn` | Graph ID, start and end snapshot | Edges across the range |
| `hisbfs` | Graph, snapshot, source node, max depth | BFS on the graph as of *S* |
| `histrian` (`htria`, `hstria`) | Graph, snapshot | Triangle count as of *S* |
| `histriat` | Graph, timestamp (`YYYY-MM-DD HH:MM:SS` or Unix epoch) | Triangle count at the nearest snapshot by close time |
| `histpgr` / `histpgrt` | Graph, snapshot / timestamp | PageRank as of *S* |

`tmpsn` and the history commands collect snapshot metadata from the master **and every worker**
(`loadTemporalSnapshotSummariesForGraph`, `JasmineGraphFrontEnd.cpp:572`).

### 3.8 Configuration

```properties
org.jasminegraph.temporal.enabled=false                  # off by default
org.jasminegraph.temporal.shared.time.seconds=300        # window length
org.jasminegraph.temporal.shared.edge.count=5000000      # window size
org.jasminegraph.server.streaming.localstore.queue.max=100000
org.jasminegraph.server.streaming.temporal.only=false    # true = temporal store only, skip native
```

### 3.9 Existing but unused pieces

| Piece | Status |
|---|---|
| `TemporalStore::removeEdge` | Exists, never called. It would also be ineffective: it clears a bit in the *current* window, while the edge's original bit is on disk |
| `PropertyIntervalDictionary` + `updateNodeProperty`/`updateEdgeProperty` | Implemented, with O(log n) lookup and automatic interval closing. Never called during ingestion and **not persisted** (the file-format comment describes a property section, but no code writes it) |
| `TemporalQueryExecutor::trackEdgeEvolution` | Exists (`TemporalQueryExecutor.h:164`); no command calls it, and it takes no type |
| Worker-direct Kafka path | Implemented, never started (§3.5) |

### 3.10 Limitations

| Limitation | Example of the effect |
|---|---|
| **Time = arrival time.** Timestamps in the data are ignored | 20 years of news loaded in one hour becomes about 12 snapshots of minutes |
| **Grow-only:** the query rule is "any bit 0..*S*" (`intersectsRange(0, S)`) | "Alice left Acme in 2018" can't be represented |
| **Key = (source, destination) only:** no type, label or properties | `founder` and `worksFor` between the same pair share one row; `when`/`where` are lost |
| **Only Kafka feeds it; disabled by default** | `constructkg` and `adhdfs` graphs have no history |

### 3.11 Gotchas

- **"Exists at *S*" has two meanings.** In memory, `edgeExistsAtSnapshot` checks the exact bit
  ("arrived in *S*"). On disk, replay means "arrived at or before *S*".
- **`tmpq` and `tmprn` read only partition 0's file** (`temporal_query_command` in
  `JasmineGraphFrontEnd.cpp`). Edges in other partitions and cross-partition edges are missed.
- **Snapshot IDs are global** across partitions in the master path.

---

## 4. Review: `when` and `where` in the KG builder

### 4.1 The path a tuple takes

```
text chunk
   │  Pipeline (on a designated worker) sends chunks to the LLM-runner workers
   ▼
LLM (Ollama / vLLM), streamed
   │  OllamaTupleStreamer::StreamCallback tracks [ ] depth, and parses each complete tuple:
   │     [subject, predicate, object, subjectType, objectType, when?, where?]
   ▼
formatted edge JSON  →  tupleBuffer
   │  a consumer thread sends each tuple back to the pipeline WHILE the LLM is still streaming
   ▼
Pipeline::processTupleAndSaveInPartition
   │  entity resolution (names → numeric IDs), FENNEL partitioning
   ▼
worker native store: addLocalEdge (local) / addCentralEdge (cross-partition, de-duplicated by ID)
```

The formatted edge built by the streamer (`OllamaTupleStreamer.cpp:111-150`):

```json
{
  "source":      {"id": "<canonical subject>", "properties": {"id": "…", "label": "Person", "name": "Annette Bening"}},
  "destination": {"id": "<canonical object>",  "properties": {"id": "…", "label": "FictionalCharacter", "name": "Lady Macbeth"}},
  "properties":  {"id": "<canonical subject_predicate_object>", "type": "actor",
                  "when": "1984", "where": "American Conservatory Theatre"}
}
```

### 4.2 What works

1. The prompt asks for 7-field tuples; `Conts.cpp:118-120` defines sizes 5, 6 (with `when`) and
   7 (with `when` + `where`).
2. The streamers copy fields 6 and 7 into `properties.when`/`where`.
3. The pipeline passes them through, and the worker stores them as ordinary edge properties.
4. Semantic search copies every edge property into its paths, so the answering LLM sees
   `when: 1984`. Cypher returns them with `r`.

### 4.3 Problems

| # | Problem | Effect | Location |
|---|---|---|---|
| 1 | Fields are read **by position**: 6 fields always means "`when` only". The prompt forbids empty strings, so the LLM can't skip `when` | A place with no time is stored as `when: "Cupertino"`. Tuples with 8+ fields lose both silently | `OllamaTupleStreamer.cpp:143-150`, `Prompt.h` |
| 2 | A non-string field (e.g. unquoted `1984`) makes `get<std::string>()` throw, and the whole chunk is retried. The loop condition `\|\| !ctx.isSuccess` ignores `maxRetries` | That chunk can be retried forever | `OllamaTupleStreamer.cpp:275` |
| 3 | The consumer thread has already sent the earlier tuples; `tupleBuffer.clear()` can't take them back | Each retry **duplicates edges** | `JasmineGraphInstanceService.cpp` ~4560-4633 |
| 4 | Edge ID = `canonicalize(subject_predicate_object)` ignores time | Same fact, different time: local copies are kept, cross-partition copies are **dropped**, depending on partitioning | `OllamaTupleStreamer.cpp:123`, `InstanceStreamHandler.cpp:265` |
| 5 | `when` is raw text ("1984", "October 20, 1964", "currently") | Not normalised, indexed, embedded or in the temporal store; Cypher can't range-filter it | — |
| 6 | The request holds only the prompt and the chunk text | Relative dates ("last year") can't be resolved | `streamChunk` |
| 7 | `where` is a string, not a node | Can't traverse to "everything that happened in San Francisco" | Design |
| 8 | The worked example's output array is never closed with `]` | Bad example for a strict-JSON task | `Prompt.h:44-45` |
| 9 | No tests cover `when`/`where` | Regressions go unnoticed | `tests/` |
| 10 | `strcpy` into fixed 400-byte buffers, with no length check | A very long LLM value overflows the buffer (affects every property) | `JasmineGraphIncrementalLocalStore.cpp` |

How often an LLM triggers rows 1 and 2 was not measured. The vLLM streamer's retry loop was not
checked **(to verify)**.

### 4.4 Fix plan

| Order | Fix | Size |
|---|---|---|
| 1 | Always 7 fields, allow `""`, accept numbers (`is_string() ? get<string>() : dump()`), close the prompt array | ~20–30 lines |
| 2 | Cap the retry loop at `maxRetries`; release a chunk's tuples only after the chunk succeeds | ~20–40 lines |
| 3 | Prompt outputs normalised dates; pass the document date; split into start/end | Route A, §6 |
| 4 | Decide what the edge ID means for a fact at a new time (new edge, or same fact) | Design decision |

**Test data:** `tests/integration/graphRAG/KG/gold_test/12/12.txt` already has good temporal
sentences ("born October 20, 1964", "held on November 4, 2014").

---

## 5. Improvement options (temporal)

### 5.0 Overview

| ID | Option | Code | Size | Temporal value |
|---|---|---|---|---|
| **T0** | Time as numeric edge properties | Prompt + streamers | 20–40 | Medium |
| **T0b** | Property update in the native store | `PropertyLink.cpp`, `PropertyEdgeLink.cpp` | 30–60 | Low on its own |
| **T1** | Event-time snapshots | `SnapshotManager`, `StreamHandler`, persistence, config | 100–150 | Very high |
| **T2** | Type in the temporal key | `EdgeKey`, persistence, `StreamHandler` | 80–150 | High |
| **T3** | Property history | `StreamHandler`, persistence | 120–200 | Medium–high |
| **T4** | Let edges end | `TemporalStore`, replay, input format | 150–250 | Very high |
| **T5** | Connect the KG builder | `Pipeline.cpp` (+ shared helper) | 120–250 | Highest |

### 5.1 T0 and T0b: time as numeric properties

```
Tim Cook ──worksFor {valid_from: 20110824, valid_to: 99991231}──▶ Apple
```

```cypher
MATCH (p:Person)-[r:worksFor]->(o:Organization)
WHERE r.valid_from <= 20150101 AND r.valid_to > 20150101
RETURN p.name, o.name
```

- **Works today with Cypher,** because digit strings are compared numerically. Filtering on a
  *relationship* property is untested **(to verify)**.
- **Limits:**
  - full scans, no time index, no snapshot analytics;
  - `valid_to` must be known at insert time, because properties can't be updated.
- **T0b** implements the property-update TODO, so `valid_to` can be closed later. The old value
  is lost and the native store keeps no history.

### 5.2 T1: event-time snapshots ("use the data's own timestamps")

**Two clocks per edge:**

| Clock | Meaning | Example: "Tim Cook became Apple's CEO" |
|---|---|---|
| Arrival time (*processing time*) | When the edge reached JasmineGraph | 2026-12-08 10:01:07 |
| Event time (*data time*, *valid time*) | When the fact happened | 2011-08-24 |

**Example.** Six facts from old articles arrive in 2 minutes, out of date order:

```
arrives   fact                              event year
10:00:05  Apple acquires Beats              2014
10:00:20  Steve Jobs founds Apple           1976
10:00:41  Tim Cook becomes CEO              2011
10:01:02  Apple acquires NeXT               1997
10:01:30  Steve Jobs works for Apple        1976
10:01:55  Tim Cook joins Apple              1998
```

**Today:** all six fall in snapshot 0, because 2 minutes is less than 300 s. "What did Apple look
like in 2000?" can't be answered: snapshot 0 already contains the 2011 and 2014 facts.
`histriat 2000-01-01` picks the snapshot whose close time is nearest, which is snapshot 0. Even
one-edge windows wouldn't help, because the order would still be arrival order.

**With event time** (`snapshotId = year − 1970`):

```
snapshot  6 (1976) = { founds, works for }
snapshot 27 (1997) = { acquires NeXT }
snapshot 28 (1998) = { Tim Cook joins }
snapshot 41 (2011) = { Tim Cook CEO }
snapshot 44 (2014) = { acquires Beats }

graph as of 2000 (snapshot 30) = { founds, works for, NeXT, Tim Cook joins }   ✓
```

| | Arrival time (today) | Event time (proposed) |
|---|---|---|
| Snapshot ID from | A counter ticking every 300 s / 5 M edges | `(t − t0) / bucket size` from the edge's timestamp |
| A snapshot means | "Arrived in this window" | "Happened in this day / month / year" |
| Needs a timestamp | No | Yes, plus a rule for missing ones |
| Out-of-order data | Recorded at the wrong time | Lands in the right bucket |
| Replaying history | Years squeezed into minutes | Real dates kept |
| Number of snapshots | Depends on ingest speed | Time span ÷ bucket size |
| `histriat 2000-01-01` | Nearest close time (today's clock) | The bucket containing that date |
| Good for | Monitoring a live feed | "What was true in 2000?" |

**One mechanism does two jobs today; event time separates them:**

```
TODAY        SnapshotManager tick ──► (1) snapshot ID      + (2) when to flush to disk
EVENT TIME   edge timestamp       ──► (1) snapshot ID
             SnapshotManager tick ──►                        (2) when to flush to disk
```

**Code sketch** (`StreamHandler.cpp:946`):

```cpp
uint32_t snap = eventTimeMode
    ? (parseTime(prop["timestamp"]) - t0) / bucketSeconds   // e.g. 86400 for daily
    : globalSnapshotId;
localTemporalStores[part_s]->addEdge(sId, dId, snap);
```

**What is already fine:**
- `TemporalStore::addEdge` accepts any ID.
- Delta files already write full bitmaps when a window mixes snapshots
  (`appendBitmapDeltaWindow`, `TemporalStorePersistence.h:729-743`).

**What must change:**

| Where | Change |
|---|---|
| `StreamHandler.cpp` (both `addEdge` calls) | Compute the ID from the timestamp |
| `forEachActiveBitmapEdgeAtSnapshot` | It selects delta files **by file name** (`snap{N}` with N ≤ *S*, ~line 858). In event mode N is a flush counter, not a date, so it must read all files and rely on the bits |
| `_snapmeta.bin` | Store the bucket start date, not the close time, so `histriat`/`histpgrt`/`tmpsn` show real dates |
| Config | A mode switch (arrival / event), `t0`, the bucket size, and a rule for missing timestamps |

**Trade-offs:**
- needs clean timestamps;
- the bucket size fixes the resolution;
- history queries read every delta file;
- arrival time is lost unless both are kept (bitemporal);
- live monitoring loses the idea of a "current snapshot". Keeping both modes behind a config
  switch avoids that.

### 5.3 T2: relationship type in the temporal key

Today `EdgeKey { sourceId, destId }`; proposed `EdgeKey { sourceId, type, destId }`.

```
Today: key = (Alice, Acme)
                     2010 … 2015 … 2018 2019 2020 2021
(Alice, Acme)          ✓  …   ✓  …   ✓    ✓    ✓    ✓     ← everything merged

Proposed: key = (Alice, type, Acme)
                         2010 … 2015 … 2018 2019 2020 2021
(Alice, worksFor, Acme)    ✓  …   ✓  …   ✓
(Alice, investsIn, Acme)          ✓  …   ✓    ✓    ✓    ✓
(Alice, sues, Acme)                                ✓
```

**Why it matters:**
1. "When did Alice work for Acme?" needs a separate `worksFor` history.
2. Once edges can end (T4), ending `worksFor` would otherwise also end `investsIn`.
3. The native store keeps parallel typed edges, and the temporal store should agree.

**Code changes:**

| Where | Change |
|---|---|
| `EdgeKey` (`TemporalStore.h`) | `type` field, comparison, hash, `toString` (`"Alice-[worksFor]->Acme"`) |
| `addEdge`, `removeEdge`, `edgeExistsAtSnapshot`, `updateEdgeProperty` | A `type` parameter, defaulting to `""` so untyped graphs behave as today |
| `StreamHandler.cpp` | Pass `prop["type"]` |
| Delta files | Add a `typeIndex` from a small type dictionary; version bump; read old files as `""` |
| History algorithms | No change for correctness: BFS and PageRank already merge pairs (`HistoryBFS.cpp:156`, `HistoryPageRank.cpp:304`), and triangle counting uses neighbour sets. Optional new feature: filter by type |
| `tmpq` / `tmprn` | Show the type |

**Trade-offs:**
- more bitmaps (usually only a little more, since most pairs have one relation);
- type names must be normalised;
- the file format changes.

### 5.4 T3: property history

```
Apple.ceo = Steve Jobs (1997–2011)  →  Apple.ceo = Tim Cook (2011 → now)
```

- **What:** call `updateNodeProperty`/`updateEdgeProperty` during ingestion, persist the
  dictionaries, and add a query command.
- **Trade-offs:** the dictionaries live in RAM and must be flushed like the bitmaps. Only
  meaningful after T1.

### 5.5 T4: let edges end

```
Alice ──worksFor──▶ Acme      joined 2010, left 2018, rejoined 2020

graph as of 2015 → worksFor ✓      today ✓
graph as of 2019 → (none)  ✓      today ✗ (still shows worksFor)
graph as of 2021 → worksFor ✓      today ✓
```

**Why it can't happen today:**
1. No input can say "end": neither Kafka nor KG tuples have an operation field.
2. `removeEdge` would clear the current window's bit, but the 2010 bit is already in an older
   delta file.
3. The replay rule "any bit ≤ *S*" ignores endings.

**Design: two bitmaps per fact**

```
                                 2010 … 2017 2018 2019 2020 2021
(Alice, worksFor, Acme) added      ✓                     ✓
(Alice, worksFor, Acme) ended                    ✓
alive?                             ✓  …   ✓    ✗    ✗    ✓    ✓
```

- **Rule:** alive at *S* if the latest *added* bit ≤ *S* is later than the latest *ended* bit ≤
  *S*. An end at 2018 means "not alive from 2018 on", i.e. `[start, end)`.
- **Append-only:** an ending is just another delta record.
- **Order-independent:** late or early arrival doesn't matter.
- **Cheap:** "last bit ≤ *S*" is CRoaring `rank` + `select`.
- **Rejected alternative:** re-setting an edge's bit in every snapshot while it is alive. Every
  rotation would rewrite all live edges, which defeats the delta design.

**Changes:**

| Where | Change |
|---|---|
| Input | `"op": "add" \| "end"` in Kafka JSON; `event: end` in KG tuples |
| `TemporalStore.h` | `endedBitmaps_` + `endEdge(src, type, dst, snapshot)` |
| Delta files | Mark records as add or end; version bump |
| `forEachActiveBitmapEdgeAtSnapshot` | New rule (it is the single function behind `hisbfs`, `histrian`, `histpgr`) |
| `tmpq`, `tmprn`, `edgeExistsAtSnapshot` | Same rule |
| `StreamHandler.cpp` | Route end events to the same store as the start |

**Depends on:** T2 (otherwise ending one relation ends them all) and T1 (otherwise the end is
stamped with arrival time).

**Policies to decide:**

| Situation | Choice |
|---|---|
| End with no known start | Assume alive from the beginning, or keep an "end-only" fact |
| Start and end in the same snapshot | Count as alive in that snapshot, or store as a point event |
| Two starts with no end between | Treat the second as a duplicate mention |

**To check:** hash partitioning sends an end to the same store as its start. FENNEL/LDG must
remember vertex placement **(to verify)**.

### 5.6 T5: connect the KG builder to the temporal store

**The hook:** `Pipeline::processTupleAndSaveInPartition` (`Pipeline.cpp:442`), one thread per
partition, right after partitioning (~line 570). It mirrors `StreamHandler.cpp:935-960`.

```
LLM tuple
   ▼  Pipeline::processTupleAndSaveInPartition   (runs on the designated worker)
   ├─ 1. entity resolution: "Alice" → node ID 17   (nodeIndex, entityResolutionMutex)
   ├─ 2. FENNEL partitioner: part_s, part_d
   ├─ 3. NEW temporal write:
   │        same partition → localTemporal[part_s].record(17, "worksFor", 42, snapshot)
   │        different      → centralTemporal.record(17, "worksFor", 42, snapshot)
   └─ 4. partitions.addLocalEdge / addEdgeCut → native store   (existing)
```

**Reuse, don't copy.** About 250 lines in `StreamHandler` already handle the temporal side:
setup (constructor, 341–460), restore, rotation (`createGlobalSnapshot`) and the final save
(`finalizeAllSnapshots`). Move them into a shared helper:

```cpp
class TemporalIngestor {
 public:
    TemporalIngestor(int graphId, int numPartitions /*, thresholds, mode */);  // create + restore
    void record(const std::string& src, const std::string& type, const std::string& dst,
                int partS, int partD, uint32_t snapshotId, const std::string& event);
    void finalize();   // flush the last window + write snapshot metadata
};
```

This is a refactor, so it needs maintainer approval (`CLAUDE.md`). The fallback is copying the
pattern into `Pipeline`.

**The hook code:**

```cpp
if (temporal) {
    uint32_t snap = temporal->snapshotFor(edge);       // from edge["date"], or arrival time
    temporal->record(source["id"], edge.value("type", ""), destination["id"],
                     sourceIndex, destIndex, snap, edge.value("event", "start"));
}
```

- **Use resolved numeric IDs.** They are the same as the native store's, so results can be
  joined back to names.
- **Call `finalize()`** after the tuple threads join (~line 612) and on a stop request.
- **Where the files go:** the pipeline runs on a designated worker
  (`JasmineGraphInstanceService.cpp:4172`, `:4451`), so its files land in that worker's folder.
  `tmpsn` and the history commands collect from workers, so they should find them; `tmpq` and
  `tmprn` will not.

**What it records depends on what is already built:**

| Built | The KG's temporal history records |
|---|---|
| T5 only | When the system **extracted** each fact (provenance) |
| + dates in tuples + T1 | When facts **happened** |
| + T2 | A separate history per relationship type |
| + T4 | Facts that **end** |

**Gotchas:**
- **Thread safety:** serialise rotation, as `StreamHandler` does with `temporalMutex_` and
  `snapshotMutex_`.
- **Repeated mentions are harmless:** they set the same bit again.
- **Undated facts** need a rule.
- **Partition consistency:** FENNEL must keep a vertex in the same partition **(to verify)**.
- **Resumed construction:** `nodeIndex` (held in memory) must be rebuilt identically, or a
  resumed run gives "Alice" a new ID and splits her history **(to verify)**.

### 5.7 Not recommended for now

| Option | Why not |
|---|---|
| Continuous-time edge streams | Needs a per-edge timestamp index and a new format; T0 + T1 with a small bucket covers most needs |
| Bitemporal (valid + transaction time) | Needs T1 *and* arrival snapshots; storage doubles |
| Native hyperedges | New block type in the native store, Cypher and partitioners; use event nodes |
| Multiple labels per node | Changes the fixed 140-byte node block; little temporal value |
| Weighted algorithms | Weights can already be stored as properties; no temporal value |

**Event nodes** (no code needed) cover n-ary facts:

```
(Tim Cook) ──holds──▶ (Role #1 {title: CEO, valid_from: 20110824}) ──at──▶ (Apple)
```

---

## 6. Worked question: "When did Alice work for Acme?"

### 6.1 Why it fails today

| Layer | What happens | Problem |
|---|---|---|
| Extraction | "Joined in 2010" → `(Alice, worksFor, Acme, when: "2010")`. "Left in 2018" (often another article) → an unrelated predicate | One free-text time, no start/end link, no document date |
| Native store | Stores the edge with `when` text | Can't add an end later; cross-partition repeats dropped |
| Temporal store | Receives nothing from `constructkg` | Untyped, arrival time, grow-only |
| Query | — | No lifespan command; `trackEdgeEvolution` unexposed and untyped |
| GraphRAG | The planner emits only semantic-search objectives (`Planner.cpp:50`: "DO NOT … Generate Cypher") with fields `id`, `query`, `search_type` | Answers only if retrieval happens to find the edge |

At best, today returns the start text `"2010"` from the native store, never "2010 to 2018".

### 6.2 What a correct answer needs

```
1. extract   start AND end, as real dates, linked to (Alice, worksFor, Acme)
2. store     both dates against that fact
3. read      lifespan of (Alice, worksFor, Acme)  →  [2010, 2018)
4. ask       GraphRAG turns the question into step 3 and phrases the answer
```

### 6.3 Route A: event edges in the native store

```
Alice ──worksFor {event: start, date: 20100000}──▶ Acme
Alice ──worksFor {event: end,   date: 20180000}──▶ Acme
```

Dates are digits (`00` for an unknown month or day), so they sort and compare numerically.

| Step | Change | Size |
|---|---|---|
| A1 Prompt | Output `[s, p, o, sType, oType, event, date, where]`, with `""` allowed. Map "left / resigned / was fired from" to `worksFor` + `end`. Pass the document date | ~20–30 |
| A2 Streamers | New layout, accept numbers, `event`/`date` in properties **and in the edge ID**; fix the retry bugs | ~30–60 |
| A3 Query | Cypher (below), then pair start/end rows by date | 0 |
| A4 GraphRAG | Make it reliable: a time field in the plan, or a lifespan executor | ~50–150 |

```cypher
MATCH (a)-[r:worksFor]->(b) WHERE a.name = 'Alice' AND b.name = 'Acme' RETURN r
```

```
rows: start 20100000 · end 20180000 · start 20200000      →  2010–2018, 2020–now
```

**Limits:** full scans, no "graph as of" analytics, and the pairing logic lives in the
application or the LLM.

### 6.4 Route B: the full temporal store

```
key (Alice, worksFor, Acme)
   added bits: {2010, 2020}      ended bits: {2018}
   lifespan = each "added" up to the next "ended"  →  [2010, 2018), [2020, now)
```

| Step | Item | Change |
|---|---|---|
| B1 | T5 | Feed KG facts into the temporal store |
| B2 | T1 | Snapshot = bucket of `date` |
| B3 | T2 | Typed key |
| B4 | T4 | "Ended" bitmap |
| B5 | new | Lifespan command, e.g. `tmplife <graph> <src> <type> <dst>`, reading delta files |
| B6 | new | Planner and executor call it for "when" questions |

That is roughly **500–850 lines across 5–6 PRs**. It gives indexed per-fact lifespans, "graph as
of date" BFS, PageRank and triangles, and consistent results across partitions.

### 6.5 Recommendation and prerequisite

- **Route A first.** Steps A1–A2 are needed for Route B anyway.
- **Route B** as the main contribution.
- **Prerequisite for both: entity resolution.** "Alice Smith" and "A. Smith" must be one node,
  or the end event attaches to a different fact and the interval never closes.

---

## 7. Redundancy: time in both stores?

**The two stores don't hold the same thing:**

| | Native `when` | Temporal bitmaps |
|---|---|---|
| Value | Raw text: `"early 2000s"` | Normalised and bucketed: bit 2004 |
| Granularity | Per **mention** | Per **fact** |
| Detail | Exact source wording, plus `where` | Loses detail below the bucket size |
| Use | Evidence the answer can quote | Timelines, time travel, analytics |
| Cost | A fixed 434-byte block per property, even for `"1984"` | A few bytes per fact |

**Duplication already exists:** the Kafka path writes every edge to both stores, and
`streaming.temporal.only=true` exists to skip the native copy when RAM is tight. Keeping data
in two shapes for different queries is normal; a database index is also a copy.

**The real risk is the copies disagreeing:**
- dropped cross-partition duplicates;
- `"early 2000s"` failing to normalise;
- two parsers producing two answers.

**Options:**

| Option | How | Pros | Cons |
|---|---|---|---|
| 1. Time only in the native store | Route A only | Simple; Cypher works today | Full scans; no time travel |
| **2. Normalised time only in the temporal store** | Native keeps the fact + raw text + source; the temporal store is the only holder of dates | One source of truth | Time questions touch both stores; semantic search needs a lifespan lookup |
| 3. Both, with clear roles | The temporal store owns time; the native store holds a copy written by the same function | Fast reads anywhere | Copies can drift |

**Decision: option 2.**

```
question ─▶ semantic search over the native store ─▶ paths (facts + raw when/where text)
                                                        │
                                                        ▼  for each edge in the paths
                                         temporal store: lifespan of (src, type, dst)
                                                        │
                                                        ▼
                                  Responder LLM: facts + lifespans + quoted evidence
```

Route A's digit dates in the native store are a **temporary step** until Route B exists. If only
Route A is ever built, option 1 is the single source of truth.

---

## 8. Recommended plan

### 8.1 Build order

```
fix when/where extraction ─▶ Route A (event edges + Cypher) ─▶ T2 + T1 ─▶ T5 ─▶ T4 (+ T3) ─▶ time-aware GraphRAG
   (§4.4, steps 1–3)            first temporal demo                                               (plan time field +
                                                                                                   lifespan lookup)
```

1. **Fix `when`/`where` extraction:** bugs 1–3, date normalisation, the document date.
2. **Route A:** a first end-to-end temporal demo.
3. **T2 + T1:** typed key and event-time snapshots.
4. **T5:** connect the KG builder.
5. **T4 (+ T3):** facts that end, and attribute history.
6. **GraphRAG:** a time field in the plan, and a lifespan lookup during retrieval.

### 8.2 Choosing a use case

| Data shape | Example domains | Fits today? | Needs |
|---|---|---|---|
| Things only get added | Citations, co-authorship, web links, follower graphs | Yes | T1 to replay history |
| Dated facts from text | News timelines, company histories, research literature, policy documents | Partly | Route A → T1, T2, T5 |
| Facts that start and stop | Employment, ownership, board membership, drug approvals, supply contracts | No | T4 (+ T3) |
| Changing attribute values | Prices, job titles, status, risk scores | No | T3 |
| High-rate timestamped interactions | Payments, network traffic, chat | Poor fit | Not recommended |

---

## 9. Issues found in the code (for maintainers)

| Issue | Location | Kind |
|---|---|---|
| Unbounded KG retry loop | `OllamaTupleStreamer.cpp:275` | Bug |
| Duplicate tuples sent on retry | `JasmineGraphInstanceService.cpp` (KG consumer thread) | Bug |
| A place with no time is stored as `when` | `OllamaTupleStreamer.cpp:143-150` | Bug |
| Seed loop aborts if a node has no `name` | `SemanticBeamSearch.cpp` ~102 | Bug |
| Same fact at different times: dropped across partitions, kept locally | `OllamaTupleStreamer.cpp:123`, `addCentralEdge` | Inconsistency |
| Prompt example array not closed | `Prompt.h:44-45` | Defect |
| Unchecked `strcpy` into 400-byte buffers | `JasmineGraphIncrementalLocalStore.cpp` | Memory safety |
| `tmpq`/`tmprn` read partition 0 only | `JasmineGraphFrontEnd.cpp` (`temporal_query_command`) | Limitation |
| Two meanings of "exists at snapshot" | `TemporalStore.h` vs `TemporalStorePersistence.h` | Inconsistency |
| `listenViaDirectWorkers` never called | `StreamHandler.cpp:1183` | Dead code |
| `removeEdge` never called, and ineffective after rotation | `TemporalStore.h` | Unused code |
| Property history never called or persisted | `PropertyIntervalDictionary.h` | Unused code |
| `trackEdgeEvolution` unexposed | `TemporalQueryExecutor.h:164` | Unused code |
| Property updates ignored | `PropertyLink::insert` | Limitation (TODO) |
| Duplicate-edge check commented out | `NodeManager::addLocalRelation` | Limitation (TODO) |
| Cypher variable-length paths not planned | `QueryPlanner.cpp` (`RANGE`) | Limitation (TODO) |

---

## 10. Open decisions and things to verify

**Team decisions:**
- **Time granularity:** the bucket size (day / month / year) and `t0`.
- **Missing-time policies:** undated facts; an end with no start; a start and end in the same
  bucket; repeated starts.
- **Vocabulary:** a fixed list of predicates and types; one direction per inverse predicate; a
  fixed order for symmetric relations.
- **Edge-ID meaning:** whether a fact at a new time is a new edge or the same fact.
- **Arrival time:** keep it alongside event time (bitemporal) or not. Probably not needed.
- **Refactor approval:** whether maintainers accept the shared `TemporalIngestor` refactor.
- **Use case:** pick it with §8.2.

**To verify:**
- Cypher filtering on a *relationship* property (`r.valid_from`); untested.
- The vLLM streamer's retry loop.
- FENNEL/LDG vertex placement for end events.
- `nodeIndex` consistency when KG construction resumes.
- How often LLMs output unquoted years or place-only tuples.

**Pending (offered, not done):**
- Update T1 in `graph-structures.md` with the replay-filter finding (§5.2).
- Add a "modelling notes" section to `graph-structures.md`: schema-free, the `name` requirement,
  direction conventions.
- Fix `when`/`where` bugs 1–2 (~20–30 lines; needs maintainer review).

---

## Appendix A: Glossary

| Term | Meaning |
|---|---|
| **Arrival time / processing time** | When an edge reached JasmineGraph. Today's snapshot clock |
| **Event time / valid time** | When the fact described by an edge was true or happened |
| **Bitemporal** | Keeping both clocks |
| **Snapshot / window** | A numbered time slice. Today: 300 s or 5 M edges of arrivals |
| **Delta file** | `graph{G}_part{P}_snap{S}.delta`: the edges of one closed window |
| **Roaring bitmap** | A compressed set of integers (snapshot IDs), with fast AND/OR |
| **Lifespan** | The snapshots (or intervals) in which a fact is alive |
| **Local edge / edge cut** | An edge inside one partition / between two partitions |
| **Central store** | Where edge cuts are kept (static path); `_central_relations.db` (native path) |
| **LPG** | Labelled property graph: labelled nodes, typed edges, key–value properties |
| **Multigraph** | A graph that allows parallel edges |
| **Attributed graph** | A graph whose nodes carry fixed-length feature vectors |
| **Embedding** | A vector (768 numbers here) representing the meaning of text |
| **FAISS** | The vector-search library used (`IndexFlatL2`, exact search) |
| **SBS** | Semantic Beam Search: vector seeds + beam search over edges |
| **GraphRAG agent** | Planner (question → plan) → executor (SBS) → Responder (paths → answer) |
| **Entity resolution** | Mapping different names for the same thing to one node |
| **Event node (reification)** | Turning an n-ary fact into a node with edges to its participants |
| **Route A / Route B** | Event edges in the native store / the full temporal store (§6) |

## Appendix B: Command reference (relevant commands)

| Command | Purpose |
|---|---|
| `adgr`, `adgr-cust`, `adrdf` | Upload an edge list / edge list + attributes / RDF (static store) |
| `adstrmk`, `adstrmkcsv` | Stream from Kafka, JSON / CSV (native store, plus temporal if enabled) |
| `adhdfs` | Stream an edge list from HDFS (native store) |
| `constructkg`, `constructkgl` | Build a KG from text on HDFS / local files with an LLM |
| `cypher` | Run a Cypher query on the native store |
| `sbs` | Semantic beam search |
| `graphrag` | GraphRAG agent (plan → SBS → answer) |
| `tmpsn`, `tmpq`, `tmprn` | Snapshot list / edges at a snapshot / edges in a range |
| `hisbfs` | BFS as of a snapshot |
| `histrian` (`htria`, `hstria`), `histriat` | Triangles as of a snapshot / a timestamp |
| `histpgr`, `histpgrt` | PageRank as of a snapshot / a timestamp |
| `trian`, `strian`, `pgrnk`, `idd`, `odd`, `egnt`, `vcnt`, `ecnt` | Static and streaming algorithms, counts |
| `train`, `predict` | GraphSAGE training, link prediction |

## Appendix C: Code map

| Topic | Files |
|---|---|
| Native store blocks | `src/nativestore/NodeBlock.*`, `RelationBlock.*`, `PropertyLink.*`, `PropertyEdgeLink.*`, `NodeManager.*` |
| Streaming ingest into the native store | `src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp`, `src/util/kafka/InstanceStreamHandler.cpp` |
| Kafka stream, partitioning, temporal writes | `src/util/kafka/StreamHandler.cpp`, `WorkerKafkaConsumer.cpp` (unused path) |
| Temporal store | `src/temporalstore/*.h` |
| History algorithms | `src/query/algorithms/bfs/HistoryBFS.cpp`, `pagerank/HistoryPageRank.cpp`, `triangles/HistoryTriangles.cpp` |
| KG construction | `src/knowledgegraph/construction/Pipeline.cpp`, `OllamaTupleStreamer.cpp`, `VLLMTupleStreamer.cpp`, `Prompt.h` |
| Cypher | `src/query/processor/cypher/` (`queryplanner/`, `runtime/OperatorExecutor.cpp`, `runtime/Helpers.cpp`) |
| Semantic search | `src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp`, `src/frontend/core/executor/impl/SemanticBeamSearchExecutor.cpp` |
| Vector store | `src/vectorstore/FaissIndex.*`, `TextEmbedder.*` |
| GraphRAG agent | `src/rag/agent/` (`Planner.cpp`, `PlanTypes.h`, `PlanDecoder.cpp`, `Responder.cpp`) |
| Frontend commands | `src/frontend/JasmineGraphFrontEndProtocol.cpp`, `JasmineGraphFrontEnd.cpp` |
| Partitioners | `src/partitioner/local/` (METIS, RDF, Sheep), `src/partitioner/stream/` (Hash, FENNEL, LDG) |
| Configuration | `conf/jasminegraph-server.properties` |
| Architecture notes | `.agents/rules/architecture/*.md` |
