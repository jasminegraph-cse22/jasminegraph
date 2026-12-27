# Temporal Store: Current State and Planned Design

**How `src/temporalstore` works today, and how we will change it to serve a temporal GraphRAG system**

Checked against the source on branch `graph_storage` (commit `2025c0b1`) on 22 Dec 2026.
Related documents: [graph-structures.md](graph-structures.md) (build order T0–T5) and
[temporal-graphrag-use-cases.md](temporal-graphrag-use-cases.md) (use cases and the overall design).

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install the *Markdown Preview Mermaid Support* extension (`bierner.markdown-mermaid`)
> and open the preview with `Ctrl+Shift+V`.

---

## Summary

- **Today** the temporal store keeps one Roaring bitmap per edge `(source, destination)`.
  - Bit *N* means "this edge arrived during window *N*".
  - A window closes every 300 s or 5 M edges, whichever comes first.
  - Edges cannot end and carry no relationship type.
  - The time is *arrival* time, not the date in the data.
- **We need** to answer "when was this fact true?", "what was true on date D?" and "what changed
  between D1 and D2?" for facts extracted from text and records.
- **The new design** keys the store by **fact** `(source, type, destination)` and gives each fact
  **two bitmaps**:
  - an **added** bitmap: the days the fact started;
  - an **ended** bitmap: the days it stopped.
  A bit index is a **day number** taken from the data.
- **Snapshots stay, but as views.** "The graph on day D" is computed from the bitmaps. Nothing is
  stored per day. Files on disk are still `.delta` files, one per flush, with both bitmaps in each
  record.
- **PageRank, triangle counting and BFS keep working.** They read edges through one function. We
  change that function to return "facts alive on day D".
- **The native store keeps the evidence:** the raw `when`/`where` text and the source. The temporal
  store holds only parsed dates.
- **Delivered as five small PRs** (§5), each within the repository's 200-line limit.

---

## 1. Where the temporal store is today

### 1.1 What it holds

```mermaid
flowchart LR
    subgraph MEM["TemporalStore (one per partition, in memory)"]
        EB["edgeBitmaps_<br/>(src, dst) → Roaring bitmap"]
        NP["nodeProperties_<br/>node → PropertyIntervalDictionary"]
        EP["edgeProperties_<br/>(src, dst) → PropertyIntervalDictionary"]
        SM["SnapshotManager<br/>current window id, thresholds"]
    end
    EB -->|"bit N set = edge arrived in window N"| W["windows 0, 1, 2 ..."]
```

| Part | File | Used today? |
|---|---|---|
| Edge bitmaps `(src, dst) → bitmap` | [TemporalStore.h](../src/temporalstore/TemporalStore.h), [EdgeLifespanBitmap.h](../src/temporalstore/EdgeLifespanBitmap.h) | Yes, the only part ingestion writes |
| Window control (TIME / COUNT / HYBRID) | [SnapshotManager.h](../src/temporalstore/SnapshotManager.h) | Yes, HYBRID |
| Node / edge property history | [PropertyIntervalDictionary.h](../src/temporalstore/PropertyIntervalDictionary.h) | No: `updateNodeProperty` / `updateEdgeProperty` are never called by ingestion |
| In-memory query helper | [TemporalQueryExecutor.h](../src/temporalstore/TemporalQueryExecutor.h) | Only reads the in-memory store, and its cache statistics are always 0 |
| Compression helpers | [BitmapCompression.h](../src/temporalstore/BitmapCompression.h) | Not used by the file formats |
| Files on disk | [TemporalStorePersistence.h](../src/temporalstore/TemporalStorePersistence.h) | Yes |

The key is `TemporalStore::EdgeKey { sourceId, destId }`. Two different relationships between the
same pair (`founder` and `worksFor` between Steve Jobs and Apple) share **one** bitmap.

### 1.2 How data reaches it

```mermaid
flowchart LR
    K["Kafka edge stream<br/>(adstrmk)"] --> SH["StreamHandler<br/>(master)"]
    K --> WK["WorkerKafkaConsumer<br/>(workers)"]
    SH -->|"addEdge(src, dst, globalSnapshotId)"| TS1["local + central<br/>TemporalStores"]
    WK -->|"addEdge(src, dst, globalSnapshotId)"| TS2["local + central<br/>TemporalStores"]
    KG["KG builder<br/>(Pipeline.cpp)"] -.->|"nothing"| X["no temporal write"]
```

- **Master path:** [StreamHandler.cpp:946, 955](../src/util/kafka/StreamHandler.cpp#L946) adds
  each edge to the local store (both ends in one partition) or the central store (cut edge).
- **Worker path:** [WorkerKafkaConsumer.cpp:727, 736](../src/util/kafka/WorkerKafkaConsumer.cpp#L727)
  does the same on the workers. So workers already run their own temporal stores.
- **KG builder:** the LLM tuples carry `type`, `when` and `where`
  ([OllamaTupleStreamer.cpp:141-149](../src/knowledgegraph/construction/OllamaTupleStreamer.cpp#L141-L149)),
  but they go only to the native store as text properties. Nothing reaches the temporal store.
- **Configuration** ([jasminegraph-server.properties](../conf/jasminegraph-server.properties)):

  | Key | Default |
  |---|---|
  | `org.jasminegraph.temporal.enabled` | `false` |
  | `org.jasminegraph.temporal.shared.time.seconds` | `300` |
  | `org.jasminegraph.temporal.shared.edge.count` | `5000000` |
  | `org.jasminegraph.server.streaming.temporal.only` | `false` (if true, workers skip the native store) |
  | `org.jasminegraph.server.instance.temporalsnapshotfolder` | `/var/tmp/jasminegraph-localstore/temporal_snapshots` |

### 1.3 What a "snapshot" means today

```mermaid
flowchart LR
    s0["Snapshot 0<br/>edges that arrived<br/>10:00–10:05"] --> s1["Snapshot 1<br/>10:05–10:10"] --> s2["Snapshot 2<br/>10:10–10:15"]
```

- A snapshot is an **arrival window**. A fact about 1984 and a fact about 2023 that arrive in the
  same five minutes land in the same snapshot.
- When a window closes, its bitmaps are written to disk and **cleared from memory**
  (`saveBitmapIndexToDisk`).
- No snapshot is a stored copy of the graph. "The graph at snapshot S" is rebuilt from the bitmaps
  at query time.

### 1.4 What is on disk

One set of files per graph *G* and partition *P*. The central store is saved as partition *N*
(the number of partitions).

| File | Magic | Content | Written? |
|---|---|---|---|
| `graph{G}_part{P}_snap{S}.delta` | `JGBDELTA` | Edges seen in window *S* | Yes, one per closed window |
| `graph{G}_part{P}_nodes.dict` | `JGNDICT0` | Node name → integer ID | Yes |
| `graph{G}_part{P}_snapmeta.bin` | `JGMETA00` | One 32-byte record per window: ID, total edges, new edges, close time | Yes |
| `graph{G}_part{P}_bitmaps.ebm` | `JGBINDEX` | Legacy cumulative index | **Read only, never written** |

Layout of a v1 `.delta` file:

```
┌──────────────────────────────────────────────────────────────┐
│ header (64 B): "JGBDELTA", version 1, graphId, partitionId,  │
│                latestSnapshotId, edgeCount, timestamp, flags │
│ edgeCount (8 B)                                              │
├──────────────────────────────────────────────────────────────┤
│ record: [srcId 4 B][dstId 4 B]                               │
│         [bitmap size 4 B][Roaring bytes]  ← omitted when the │
│          file holds only one snapshot (flag 0x4)             │
└──────────────────────────────────────────────────────────────┘
flags: 0x2 dictionary-encoded IDs, 0x4 single snapshot, 0x8 persistent node dictionary
```

### 1.5 How it is read

| Command | What it does | Reads through |
|---|---|---|
| `tmpsn` | Snapshot list and edge counts | `snapmeta.bin` |
| `histpgr` | PageRank at snapshot *S* | `forEachActiveBitmapEdgeAtSnapshot` |
| `histrian` | Triangle count at snapshot *S* | `forEachActiveBitmapEdgeAtSnapshot` |
| `hisbfs` | BFS at snapshot *S* | `forEachActiveBitmapEdgeAtSnapshot` |
| `tmpq`, `tmprn` | Edge existence / range | the legacy `.ebm`, so they always fail |

All three history algorithms ask one function,
[`TemporalStorePersistence::forEachActiveBitmapEdgeAtSnapshot`](../src/temporalstore/TemporalStorePersistence.cpp),
for the edges at *S*. Its rule is **"any bit in 0..S is set"**, which means "ever seen up to *S*". It
reports an edge once **per file** it appears in.

### 1.6 Limits and known problems

| # | Problem | Effect |
|---|---|---|
| L1 | Time is arrival time | Historical data cannot be asked about by its real dates |
| L2 | Key has no relationship type | All facts between two entities share one history |
| L3 | Edges never end | "Who owned Acme in 2023?" still returns an owner who sold in 2022 |
| L4 | Open window is not saved when the stream ends | The last edges are lost |
| L5 | Replay reports an edge once per delta file | Duplicate edges in history queries |
| L6 | `.ebm` is never written | `tmpq` and `tmprn` fail, and restart cannot reload bitmaps |
| L7 | `histrian` and `hisbfs` fail end to end ("no partitions responded", "No snapshot files found") | Only `histpgr` works today |
| L8 | Kafka consumer group stall in `adstrmk`, master SIGPIPE on final flush | Streaming tests need workarounds |
| L9 | KG builder never writes to the temporal store | No temporal knowledge graph |

---

## 2. What the temporal GraphRAG needs

From [temporal-graphrag-use-cases.md §1](temporal-graphrag-use-cases.md#1-our-design-in-one-page):

| Question type | Example | What the store must give |
|---|---|---|
| When | "When did Beta own Acme?" | The intervals of one fact |
| As of | "Who controlled Acme on 1 March 2019?" | Is a fact alive on day D? |
| Changes | "What changed in Acme's ownership in 2022?" | Starts and ends between D1 and D2 |
| Graph on a date | PageRank of the ownership graph in 2019 | All facts alive on day D |

Requirements that follow:

1. Time comes **from the data** (a date per fact), not from arrival.
2. Each **fact** `(source, type, destination)` has its own history.
3. Facts can **end and restart**.
4. Events may arrive **in any order** and be spread over many files.
5. A lookup for one fact must be **cheap**: the RAG checks a handful of facts per question.

---

## 3. The new design

### 3.1 Key and value

```
key:   (src, type, dst)               e.g. ("Beta Holdings", "owns", "Acme Ltd")
value: added  bitmap  {days the fact started}
       ended  bitmap  {days the fact stopped}
day  = days since 1900-01-01          (2019-01-15 = 43478, 2026-12-22 = 46376)
```

- There is **one bitmap pair per fact**, not one bitmap per day. A Roaring bitmap stores only the
  bits that are set, so a fact that started once and ended once costs a few bytes.
- Storage grows with the number of facts and their start/end events, not with the number of days.

```mermaid
flowchart LR
    subgraph F1["(Beta, owns, Acme)"]
        A1["added {43478, 45350}"]
        E1["ended {44740}"]
    end
    subgraph F2["(Alice, worksFor, Acme)"]
        A2["added {40177}"]
        E2["ended {}"]
    end
```

### 3.2 When is a fact alive?

> A fact is **alive on day D** if its last *added* bit at or before D exists and is later than its
> last *ended* bit at or before D. If both fall on the same day, *ended* wins.

Example, `(Beta, owns, Acme)`:

```
added: {2019-01-15, 2024-03-01}     ended: {2022-06-30}

──[2019-01-15 ██████████ 2022-06-30)──────[2024-03-01 ██████████→ now
```

| Query day | Last added ≤ D | Last ended ≤ D | Alive? |
|---|---|---|---|
| 2019-03-01 | 2019-01-15 | none | yes |
| 2023-01-01 | 2019-01-15 | 2022-06-30 | no |
| 2025-01-01 | 2024-03-01 | 2022-06-30 | yes |

- **One-off events** ("Acme sued Gamma on 2020-05-10") get added = {D} and ended = {D + 1}.
- **Finding "the last bit ≤ D"** is two CRoaring calls:
  `r = roaring_bitmap_rank(bm, D)`, then `roaring_bitmap_select(bm, r - 1, &out)` if `r > 0`.

### 3.3 Why two event bitmaps, not one "alive days" bitmap

| | Two event bitmaps (our choice) | One alive-days bitmap |
|---|---|---|
| Ingest "started on D" | Set one bit | Fill every day from D to an end that is not known yet |
| Fact still true today | Nothing to do | Extend the run every day |
| An end arrives later | Set one bit | Clear every bit after the end |
| Out-of-order events | No effect: bits are a set | Recompute the runs |
| Merging files | OR the bitmaps | OR is wrong, because a later end must remove earlier days |
| Query "alive on D?" | Two rank/select calls | One `contains`, slightly faster |

Facts arrive one event at a time, in any order, across many flushes. Event bitmaps keep every write
and merge trivial. If reads ever need to be faster, an alive-days bitmap can be derived from the two
event bitmaps at query time and cached.

### 3.4 Snapshots in the new design

| | Today | New |
|---|---|---|
| Snapshot ID | Arrival window number | **Day number** from the data |
| Stored per snapshot | Nothing separate (bits in each edge's bitmap) | Nothing separate (bits in each fact's bitmaps) |
| "Graph at snapshot S" | Computed: any bit ≤ S | Computed: facts alive on day S (§3.2) |
| A `.delta` file is | One closed window | **One flush** of memory to disk |

- Every day is a snapshot you can query, and days with no events cost nothing.
- The flush trigger stays the same: every T seconds or K edges. `SnapshotManager` gets a new
  `EVENT_TIME` mode. In this mode the threshold controls **flushing only**, and the bit index comes
  from the data.
- In file names, `snap{N}` now means "flush number N". We keep the name so restart and file
  discovery (`discoverLatestSnapshotIdOnWorker`, `readLatestSnapshotId`) keep working.
- **Optional later:** checkpoints, for example one file per year listing all facts alive on
  1 January. A query would then start from the checkpoint and apply only the newer events. This is
  not needed at FYP scale.

### 3.5 Files on disk (format v2)

Still **one `.delta` file per flush**, with both bitmaps inside each record:

```
graph{G}_part{P}_snap{N}.delta     (N = flush number)
┌──────────────────────────────────────────────────────────────┐
│ header (64 B): "JGBDELTA", version 2, flags |= 0x10 (facts), │
│                graphId, partitionId, record count, ...       │
├──────────────────────────────────────────────────────────────┤
│ record: [srcId 4 B][typeId 4 B][dstId 4 B]                   │
│         [added size 4 B][added Roaring bytes]                │
│         [ended size 4 B][ended Roaring bytes]                │
└──────────────────────────────────────────────────────────────┘
```

| File | Change |
|---|---|
| `_snap{N}.delta` | Version 2: type ID and a second bitmap per record. The single-snapshot shortcut (flag 0x4) no longer applies, because one flush can touch many days. |
| `_nodes.dict` | Unchanged |
| `_types.dict` | **New:** relationship type → integer ID, in the same format as the node dictionary |
| `_snapmeta.bin` | One record per flush, plus the lowest and highest day touched |

- **Backward compatibility:** the reader checks the version. A v1 record loads as type `""`, its
  bitmap as *added*, and an empty *ended*.
- **Reading = merge, then decide.** For each fact, OR the *added* bitmaps from all files and OR the
  *ended* bitmaps, then apply §3.2. This also fixes L5, because each fact is reported once.

### 3.6 Ingestion

```mermaid
flowchart LR
    REC["Kafka JSON<br/>timestamp / valid_from / valid_to / op"] --> TI
    TXT["KG tuple<br/>type, when, where"] --> TI
    TI["TemporalIngestor<br/>parse date → day<br/>start or end event"] -->|"addEvent(src, type, dst, day, isEnd)"| TS["TemporalStore<br/>(worker partition)"]
    REC --> NAT["Native store<br/>fact + raw when/where + source"]
    TXT --> NAT
```

**New class `TemporalIngestor`** (`src/temporalstore/TemporalIngestor.{h,cpp}`) turns one edge JSON
into zero or more events:

| Input | Event |
|---|---|
| `properties.type` | the `type` part of the key (`""` if missing) |
| `when`, `timestamp` or `valid_from` | an *added* event on that day |
| `valid_to`, or `"op": "delete"` with a date | an *ended* event on that day |
| Date formats | `YYYY-MM-DD`, `YYYY-MM`, `YYYY`; partial dates map to the first day. The raw text stays in the native store. |
| No parsable date | No temporal event. The fact stays in the native store as "time unknown", and a counter is incremented. |

Call sites:

| Path | Today | After |
|---|---|---|
| Worker Kafka ([WorkerKafkaConsumer.cpp:727, 736](../src/util/kafka/WorkerKafkaConsumer.cpp#L727)) | `addEdge(s, d, globalSnapshotId)` | `ingestor.apply(store, edgeJson)` in `EVENT_TIME` mode, old call otherwise |
| Master stream ([StreamHandler.cpp:946, 955](../src/util/kafka/StreamHandler.cpp#L946)) | same | same |
| KG builder | none | The worker that writes a KG edge to the native store also calls the ingestor (handler to be located) |

New configuration keys: `org.jasminegraph.temporal.snapshot.mode` (`hybrid` | `event`) and
`org.jasminegraph.temporal.event.epoch` (default `1900-01-01`).

### 3.7 Reading

New `TemporalStore` methods:

```cpp
void addEvent(src, type, dst, uint32_t day, bool isEnd);
bool isAliveAt(src, type, dst, uint32_t day) const;
std::vector<Interval> getLifespan(src, type, dst) const;   // [from, to); to = open
std::vector<EdgeKey> factsAliveAt(uint32_t day) const;     // the graph on a day
```

New `EdgeLifespanBitmap` method:

```cpp
bool lastAtOrBefore(uint32_t day, uint32_t* out) const;    // rank + select
```

**Graph algorithms (`histpgr`, `histrian`, `hisbfs`).** These need no change of their own. We change
the shared function they call:

| Change in `forEachActiveBitmapEdgeAtSnapshot` | Why |
|---|---|
| Alive rule instead of "any bit ≤ S" | Ended facts must drop out |
| Merge all delta files per fact first | Starts and ends may be in different files (also fixes L5) |
| Report each `(src, dst)` once | Several facts can link the same pair |
| Optional type filter | e.g. PageRank on `owns` edges only |

- The frontend accepts a date and converts it to a day number.
- Range queries (one result per snapshot) must sample chosen dates, for example monthly. Running
  every day of a range is too many runs.
- `collectCumulativeEdgesUpToSnapshot` in `HistoryPageRank.cpp` and `HistoryTriangles.cpp` loops
  over every ID from 0 to S. Nothing calls either copy today, so they can be removed or replaced by
  `factsAliveAt`.
- `histrian` and `hisbfs` must also have L7 fixed before they can be demonstrated.

**RAG lifespan lookup.** A new worker command (working name `tmplife`) takes a batch of
`(src, type, dst)` keys and a day or a range, and returns each fact's intervals. The planner calls it
after Semantic Beam Search. A local fact is answered by the worker that owns the partition. A cut
edge is answered by that worker's central store.

### 3.8 Role of the native store

The native store stays the home of the **evidence**: the fact, the raw `when` / `where` text, the
relationship type and the source document. The temporal store holds only parsed days. The responder
LLM gets both: lifespans from the temporal store and quotes from the native store.

---

## 4. Why not keep time only in the native store?

It is possible, but each PageRank or triangle run on day D would have to:

1. walk every relation block;
2. follow its property chain (`PropertyEdgeLink`, 434-byte blocks);
3. parse the date strings and filter.

The existing native algorithms read adjacency only. Examples are `Triangles::run` and
`calculateLocalPageRank`.

| | Native only | Native + temporal store |
|---|---|---|
| Graph on day D | Full scan of edges and properties, string parsing | Scan compact bitmaps |
| Facts that end | Needs property update (T0b) plus deduplication of mention edges | Natural: an *ended* bit |
| "When was this fact true?" | Find all mention edges, then parse | One key lookup |
| Extra storage / sync | None | One more store |

T0 (numeric `valid_from` / `valid_to` properties) is still useful for Cypher filters and quick demos.

---

## 5. Implementation plan

Each PR stays within the 150–200 line limit, has tests, and needs review by @miyurud.

```mermaid
flowchart LR
    P1["PR 1<br/>fact lifespans<br/>in memory"] --> P2["PR 2<br/>format v2 +<br/>merge-on-load +<br/>alive-on-day reader"]
    P2 --> P3["PR 3<br/>EVENT_TIME mode +<br/>TemporalIngestor +<br/>flush on stop"]
    P3 --> P4["PR 4<br/>KG builder writes +<br/>tmplife command"]
    P4 --> P5["PR 5<br/>RAG time field +<br/>lifespan filter"]
```

| PR | Scope | Main files | Tests | Fixes |
|---|---|---|---|---|
| 1 | `lastAtOrBefore`; `type` in `EdgeKey` (default `""`); `endedBitmaps_`; `addEvent`, `isAliveAt`, `getLifespan`, `factsAliveAt` | `EdgeLifespanBitmap`, `TemporalStore` | gtest unit tests for the alive rule, restarts, same-day ends, empty facts | L2, L3 (in memory) |
| 2 | v2 `.delta` records, `_types.dict`, v1 reading, merge-on-load, new rule in `forEachActiveBitmapEdgeAtSnapshot`, dedupe by pair | `TemporalStorePersistence` | Round-trip v2; v1 file still loads; two-file merge | L5 |
| 3 | `EVENT_TIME` mode, date normaliser, config keys, wiring in both Kafka paths, save the open window when the stream stops | `SnapshotManager`, `TemporalIngestor`, `StreamHandler`, `WorkerKafkaConsumer` | Unit tests for date parsing; end-to-end stream with dated edges | L1, L4 |
| 4 | Temporal writes from the KG path; `tmplife` worker command | KG worker handler, `JasmineGraphInstanceService`, frontend | End-to-end: text → lifespans | L9 |
| 5 | Time field in `SBSObjective`; keep / drop / annotate paths by lifespan | `src/rag/agent/` | Planner tests with temporal questions | — |

Separate fixes that make the above testable end to end: L7 (`histrian` / `hisbfs`) and L8 (Kafka
stall, SIGPIPE on flush).

Before each PR, check [temporalstore_spec.md](../.agents/rules/architecture/temporalstore_spec.md).
In particular, keep the lock in `addEdge` / `addEvent` short.

---

## 6. Trade-offs and open questions

**Costs we accept**

- One bitmap pair per fact instead of per node pair: more keys, but each one is small.
- Arrival time is dropped in `EVENT_TIME` mode, so the store is not bitemporal.
- Time resolution is one day.
- The history algorithms do two rank/select calls per fact to build a day's graph.

**Open questions**

| Question | Current proposal |
|---|---|
| A tuple has only a single `when` ("Alice worked at Acme in 2015"). Is that a start, or "seen true on D"? | Treat it as *added* on D. The LLM prompt can mark start and end explicitly (`since`, `until`). |
| Conflicting dates from different sources | OR them for now. Source-level conflict handling is C5 in the use-cases doc. |
| Dates before 1900 | Reject in v1, or move the epoch through the config key |
| Undated facts in graph algorithms | Excluded by default. An "include undated" option can come later. |
| Many flush files over time | Add compaction (merge deltas into one base file) if query time grows |

---

## Appendix: where things live

| Topic | Location |
|---|---|
| Store, key, in-memory maps | [src/temporalstore/TemporalStore.h](../src/temporalstore/TemporalStore.h) |
| Bitmap wrapper | [src/temporalstore/EdgeLifespanBitmap.h](../src/temporalstore/EdgeLifespanBitmap.h) |
| Window control | [src/temporalstore/SnapshotManager.h](../src/temporalstore/SnapshotManager.h) |
| File formats, replay | [src/temporalstore/TemporalStorePersistence.h](../src/temporalstore/TemporalStorePersistence.h) |
| Master ingestion | [src/util/kafka/StreamHandler.cpp](../src/util/kafka/StreamHandler.cpp) |
| Worker ingestion | [src/util/kafka/WorkerKafkaConsumer.cpp](../src/util/kafka/WorkerKafkaConsumer.cpp) |
| KG tuples (`type`, `when`, `where`) | [src/knowledgegraph/construction/OllamaTupleStreamer.cpp](../src/knowledgegraph/construction/OllamaTupleStreamer.cpp) |
| History algorithms | [src/query/algorithms/](../src/query/algorithms/) (`pagerank/`, `triangles/`, `bfs/`) |
| Frontend commands | [src/frontend/JasmineGraphFrontEndProtocol.cpp](../src/frontend/JasmineGraphFrontEndProtocol.cpp) |
| Configuration | [conf/jasminegraph-server.properties](../conf/jasminegraph-server.properties) |
| Architecture rules | [.agents/rules/architecture/temporalstore_spec.md](../.agents/rules/architecture/temporalstore_spec.md) |
