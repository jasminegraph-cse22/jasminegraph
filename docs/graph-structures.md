# Graph Structures in JasmineGraph

**What the engine can represent today, and what is cheap to add for a temporal GraphRAG system**

Checked against the source on branch `fix-nov25-26` (commit `2b2826ae`) on 28 Nov 2026.
Every claim below points at the file it comes from, so you can re-check it as the code changes.

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install the *Markdown Preview Mermaid Support* extension (`bierner.markdown-mermaid`)
> and open the preview with `Ctrl+Shift+V`.

---

## Summary

- **Today JasmineGraph stores** directed labelled property graphs (parallel edges allowed),
  knowledge graphs built from text by an LLM, attributed graphs for ML, and a vector index over
  nodes. Every graph is split across workers.
- **The only real temporal structure is a "growing snapshot graph".** Edges are stamped with the
  *arrival* window (every 300 s or 5 M edges). They can never end, and they carry no type or
  properties. It is off by default.
- **The knowledge-graph builder already asks the LLM for `when` and `where`,** but stores them as
  free-text edge properties. It never writes to the temporal store.
- **Cheapest path to a temporal knowledge graph:**
  1. Store time as numeric edge properties (works with Cypher today, no engine change).
  2. Use the data's own timestamps for snapshots.
  3. Add the relationship type to the temporal key.
  4. Let edges end.
  5. Connect the KG builder to the temporal store.

  Details and trade-offs are in [section 3](#3-what-is-cheap-to-add-the-temporal-trade-off).

---

## 1. The four stores and how data reaches them

JasmineGraph has several storage layers. Each ingestion command feeds only some of them, and
**the layers are not linked to each other**.

```mermaid
flowchart LR
    subgraph IN["Ingestion commands"]
        ADGR["adgr / adgr-cust<br/>edge-list file (+ node attributes)"]
        ADRDF["adrdf<br/>RDF file"]
        KAFKA["adstrmk / adstrmkcsv<br/>Kafka stream (JSON or CSV)"]
        HDFS["adhdfs<br/>edge list on HDFS"]
        KG["constructkg / constructkgl<br/>raw text + LLM"]
    end

    subgraph ST["Storage on each worker"]
        STATIC["Static store<br/>in-memory adjacency sets<br/>+ central store for edge cuts"]
        NATIVE["Native store<br/>on-disk property graph"]
        TEMP["Temporal store<br/>edge lifespan bitmaps"]
        VEC["Vector store<br/>FAISS embeddings"]
    end

    ADGR --> STATIC
    ADRDF --> STATIC
    KAFKA --> NATIVE
    KAFKA -.->|"only if temporal.enabled=true"| TEMP
    HDFS --> NATIVE
    KG --> NATIVE
    NATIVE -.->|"when embedding is on"| VEC
```

| Store | Data structure | Fed by | Queried by |
|---|---|---|---|
| **Static** ([localstore](../../src/localstore/), [centralstore](../../src/centralstore/)) | `map<long, unordered_set<long>>` per partition, plus `map<long, vector<string>>` for node attributes | `adgr`, `adgr-cust`, `adrdf` | `trian`, `pgrnk`, `idd`/`odd`, `egnt`, `vcnt`/`ecnt`, `train`/`predict` |
| **Native** ([nativestore](../../src/nativestore/)) | Fixed-size node blocks, linked-list relation blocks and property chains, on disk | `adstrmk`, `adhdfs`, `constructkg` | `cypher`, `sbs`, `graphrag` |
| **Temporal** ([temporalstore](../../src/temporalstore/)) | One Roaring bitmap per (source, destination) pair; bit *N* = "seen in snapshot *N*" | `adstrmk` only | `tmpq`, `tmprn`, `tmpsn`, `histrian`/`histriat`, `histpgr`/`histpgrt`, `hisbfs` |
| **Vector** ([vectorstore](../../src/vectorstore/)) | FAISS `IndexFlatL2`: one index for node text, one for edge types | Native-store ingestion with embedding on | `sbs`, `graphrag` |

A graph loaded with `constructkg` therefore has **no temporal history**. A Kafka graph has
history, but **only for bare (source, destination) pairs**.

---

## 2. Structures you can represent today

### 2.1 Directed graph: the base of everything

Every store treats an edge as **source → destination**. The static store keeps neighbours in a
set, so duplicate edges collapse and you get a *simple* directed graph.

### 2.2 Undirected graph, as a view on top of the directed one

There is no separate undirected storage. Code that needs undirected edges reads each stored
edge in both directions:

- METIS partitioning ([MetisPartitioner.cpp](../../src/partitioner/local/MetisPartitioner.cpp))
- Triangle counting, including `countTrianglesAtSnapshot` in the temporal store
- Cypher's direction-less pattern `(a)-[r]-(b)` (`UndirectedRelationshipTypeScan`)

```mermaid
flowchart LR
    subgraph STORED["What is stored (directed)"]
        s1((1)) --> s2((2))
        s2 --> s3((3))
        s3 --> s1
        s1 --> s4((4))
    end
    subgraph SEEN["What triangle counting sees (undirected)"]
        u1((1)) --- u2((2))
        u2 --- u3((3))
        u3 --- u1
        u1 --- u4((4))
    end
```

### 2.3 Labelled property graph (LPG): the main structure

In the native store, a node has an ID, **one label** and a list of properties. An edge has
a source, a destination, **one type** and a list of properties.

```mermaid
flowchart LR
    A["Node 17<br/>label: Person<br/>name: Tim Cook"] -->|"type: worksFor<br/>role: CEO"| B["Node 42<br/>label: Organization<br/>name: Apple Inc."]
```

This is how it is laid out on disk. It is useful to know before you change anything
([NodeBlock.h](../../src/nativestore/NodeBlock.h), [RelationBlock.h](../../src/nativestore/RelationBlock.h)):

```mermaid
flowchart LR
    N["NodeBlock (140 bytes)<br/>id, label, edgeRef,<br/>centralEdgeRef, propRef"]
    P1["PropertyLink<br/>name = Tim Cook"]
    P2["PropertyLink<br/>label = Person"]
    R1["RelationBlock<br/>source, destination, type,<br/>next / previous pointers"]
    R2["RelationBlock<br/>next edge of this node"]
    EP["PropertyEdgeLink<br/>role = CEO"]
    N -->|propRef| P1 --> P2
    N -->|edgeRef| R1 --> R2
    R1 -->|propertyAddress| EP
```

**Limits that matter for design:**

| What | Limit | Source |
|---|---|---|
| Node ID | Must be a numeric string; it is parsed with `std::stoul` | [NodeManager.cpp](../../src/nativestore/NodeManager.cpp) `addNode` |
| Node label | One per node, max 117 chars, **first write wins** | `NodeBlock::addLabel` |
| Edge type | One per edge, max 100 chars | `RelationBlock::MAX_TYPE_SIZE` |
| Property | Key ≤ 30 bytes, value ≤ 400 bytes, **always a string** | [PropertyLink.h](../../src/nativestore/PropertyLink.h) |
| Updating a property | **Not supported.** Writing an existing key again is ignored with a warning (open TODO) | `PropertyLink::insert` |
| Deleting a node or edge | No delete operation in the ingestion format | — |

**Querying:** JasmineGraph implements a subset of Cypher
([QueryPlanner.cpp](../../src/query/processor/cypher/queryplanner/QueryPlanner.cpp)):

- `MATCH` with labels and relationship types, directed or undirected
- `WHERE`, `RETURN`, `ORDER BY`, `SKIP`/`LIMIT`, `DISTINCT`, aggregations, `UNION`, `CREATE`
- `<`, `>`, `<=` and `>=` work only when the property is compared with a number. A string
  property is converted with `stoi`, so `r.year >= 2010` works but `r.date >= '2010-01-01'`
  does not.
- **No variable-length paths.** `*1..3` is parsed but not planned (TODO in the planner).

### 2.4 Multigraph (parallel edges)

The duplicate-edge check in `NodeManager::addLocalRelation` is commented out. The same pair
A → B can therefore be stored several times, each copy with its own type and properties.

```mermaid
flowchart LR
    J["Steve Jobs"] -->|"type: founder"| A["Apple"]
    J -->|"type: worksFor"| A
```

Caveats:

- Cross-partition edges that carry `properties.id` *are* de-duplicated by that ID
  (`JasmineGraphIncrementalLocalStore::addCentralEdge`).
- The static store collapses parallel edges, because neighbours are kept in a set.
- The **temporal store keys on (source, destination) only**, so all parallel edges share
  **one** lifespan.
- In `constructkg`, the same fact extracted from two chunks becomes two local edges that share
  one edge ID.

### 2.5 Knowledge graph (subject–predicate–object triples)

There are two routes:

| Route | Input | Where it ends up |
|---|---|---|
| `adrdf` | RDF file | Static store. URIs become nodes, predicates go into a relation map and literals become attributes ([RDFPartitioner.h](../../src/partitioner/local/RDFPartitioner.h)). |
| `constructkg` / `constructkgl` | Raw text (HDFS or local) | Native store, as an LPG. An LLM extracts tuples ([Prompt.h](../../src/knowledgegraph/construction/Prompt.h)). |

How the `constructkg` route maps a tuple onto the graph
([OllamaTupleStreamer.cpp](../../src/knowledgegraph/construction/OllamaTupleStreamer.cpp),
[Pipeline.cpp](../../src/knowledgegraph/construction/Pipeline.cpp)):

```mermaid
flowchart LR
    T["Text chunk:<br/>Annette Bening played Lady Macbeth<br/>in 1984 at the American Conservatory Theatre"]
    U["LLM tuple<br/>(subject, predicate, object,<br/>subjectType, objectType, when, where)"]
    S["Node 7<br/>label: Person<br/>name: Annette Bening"]
    O["Node 8<br/>label: FictionalCharacter<br/>name: Lady Macbeth"]
    T -->|"LLM extraction"| U
    U -->|"names mapped to numeric IDs"| S
    S -->|"type: actor<br/>when: 1984<br/>where: American Conservatory Theatre"| O
```

**This is the closest thing to a temporal knowledge graph today, but `when` is only a
free-text string** ("1984", "early 2000s", "last year"). It is not parsed or indexed,
and it never reaches the temporal store. In other words it is a *static KG with time
annotations*, not a temporal KG.

### 2.6 Attributed graph for machine learning

`adgr-cust` uploads an edge list plus a node-attribute file (text, JSON or XML). Each node gets
a feature vector (`map<long, vector<string>>`). GraphSAGE training (`train`) and link prediction
(`predict`) use these vectors.

```mermaid
flowchart LR
    a["Node 1<br/>features: 0 1 1 0 1"] --> b["Node 2<br/>features: 1 0 0 1 1"]
    b --> c["Node 3<br/>features: 0 0 1 1 0"]
```

### 2.7 Partitioned graph (applies to everything above)

Every graph is split across workers. Edges inside one partition are **local edges**. Edges
between partitions are **edge cuts**, kept in the central store (static path) or in
`_central_relations.db` (native path).

```mermaid
flowchart LR
    subgraph P0["Partition 0 (worker 1)"]
        p1((1)) --> p2((2))
        p2 --> p3((3))
    end
    subgraph P1["Partition 1 (worker 2)"]
        p4((4)) --> p5((5))
    end
    p3 -.->|"edge cut: stored separately"| p4
```

Partitioners: METIS (static uploads); Hash, FENNEL and LDG (streams).
**Design consequence:** every new structure needs two code paths, one for local edges and one
for edge cuts. The temporal store follows the same split: `localTemporalStores[p]` plus one
`centralTemporalStore`.

### 2.8 Vector-augmented graph (what GraphRAG uses)

When embedding is on, each partition keeps two FAISS indexes:

- **Node index:** an embedding of the node's property text.
- **Edge-type index:** an embedding of each predicate string.

Semantic Beam Search (`sbs`) and the GraphRAG agent (`graphrag`) use them as follows
([SemanticBeamSearch.cpp](../../src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp)):

```mermaid
flowchart LR
    Q["Question"] -->|embed| E["Query vector"]
    E -->|"FAISS top-5"| S["Seed nodes"]
    S -->|"expand local + central edges"| X["Candidate paths"]
    X -->|"score with edge-type embeddings,<br/>keep top beamWidth, repeat per hop"| X
    X --> R["Paths to the LLM Responder"]
```

None of these steps looks at time.

### 2.9 Snapshot temporal graph (the only temporal structure today)

This is how it works ([TemporalStore.h](../../src/temporalstore/TemporalStore.h),
[StreamHandler.cpp](../../src/util/kafka/StreamHandler.cpp)):

1. The ingestion clock cuts time into **snapshots**. A new snapshot starts after 300 s or
   5,000,000 edges, whichever comes first (`HYBRID` mode, `org.jasminegraph.temporal.shared.*`).
2. Each unique (source, destination) pair gets a **Roaring bitmap**. Bit *N* is set if the edge
   arrived during snapshot *N*.
3. History queries (`hisbfs`, `histrian`, `histpgr`) treat an edge as present at snapshot *S*
   if **any** bit in 0..*S* is set (`forEachActiveBitmapEdgeAtSnapshot`). The graph therefore
   **only grows**.

```mermaid
flowchart LR
    subgraph S0["Snapshot 0"]
        a0((A)) --> b0((B))
    end
    subgraph S1["Snapshot 1"]
        a1((A)) --> b1((B))
        b1 --> c1((C))
    end
    subgraph S2["Snapshot 2"]
        a2((A)) --> b2((B))
        b2 --> c2((C))
        a2 --> c2
    end
    S0 --> S1 --> S2
```

| Edge | bit 0 | bit 1 | bit 2 | Present in the graph at snapshot 2? |
|---|---|---|---|---|
| A → B | 1 | 0 | 0 | yes |
| B → C | 0 | 1 | 0 | yes |
| A → C | 0 | 0 | 1 | yes |

Each snapshot's close time is saved, so `histriat` and `histpgrt` accept a wall-clock time and
pick the nearest snapshot.

**Limitations, from the code:**

| Limitation | Why it matters for a temporal KG |
|---|---|
| Snapshot = **arrival** time. Any timestamp inside the data is ignored. | Loading 10 years of news in one hour gives about 12 snapshots, not 10 years. |
| **Grow-only.** `removeEdge` exists but nothing calls it. | You cannot say "Alice stopped working at X". |
| Stores only (source, destination) strings: no label, type or properties. | `worksFor` and `founder` between the same pair share one history. |
| Only the Kafka path writes to it, and `org.jasminegraph.temporal.enabled=false` by default. | `constructkg` and `adhdfs` graphs have no history. |

Two smaller gotchas:

- The in-memory `edgeExistsAtSnapshot` checks the **exact** bit ("arrived in *S*"), while
  on-disk history queries use "arrived at or before *S*". These are two different meanings of
  "exists at *S*".
- `tmpq` and `tmprn` read only partition 0's bitmap file (`temporal_query_command` in
  [JasmineGraphFrontEnd.cpp](../../src/frontend/JasmineGraphFrontEnd.cpp)).

### 2.10 Property history: code exists, nothing uses it

`PropertyIntervalDictionary` ([PropertyIntervalDictionary.h](../../src/temporalstore/PropertyIntervalDictionary.h))
stores a list of value intervals per property key, with an O(log n) lookup of the value at a
given snapshot:

```mermaid
flowchart LR
    v1["city = NYC<br/>snapshots 1–10"] --> v2["city = LA<br/>snapshots 11–20"] --> v3["city = SF<br/>snapshot 21 → now"]
```

`TemporalStore` exposes `updateNodeProperty` and `getNodePropertyAtSnapshot`, but:

- No ingestion path calls `updateNodeProperty` or `updateEdgeProperty`.
- Persistence does not save it. The file-format comment in
  [TemporalStorePersistence.h](../../src/temporalstore/TemporalStorePersistence.h) describes a
  property section, but no code writes one.

Treat it as a ready-made building block (see T3 below).

### 2.11 Structures that need no code, only a modelling convention

| Structure | How to model it today | Cost |
|---|---|---|
| Heterogeneous or bipartite graph | Use node labels (`Person`, `Paper`) and edge types | None |
| Weighted graph | Store `weight` as an edge property. Cypher can filter on it. | Built-in algorithms (PageRank, triangles) ignore weights |
| Self-loops | Stored normally (METIS formatter handles them) | Temporal BFS skips them |
| **N-ary fact / hyperedge** (who, what, when, where) | **Event node**: turn the fact into a node (see below) | One extra hop per fact |

```mermaid
flowchart LR
    P["Tim Cook<br/>label: Person"] -->|holds| R["Role #1<br/>label: Event<br/>title: CEO<br/>valid_from: 20110824"]
    R -->|at| O["Apple Inc.<br/>label: Organization"]
```

### 2.12 Summary of what is representable today

| Structure | Status | Store | Ingest | Query | Main limitation |
|---|---|---|---|---|---|
| Directed graph | Yes | all | `adgr`, `adstrmk`, `adhdfs` | algorithms, `cypher` | — |
| Undirected graph | As a view | — | — | triangles, `cypher (a)-[r]-(b)` | Not stored separately |
| Labelled property graph | Yes | native | `adstrmk`, `adhdfs`, `constructkg` | `cypher` | One label; no updates; string values; numeric IDs |
| Multigraph | Partly | native | same | `cypher` | Static and temporal stores collapse parallel edges |
| Knowledge graph | Yes | native / static | `constructkg`, `adrdf` | `cypher`, `sbs`, `graphrag` | Time is free text |
| Attributed graph (ML) | Yes | static | `adgr-cust` | `train`, `predict` | — |
| Partitioned graph | Yes | all | all | all | Every feature needs a local and an edge-cut path |
| Vector-augmented graph | Yes | FAISS | native ingest | `sbs`, `graphrag` | Flat index held in RAM |
| Event nodes (hyperedge substitute) | By convention | native | any | `cypher` | Extra hop |
| Snapshot temporal graph | **Limited** | temporal | `adstrmk` | `tmp*`, `his*` | Arrival time only; grow-only; no types or properties; off by default |
| Property history | **Code only** | temporal | — | — | Not called, not persisted |
| Edges that end (validity intervals) | No | — | — | — | — |
| Continuous-time edge stream | No | — | — | — | — |
| Native hypergraph | No | — | — | — | Use event nodes |

---

## 3. What is cheap to add: the temporal trade-off

Each option below is scored on two axes:

- **Temporal value:** how much it helps answer "what was true at time *T*?" and "how did *X*
  change?", which is what a temporal GraphRAG needs.
- **Code effort:** estimated lines, number of subsystems touched, and whether the on-disk
  format changes. Line counts are rough estimates from reading the code, not measurements.
  The repo asks for changes under about 200 lines each (see `CLAUDE.md`), so larger items are
  shown as two PRs.

```mermaid
quadrantChart
    title Temporal value vs code effort
    x-axis Low effort --> High effort
    y-axis Low temporal value --> High temporal value
    quadrant-1 Worth it but plan carefully
    quadrant-2 Quick wins
    quadrant-3 Only if needed
    quadrant-4 Avoid for now
    T0 Numeric time props: [0.08, 0.55]
    T0b Property update: [0.18, 0.40]
    T1 Event time snapshots: [0.35, 0.85]
    T2 Type in temporal key: [0.42, 0.75]
    T3 Property history: [0.50, 0.62]
    T4 Edges that end: [0.62, 0.90]
    T5 KG to temporal store: [0.58, 0.96]
    Continuous time stream: [0.85, 0.55]
    Bitemporal: [0.90, 0.42]
    Native hyperedges: [0.93, 0.28]
    Multiple labels: [0.55, 0.12]
    Weighted algorithms: [0.45, 0.18]
```

### T0. Time as numeric edge properties (no engine change)

```mermaid
flowchart LR
    P["Tim Cook"] -->|"type: worksFor<br/>valid_from: 20110824<br/>valid_to: 99991231"| O["Apple Inc."]
```

- **What:** write time as digit-only strings (`YYYYMMDD`, or epoch seconds) in edge properties
  such as `valid_from` and `valid_to`. Cypher already compares these numerically:

  ```cypher
  MATCH (p:Person)-[r:worksFor]->(o:Organization)
  WHERE r.valid_from <= 20150101 AND r.valid_to > 20150101
  RETURN p.name, o.name
  ```

  `AND` in `WHERE` is covered by the integration tests. Filtering on a *relationship* property
  (`r.valid_from`) goes through the same comparison code, but no test covers it yet, so
  try it on a small graph first.
- **Code:** make the KG prompt ([Prompt.h](../../src/knowledgegraph/construction/Prompt.h))
  output normalised dates, and split `when` into `valid_from`/`valid_to` in the tuple streamers.
  About **20–40 lines**.
- **Temporal value:** medium. It answers point-in-time questions on a KG right away.
- **Trade-offs:**
  - Every query is a full scan; there is no time index and no snapshot analytics.
  - Values must be pure digits. `stoi` returns a 32-bit int, so `YYYYMMDD` fits, and epoch
    seconds fit until 2038.
  - Because native-store properties cannot be updated, `valid_to` must be known at insert time
    (or add T0b).

### T0b. Property update in the native store

- **What:** implement the TODO in `PropertyLink::insert` and `PropertyEdgeLink::insert` so that
  writing an existing key overwrites its value in place.
- **Code:** about **30–60 lines**, in [PropertyLink.cpp](../../src/nativestore/PropertyLink.cpp)
  and [PropertyEdgeLink.cpp](../../src/nativestore/PropertyEdgeLink.cpp).
- **Temporal value:** low on its own. It lets you close `valid_to` later.
- **Trade-offs:** the old value is lost, because the native store keeps no history; history must
  come from the temporal store (T3). Writes must keep the fixed 434-byte block alignment.

### T1. Event-time snapshots

```mermaid
flowchart TB
    subgraph NOW["Today: snapshot = arrival window"]
        direction LR
        n0["Snapshot 0<br/>arrived 10:00–10:05<br/>facts from 1984, 2011, 2023"] --> n1["Snapshot 1<br/>arrived 10:05–10:10<br/>facts from 1999, 2015"]
    end
    subgraph NEW["Proposed: snapshot = time bucket from the data"]
        direction LR
        e0["1984"] --> e1["1999"] --> e2["2011"] --> e3["2015"] --> e4["2023"]
    end
```

- **What:** if an edge carries a timestamp (`properties.timestamp`, or a normalised `when`),
  set `snapshotId = (t − t0) / bucket`, for example one day or one year, instead of the current
  arrival window.
- **Code:**
  - [SnapshotManager.h](../../src/temporalstore/SnapshotManager.h): a new `EVENT_TIME` mode and
    a bucket size.
  - Both `addEdge` calls in [StreamHandler.cpp](../../src/util/kafka/StreamHandler.cpp) (local
    and central).
  - Two config keys.
  - Store the bucket start as the snapshot's timestamp.

  About **100–150 lines**, one PR.
- **Temporal value:** very high. You can load historical data and ask about real dates.
- **Trade-offs:**
  - Out-of-order edges: bitmaps accept any bit, but persistence writes one delta file per
    window. Check where an edge for an already-flushed snapshot ends up.
  - Ingestion time is lost unless you keep it separately (that would be bitemporal).
  - The bucket size fixes the time resolution.

### T2. Relationship type in the temporal key

```mermaid
flowchart LR
    subgraph BEFORE["Today: key = (source, destination)"]
        j1["Steve Jobs"] -->|"one shared lifespan"| a1["Apple"]
    end
    subgraph AFTER["Proposed: key = (source, type, destination)"]
        j2["Steve Jobs"] -->|"founder: 1976 →"| a2["Apple"]
        j2 -->|"worksFor: 1976–1985, 1997–2011"| a2
    end
```

- **What:** add `type` to `TemporalStore::EdgeKey`, so each *fact* gets its own lifespan.
- **Code:**
  - `EdgeKey`: field, hash and `toString`.
  - The edge section and node dictionary in
    [TemporalStorePersistence.h](../../src/temporalstore/TemporalStorePersistence.h), with a
    format version bump.
  - `StreamHandler` passes `properties.type`.

  About **80–150 lines**.
- **Temporal value:** high for a KG. Without it, every fact between two entities shares one
  history.
- **Trade-offs:** more bitmaps (one per fact instead of one per pair), and old snapshot files
  need a version check.

### T3. Node and edge property history

```mermaid
flowchart LR
    c1["Apple.ceo = Steve Jobs<br/>1997–2011"] --> c2["Apple.ceo = Tim Cook<br/>2011 → now"]
```

- **What:** call `updateNodeProperty`/`updateEdgeProperty` during ingestion, persist the
  dictionaries, and add one query command.
- **Code:** about **120–200 lines**, most of it persistence; one or two PRs.
- **Temporal value:** medium to high. It answers "what was X's value at *T*?".
- **Trade-offs:**
  - The dictionaries live in RAM (`std::map`), so they must be flushed like the bitmaps.
  - It is only meaningful after T1; otherwise "time" means arrival time.

### T4. Edges that end (deletion / validity intervals)

```mermaid
flowchart LR
    s1["1976<br/>add"] --> s2["1985<br/>end"] --> s3["1997<br/>add"] --> s4["2011<br/>end"]
    q["Query: alive in 1990?"] -.->|"last event ≤ 1990 is 'end' → no"| s2
```

- **What:** accept `"op": "delete"` (or a `valid_to`) in the stream, and keep a second "ended"
  bitmap per edge. An edge is alive at *S* if its latest *add* at or before *S* is later than
  its latest *end* at or before *S*. CRoaring's `rank`/`select` find "the last bit ≤ *S*"
  cheaply.
- **Code:**
  - A second bitmap map in `TemporalStore`.
  - `forEachActiveBitmapEdgeAtSnapshot`. It is the single function behind `hisbfs`, `histrian`
    and `histpgr`, so changing the rule there fixes all three.
  - Op parsing in `StreamHandler`.
  - A file-format bump.

  About **150–250 lines**, two PRs.
- **Temporal value:** very high. Facts that stop being true (jobs, ownership, prices, laws) are
  where most interesting temporal questions come from.
- **Trade-offs:**
  - The format changes.
  - History algorithms do two bitmap checks per edge.
  - It must be done for both the local and the central temporal stores.

### T5. Connect the KG builder to the temporal store (a real temporal KG)

```mermaid
flowchart LR
    T["Text"] -->|LLM| U["Tuple with when"]
    U -->|"normalise when → date"| D["Date"]
    U --> N["Native store<br/>(names, labels, properties)"]
    D --> TS["Temporal store<br/>key (s, type, o) → lifespan"]
    N --> RAG["GraphRAG"]
    TS --> RAG
```

- **What:** in [Pipeline.cpp](../../src/knowledgegraph/construction/Pipeline.cpp), create local
  and central temporal stores the way `StreamHandler` does. Turn `when` into a snapshot ID (T1)
  and key by fact (T2).
- **Code:** about **120–200 lines**, on top of T1 and T2.
- **Temporal value:** highest. This is the temporal knowledge graph a temporal GraphRAG queries.
- **Trade-offs:**
  - LLM time strings are messy ("1984", "early 2000s", "last year"). You need prompt rules, a
    normaliser, and a policy for facts with no time.
  - The RAG plan also needs a time field: `SBSObjective` in
    [PlanTypes.h](../../src/rag/agent/PlanTypes.h) only has `id`, `query` and `searchType`.

### Not recommended for now

| Structure | Why not now |
|---|---|
| Continuous-time edge stream (every interaction keeps its exact timestamp) | Needs a per-edge timestamp index and a new file format. T0 plus T1 with a small bucket covers most needs. |
| Bitemporal (valid time + transaction time) | Needs T1 *and* the arrival snapshots side by side, so storage doubles. |
| Native hyperedges | New block type in the native store, Cypher and partitioners. Event nodes (2.11) do the job. |
| Multiple labels per node | Changes the fixed 140-byte `NodeBlock` layout. Almost no temporal value. |
| Weighted algorithms | Weights can already be stored as properties. Changing PageRank adds no temporal value. |

---

## 4. Suggested build order

```mermaid
flowchart LR
    T0["T0 numeric time props<br/>+ T0b property update"] --> T1["T1 event-time snapshots"]
    T1 --> T2["T2 type in temporal key"]
    T1 --> T3["T3 property history"]
    T2 --> T4["T4 edges that end"]
    T2 --> T5["T5 KG builder → temporal store"]
    T4 --> T5
    T5 --> RAG["Time-aware GraphRAG plan"]
```

1. **T0 (and T0b).** A demo-able "valid-time property graph" with plain Cypher, almost no engine
   code.
2. **T1 + T2.** The temporal store now uses real dates and tracks each fact separately.
3. **T4 + T3.** Facts can end, and attributes have history.
4. **T5 + RAG plan changes.** A temporal GraphRAG over text.

---

## 5. What this means when choosing a use case

The shape of your data decides how much of section 3 you need:

| Your data looks like… | Example domains | Fits today? | Needs |
|---|---|---|---|
| Things only get added; you care when they appeared | Citations, co-authorship, web links, follower graphs | Yes (Kafka + temporal store) | T1 if you replay historical data |
| Facts from text, each with a date | News timelines, company histories, research literature, policy documents | Partly (time is text) | T0 → T1, T2, T5 |
| Facts that start **and stop** being true | Employment, ownership, board membership, drug approvals, supply contracts | No | T4 (+ T3) |
| Attribute values change over time | Prices, job titles, status flags, risk scores | No | T3 |
| Very high-rate interactions with exact timestamps | Payments, network traffic, chat messages | Poor fit | Continuous-time store (not recommended) |

---

## Appendix: where things live in the code

| Topic | Files |
|---|---|
| Node, edge and property blocks | [src/nativestore/](../../src/nativestore/) |
| Streaming ingestion into the native store | [JasmineGraphIncrementalLocalStore.cpp](../../src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp) |
| Kafka stream, partitioning, temporal writes | [StreamHandler.cpp](../../src/util/kafka/StreamHandler.cpp) |
| Temporal store | [src/temporalstore/](../../src/temporalstore/) |
| History algorithms | [src/query/algorithms/](../../src/query/algorithms/) |
| KG construction | [src/knowledgegraph/construction/](../../src/knowledgegraph/construction/) |
| Cypher engine | [src/query/processor/cypher/](../../src/query/processor/cypher/) |
| Semantic Beam Search | [src/query/processor/nlp/semanticbeamsearch/](../../src/query/processor/nlp/semanticbeamsearch/) |
| GraphRAG agent | [src/rag/agent/](../../src/rag/agent/) |
| Frontend commands | [JasmineGraphFrontEndProtocol.cpp](../../src/frontend/JasmineGraphFrontEndProtocol.cpp) |
| Temporal config | [conf/jasminegraph-server.properties](../../conf/jasminegraph-server.properties) |
| Architecture notes | [.agents/rules/architecture/](../../.agents/rules/architecture/) |
