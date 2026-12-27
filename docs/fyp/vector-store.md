# The Vector Store in JasmineGraph

**What is inside it, how vectors get in, and how they are used to answer questions**

Checked against the source on branch `fix-nov25-26` on 12 Dec 2026. Companion to
[temporal-graphrag-use-cases.md](temporal-graphrag-use-cases.md).

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install *Markdown Preview Mermaid Support* (`bierner.markdown-mermaid`) and open
> the preview with `Ctrl+Shift+V`.

---

## Summary

- **Every partition has two small vector indexes**, stored next to its native store on the same
  worker:
  - a **node index**: one vector per node;
  - an **edge-type index**: one vector per relationship *type*, such as `worksFor`. It is **not**
    one per edge.
- **Each index has three parts:**
  - a table of vectors (row 0, 1, 2, …), where each vector is 768 numbers;
  - a map from your ID to its row;
  - a map from a row back to your ID.
- **Vectors are written once, in the background.** When a new node or type appears, its text is
  queued. A background thread turns the text into vectors with `nomic-embed-text` (via Ollama) and
  appends them.
- **The two indexes are read differently:**
  - The node index is **searched**: "which 5 nodes are most similar to the question?" That gives
    the seeds for Semantic Beam Search (SBS).
  - The edge-type index is only **looked up by key**: "give me the vector for `owns`". That is
    used to score each hop.
- **No time is stored here.** The vector store finds *where* in the graph to look, and the
  temporal store will decide *when* things were true.

---

## 1. Where the vector store sits

```mermaid
flowchart TB
    subgraph W0["Worker 0"]
        subgraph P0["Partition 0"]
            N0["Native store<br/>nodes + edges"]
            subgraph V0["Vector store"]
                NI0["Node index<br/>one vector per node"]
                EI0["Edge-type index<br/>one vector per type"]
            end
        end
    end
    subgraph W1["Worker 1"]
        subgraph P1["Partition 1"]
            N1["Native store<br/>nodes + edges"]
            subgraph V1["Vector store"]
                NI1["Node index"]
                EI1["Edge-type index"]
            end
        end
    end
    N0 -.->|"node ID"| NI0
    N0 -.->|"edge type"| EI0
    N1 -.->|"node ID"| NI1
    N1 -.->|"edge type"| EI1
```

- Each partition's vector store only knows about **that partition's** nodes and types.
- The link to the native store is just two strings: the **node ID** (`"17"`) and the **edge type**
  (`"worksFor"`).

---

## 2. What is inside one index

Each index is a FAISS `IndexFlatL2` plus two lookup maps.

```mermaid
flowchart LR
    ID["Your key<br/>node ID '17'<br/>or type 'owns'"] -->|"map: key → row"| ROW["Row number<br/>0, 1, 2 …"]
    ROW -->|"vector table"| VEC["Vector<br/>768 numbers"]
    ROW -->|"map: row → key"| ID2["Back to your key"]
```

- **Row numbers are insertion order.** The first vector added is row 0, the next is row 1, and
  so on.
- FAISS itself only knows rows and numbers. The two maps are JasmineGraph's addition, so it can
  say *which node* a row belongs to.

### 2.1 Node index: example contents

For a node, the text that gets embedded is all its property values except `id`, one per line.
Knowledge-graph nodes carry `id`, `label` and `name`, so the text is the label, then the name.

| Row | Key (node ID) | Text that was embedded | Vector (768 numbers) |
|---|---|---|---|
| 0 | `"17"` | `Person` / `Alice Smith` | `0.012, -0.331, 0.207, …, 0.084` |
| 1 | `"42"` | `Organization` / `Acme Ltd` | `-0.207, 0.118, -0.045, …, 0.009` |
| 2 | `"58"` | `Organization` / `Beta Holdings` | `0.093, 0.040, 0.311, …, -0.150` |

### 2.2 Edge-type index: example contents

| Row | Key (type) | Text that was embedded | Vector (768 numbers) |
|---|---|---|---|
| 0 | `"worksFor"` | `worksFor` | `…` |
| 1 | `"owns"` | `owns` | `…` |
| 2 | `"sues"` | `sues` | `…` |

There is **one row per type**, even if 10 000 edges in the partition have that type. Individual
edges, facts and sentences have no vectors.

### 2.3 Files on disk (per partition)

| File | Holds |
|---|---|
| `<partition prefix>_faiss.index` | Node vectors (the FAISS table) |
| `<partition prefix>_faiss.index.map` | Node ID → row. The reverse map is rebuilt when loading |
| `<partition prefix>_faiss_edge.index` | Edge-type vectors |
| `<partition prefix>_faiss_edge.index.map` | Type → row |

---

## 3. How vectors are stored (write path)

```mermaid
flowchart TD
    A["1. An edge arrives at the worker<br/>Alice -worksFor-> Acme"] --> B["2. Native store writes<br/>the two nodes and the edge"]
    B --> C{"3. Does node 17<br/>have a vector?"}
    C -->|"yes"| D{"4. Does type 'worksFor'<br/>have a vector?"}
    C -->|"no"| CQ["Queue node 17 with text<br/>'Person / Alice Smith'"]
    CQ --> D
    D -->|"yes"| Z["Done for this edge"]
    D -->|"no"| DQ["Queue type 'worksFor'"]
    DQ --> E
    CQ -.-> E["5. Background thread wakes up<br/>takes up to 64 nodes + 64 types"]
    E --> F["6. Ollama nomic-embed-text<br/>turns each text into 768 numbers"]
    F --> G["7. add(): append each vector<br/>as the next row, update both maps"]
    G --> H["8. On save() or shutdown:<br/>write .index and .index.map"]
```

**Worked example.** Three edges arrive, one after another, in an empty partition:

| Edge | Node index afterwards | Edge-type index afterwards |
|---|---|---|
| `Alice -worksFor-> Acme` | row 0 Alice, row 1 Acme (**both new**) | row 0 `worksFor` (**new**) |
| `Alice -owns-> Beta` | + row 2 Beta (**new**). Alice already has a vector | + row 1 `owns` (**new**) |
| `Beta -owns-> Acme` | no change: both nodes already have vectors | no change: `owns` already exists |

Points to notice:
- **Write once.** If Alice's properties change later, her vector is **not** updated.
- **Delayed.** The vectors appear a moment after the edge, when the background thread runs. Until
  then a lookup for that node returns an all-zero vector.
- **Saved late.** A crash loses vectors added since the last save.

---

## 4. How things are retrieved (read path, during SBS)

### 4.1 Finding the seed nodes: **search** the node index

```mermaid
flowchart LR
    Q["Question<br/>'Who controlled<br/>Acme Ltd in 2019?'"] --> EM["Embed the question<br/>q = 768 numbers"]
    EM --> S["Node index search<br/>compare q with EVERY row<br/>keep the 5 closest (L2)"]
    S --> R["Rows 1, 2, 0 …"]
    R -->|"map: row → node ID"| IDS["Nodes 42, 58, 17 …"]
    IDS --> NS["Native store<br/>fetch those nodes"]
    NS --> SC["Re-score each seed<br/>cosine(q, node vector)"]
```

| Row | Node | L2 distance (smaller = closer) | Cosine score (larger = closer) |
|---|---|---|---|
| 1 | Acme Ltd | 0.61 | 0.82 |
| 2 | Beta Holdings | 0.88 | 0.66 |
| 0 | Alice Smith | 0.97 | 0.59 |

*(Numbers made up to show the idea.)*

- The search is **exact brute force**: the question is compared with every row of the partition.
- FAISS ranks by L2 distance, and SBS then re-scores by cosine. Both orders match only if all
  vectors have the same length.

### 4.2 Scoring each hop: **look up** the edge-type index

```mermaid
flowchart LR
    E["SBS walks an edge<br/>Beta -owns-> Acme"] --> T["Its type: 'owns'"]
    T -->|"map: type → row"| ROW["Row 1"]
    ROW --> V["Rebuild the<br/>vector of 'owns'"]
    V --> C["cosine(q, 'owns')<br/>= 0.61"]
    C --> P["Add to the path score"]
```

- **No search here.** The type is already known from the edge; we just fetch its vector.
- Each type's vector is cached for the rest of the query, so `owns` is fetched only once.
- The node at the end of the edge is **not** scored, so every `owns` edge gets the same 0.61.
  See [temporal-graphrag-use-cases.md §9](temporal-graphrag-use-cases.md) for why that matters
  for time.

### 4.3 The two indexes side by side

| | Node index | Edge-type index |
|---|---|---|
| One vector per | Node | Relationship type |
| Text embedded | Label + name | The type word |
| **Searched by similarity?** | **Yes**: top 5 seeds per partition | **No** |
| **Looked up by key?** | Yes: to re-score seeds | Yes: to score each hop |
| Size | Grows with the number of nodes | Small (number of distinct types) |

---

## 5. Key behaviours

| Behaviour | What it means for us |
|---|---|
| **Exact brute-force search** (`IndexFlatL2`) | No training and no approximation, but search time grows with the number of nodes. Partitioning helps directly: each worker scans only its own rows, in parallel |
| **Add only** | No update, no delete. A node keeps the vector from its first appearance |
| **Background embedding** | New nodes are searchable only after the thread has embedded them |
| **One index per file path** | Exactly one node index and one edge-type index per partition per process |
| **Keys are strings** | The `.map` files store node IDs such as `"17"`. If the same entity gets a different ID after a restart, its vector points to the wrong node |
| **Saved on `save()` or shutdown** | Not after every add |

---

## 6. What this means for the temporal design (option 2)

- **Keep the vector store time-free.** It answers "which part of the graph is this question
  about?". Dates belong in the temporal store and are applied exactly, as a filter.
- **Stable IDs matter for all three stores.** The node index, the native store and the temporal
  fact keys all use the same node ID strings.
- **Partitioning is a scale argument here too.** Brute-force search cost is split across workers.
- **No change is needed in this store** for option 2. If SBS later misses facts, the options are
  a fact index or a mention index (see the earlier discussion); both would sit here.

---

## Appendix: where things live in the code

| Topic | Code |
|---|---|
| Index class: add, search, save, load, lookups | [FaissIndex.cpp](../../src/vectorstore/FaissIndex.cpp): `add` (line 63), `search` (88), `save` (105), `load` (161), `getEmbeddingById` (260), `getEmbeddingsByIds` (302) |
| The two maps | [FaissIndex.h](../../src/vectorstore/FaissIndex.h) (line 50) |
| Opening the two indexes per partition | [JasmineGraphIncrementalLocalStore.cpp](../../src/localstore/incremental/JasmineGraphIncrementalLocalStore.cpp) (line 49) |
| Text that is embedded for a node | same file, line 466 |
| Queueing a type for embedding | same file, line 406 |
| Background embedding thread (batches of 64) | same file, lines 95–180 |
| Embedding the question | [JasmineGraphInstanceService.cpp](../../src/server/JasmineGraphInstanceService.cpp) (line 6349) |
| Seed search and hop scoring | [SemanticBeamSearch.cpp](../../src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp) (lines 52, 80, 566) |
| Settings (enabled, dimension, model) | [jasminegraph-server.properties](../../conf/jasminegraph-server.properties) (`org.jasminegraph.vectorstore.*`) |
