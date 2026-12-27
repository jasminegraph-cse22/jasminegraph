# GraphRAG Walkthrough: the Radio City Graph

**What JasmineGraph stored for a short text, what GraphRAG retrieves for a question, and why some
answers are right and others wrong**

Based on a live run on 26 Dec 2026: branch `graph_storage` (commit `2025c0b1`), image
`jasminegraph:latest` (18 Nov 2026), 2 workers, `gemma3:4b` and `nomic-embed-text` on Ollama (GPU).
Graph 2 was built from
[tests/integration/graphRAG/KG/gold/radio_city/text.txt](../tests/integration/graphRAG/KG/gold/radio_city/text.txt).
How the graph is built is in [kg-construction-flow.md](kg-construction-flow.md). The bugs referred to
(B3, B4, B5) are in [bugs-found.md](bugs-found.md).

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install the *Markdown Preview Mermaid Support* extension (`bierner.markdown-mermaid`)
> and open the preview with `Ctrl+Shift+V`.

---

## Summary

- **The 713-byte text became 40 edges and 33 nodes**, split over 2 partitions with no cut edges.
- **Only 6 edges carry a `when`.** Most dates became **nodes** (`3 July 2001`, `2001`, `May 2008`, …)
  instead of times on edges. The last sentence (the CEO) never reached the LLM.
- **Retrieval (`sbs`) returns 32 paths with scores in a narrow range of 0.50–0.61.** `graphrag`
  passes the top 10 to the LLM.
- **Results:** 1 correct, 1 partly correct and 3 wrong out of 5 questions. Every failure traces back
  to how dates and sentences were stored: lost, stored as nodes, or attached to the wrong subject.
  This is the baseline the temporal store is meant to improve.

---

## 1. The source text

```text
Radio City is India's first private FM radio station and was started on 3 July 2001.
It broadcasts on 91.1 (earlier 91.0 in most cities) megahertz from Mumbai (where it was started in 2004),
Bengaluru (started first in 2001), Lucknow and New Delhi (since 2003).
It plays Hindi, English and regional songs.
It was launched in Hyderabad in March 2006, in Chennai on 7 July 2006 and in Visakhapatnam October 2007.
Radio City recently forayed into New Media in May 2008 with the launch of a music portal - PlanetRadiocity.com
that offers music related news, videos, songs, and other music-related features.
The Radio station currently plays a mix of Hindi and Regional music.
Abraham Thomas is the CEO of the company.
```

It has eight dated facts, which makes it a small but good test of temporal handling.

---

## 2. What was stored (`cypher`)

### 2.1 How to read the `cypher` output

```
cypher → Graph ID: 2 → Input query : MATCH (n)-[r]-(m) RETURN n,r,m
```

Each line is one edge:

```json
{"n": {"id":"0","label":"Organization","name":"Radio City","partitionID":"0"},
 "r": {"id":"23","type":"launchedIn","when":"2006","where":"India"},
 "m": {"id":"20","label":"Place","name":"Hyderabad","partitionID":"0"}}
```

| Field | Meaning |
|---|---|
| `n`, `m` | Source and destination node. `n` → `m` is the direction the LLM gave. |
| `id` | Node or edge ID. Edge IDs come from `subject_predicate_object`, so repeated mentions of a fact share one ID. |
| `label` | Entity type from the LLM (`Organization`, `Place`, `Date`, …) |
| `name` | Entity text |
| `partitionID` | The partition (and so the worker) holding this copy of the node |
| `type` | Relationship (the predicate) |
| `when`, `where` | Present only if the LLM gave them; free text |

The query returned **42 lines for 40 distinct edges**. Edge 24 is listed twice, and edge 5 is stored as
two relation records (one plain, one with `when: earlier`), because two mentions of the same fact
became two native-store relations with the same edge ID.

### 2.2 The stored graph

Red nodes are dates or years stored **as nodes**. Edge labels show `type`, and `when / where` when present.
Nodes in both partitions appear once in each box.

```mermaid
flowchart LR
    classDef date fill:#fde2e2,stroke:#c0392b,color:#000
    classDef shared fill:#fff4d6,stroke:#b7950b,color:#000

    subgraph P0["Partition 0 — worker 1 (port 7782) — 21 nodes, 24 edges"]
        direction LR
        a0["Radio City"]
        a1["FM radio station"]
        a2["India"]
        a3["private"]
        a4["3 July 2001"]:::date
        a19["planetRadiocity.com"]:::shared
        a20["Hyderabad"]
        a26["7 July 2006"]:::date
        a27["Chennai"]
        a28["Visakhapatnam"]
        a29["2007"]:::date
        a30["May 2008"]:::date
        a31["New Media"]
        a15["Hindi"]
        a18["regional songs"]
        a16["music"]:::shared
        a32["Regional music"]
        a10["Bengaluru"]:::shared
        a13["New Delhi"]:::shared
        a8["startingPoint"]:::shared
        a9["city"]:::shared

        a0 -->|isA| a1
        a0 -->|locatedIn| a2
        a0 -->|status| a3
        a0 -->|startDate| a4
        a4 -->|startDate| a0
        a0 -->|company| a19
        a0 -->|"launchedIn · 2006 / India"| a20
        a0 -->|"launchedOn · 2006 / India"| a26
        a26 -->|date| a27
        a29 -->|startDate| a28
        a30 -->|startDate| a0
        a0 -->|entered| a31
        a0 -->|"currentlyPlays · Current"| a15
        a0 -->|"currentlyPlays · Current"| a32
        a15 -->|genre| a16
        a18 -->|genre| a16
        a27 -->|locationType| a8
        a27 -->|locationType| a9
        a28 -->|locationType| a8
        a28 -->|locationType| a9
        a10 -->|locationType| a8
        a10 -->|locationType| a9
        a13 -->|locationType| a8
        a13 -->|locationType| a9
    end

    subgraph P1["Partition 1 — worker 0 (port 7780) — 18 nodes, 16 edges"]
        direction LR
        b5["91.1"]
        b6["91.0"]
        b7["Mumbai"]
        b11["2001"]:::date
        b14["2003"]:::date
        b10["Bengaluru"]:::shared
        b13["New Delhi"]:::shared
        b12["Lucknow"]
        b8["startingPoint"]:::shared
        b9["city"]:::shared
        b17["English"]
        b16["music"]:::shared
        b19["PlanetRadiocity.com"]:::shared
        b21["music portal"]
        b22["music related news"]
        b23["videos"]
        b24["songs"]
        b25["music-related features"]

        b5 -->|"frequency (+ copy: earlier / cities)"| b6
        b6 -->|frequency| b5
        b5 -->|"broadcastFrom · 2004 / India"| b7
        b6 -->|"broadcastFrom · 2004 / India"| b7
        b7 -->|locationType| b8
        b7 -->|locationType| b9
        b12 -->|locationType| b8
        b12 -->|locationType| b9
        b11 -->|startDate| b10
        b14 -->|startDate| b13
        b17 -->|genre| b16
        b19 -->|type| b21
        b19 -->|offers| b22
        b19 -->|offers| b23
        b19 -->|offers| b24
        b19 -->|offers| b25
    end
```

### 2.3 What the stored graph shows

| Observation | Example | Effect on GraphRAG |
|---|---|---|
| **Dates stored as nodes, not times** | `Radio City → startDate → 3 July 2001`, `2001 → startDate → Bengaluru`, `May 2008 → startDate → Radio City` | Dates cannot be compared or filtered. A date node looks similar to any question mentioning dates, so it crowds the retrieval results. |
| **A fact split across a date node** | `Radio City → launchedOn → 7 July 2006 → date → Chennai` | "Launched in Chennai on 7 July 2006" survives only as two edges joined by a date node |
| **Only 6 edges have `when`** | `launchedIn Hyderabad` (2006), `broadcastFrom Mumbai` (2004, twice), `launchedOn` (2006), `currentlyPlays` (Current, twice) | The other dated facts were lost when the LLM wrote `null` (B3), or came back as date nodes on retry |
| **`when` is free text** | `2006`, `2004`, `Current`, `earlier` | No common format: "Current" and "earlier" are not dates |
| **The CEO sentence is missing** | No `Abraham Thomas` node | The chunker dropped the file's last line (B4) |
| **Wrong labels** | `Bengaluru`, `New Delhi` and `Visakhapatnam` labelled `Date` in some places | The LLM gave the object type of a date edge to the city |
| **Nodes copied into both partitions** | `Bengaluru`, `New Delhi`, `city`, `startingPoint`, `music`, `PlanetRadiocity.com` | Each partition keeps copies of the nodes its edges touch, which is why there are **0 cut edges**. Copies can disagree (`planetRadiocity.com` / `Organization` in p0, `PlanetRadiocity.com` / `Website` in p1). |
| **Repeated facts** | `91.1 → frequency → 91.0` stored twice under edge ID 5 | Two mentions became two relation records |

---

## 3. What GraphRAG does with a question

```mermaid
flowchart LR
    Q["Question"] --> PL["① Planner LLM<br/>splits into objectives<br/>(here: 1 objective)"]
    PL --> S0["② SBS on worker 0<br/>(partition 1)"]
    PL --> S1["② SBS on worker 1<br/>(partition 0)"]
    S0 --> MG["③ Merge, sort by score,<br/>keep top 10"]
    S1 --> MG
    MG --> RS["④ Responder LLM<br/>question + 10 paths"]
    RS --> A["Answer"]
```

1. **Planner** ([Planner.cpp](../src/rag/agent/Planner.cpp)): an LLM call that turns the question into
   one or more search objectives. It has no time field (`SBSObjective` has only `id`, `query` and
   `searchType`).
2. **Semantic Beam Search (SBS)** on every worker
   ([SemanticBeamSearch.cpp](../src/query/processor/nlp/semanticbeamsearch/SemanticBeamSearch.cpp)):
   finds seed nodes whose embeddings are close to the objective, then walks outwards up to
   **3 hops**, keeping the best **7 paths** (beam width) at each step. Every edge property, `when`
   included, is copied into the path.
3. **Merge** ([JasmineGraphInstanceService.cpp:~6516-6524](../src/server/JasmineGraphInstanceService.cpp)):
   all workers' paths are sorted by score and **only the top 10** are kept.
4. **Responder** ([Responder.cpp](../src/rag/agent/Responder.cpp)): an LLM call with the question
   and the 10 paths as JSON.

`sbs` runs step 2 for one query and prints all paths. `graphrag` runs all four steps.

---

## 4. What retrieval returned (`sbs`)

### 4.1 How to read the `sbs` output

```
sbs → Graph ID: 2 → Input query : When was Radio City launched in Chennai?
```

Each line is one path:

```json
{"hop":2,
 "pathObj":{"pathNodes":[{"name":"Radio City",…},{"name":"7 July 2006",…}],
            "pathRels":[{"direction":"right","id":"29","type":"launchedOn","when":"2006","where":"India"}]},
 "score":0.5908}
```

| Field | Meaning |
|---|---|
| `pathNodes` | The nodes along the path, in walking order |
| `pathRels` | The edges between them, with all their properties (`type`, `when`, `where`) |
| `direction` | `right`: the edge points forward (previous node → next node). `left`: it points back (next node → previous node). |
| `hop` | The beam-search step that produced the path. `1` is a seed node with no edge yet. |
| `score` | Semantic similarity between the question and the path. Higher is better. |

### 4.2 The top 10 (what the responder saw)

The question returned 32 paths. These are the 10 that `graphrag` passes on. ★ marks the two paths
that together contain the answer.

| Rank | Score | Path | `when` on the path |
|---|---|---|---|
| 1 | 0.613 | `planetRadiocity.com` (seed only) | — |
| 2 | 0.605 | `Radio City` ← startDate ← `May 2008` | — |
| 3 | 0.605 | `Radio City` ← startDate ← `3 July 2001` | — |
| 4 | 0.605 | `Radio City` → startDate → `3 July 2001` | — |
| ★5 | 0.595 | `Chennai` ← date ← `7 July 2006` | — |
| 6 | 0.594 | `Radio City` → company → `planetRadiocity.com` | — |
| ★7 | 0.591 | `Radio City` → launchedOn → `7 July 2006` | 2006 / India |
| 8 | 0.589 | `Radio City` → locatedIn → `India` | — |
| 9 | 0.585 | `Radio City` → launchedIn → `Hyderabad` | 2006 / India |
| 10 | 0.583 | `Radio City` → status → `private` | — |

```mermaid
flowchart LR
    classDef date fill:#fde2e2,stroke:#c0392b,color:#000
    classDef hit fill:#d5f5e3,stroke:#1e8449,color:#000

    Q(["When was Radio City<br/>launched in Chennai?"])

    subgraph R5["★ rank 5 · 0.595"]
        c5["Chennai"]:::hit
        d5["7 July 2006"]:::date
        d5 -->|date| c5
    end
    subgraph R7["★ rank 7 · 0.591"]
        r7["Radio City"]:::hit
        d7["7 July 2006"]:::date
        r7 -->|"launchedOn · 2006"| d7
    end
    subgraph NOISE["ranks 2–4 · 0.605 (date nodes)"]
        r2["Radio City"]
        m2["May 2008"]:::date
        j2["3 July 2001"]:::date
        m2 -->|startDate| r2
        r2 -->|startDate| j2
    end
    subgraph R9["rank 9 · 0.585 (other city)"]
        r9["Radio City"]
        h9["Hyderabad"]
        r9 -->|"launchedIn · 2006"| h9
    end

    Q -.-> R5
    Q -.-> R7
    Q -.-> NOISE
    Q -.-> R9
```

### 4.3 What the retrieval shows

- **The answer is spread over two paths.** No single path says "Radio City launched in Chennai on
  7 July 2006". The responder must join rank 5 and rank 7 through the shared node `7 July 2006`.
  It did, but this depends on luck.
- **Date nodes crowd the top.** Ranks 2–4 are date nodes (`May 2008`, `3 July 2001`) that score
  higher than the answer, because a "When …?" question is close to any date in embedding space.
- **Scores barely separate.** All 10 lie between 0.583 and 0.613, so a small change in wording can
  swap which facts make the cut.
- **The top result is unrelated** (`planetRadiocity.com` on its own).
- **Nothing filters by time.** Rank 9 (Hyderabad, 2006) sits next to the answer with the same year,
  and the responder has to tell them apart from text alone.
- **Each question retrieves its own paths.** The ranking above is for the Chennai question only. For
  the two wrong answers in §5, the retrieval was checked separately (§4.4).

### 4.4 Retrieval for the two wrong answers

**"When did Radio City start broadcasting in Mumbai?"** The right edge is ranked **first**, but its
subject is the frequency `91.0`, not `Radio City`:

| Rank | Score | Path |
|---|---|---|
| 1 | 0.635 | `91.0` → broadcastFrom · **2004** → `Mumbai` |
| 2 | 0.617 | `planetRadiocity.com` (seed only) |
| 3–4 | 0.601 | `91.0` → frequency → `91.1` → broadcastFrom · 2004 → `Mumbai` |
| 5–7 | 0.600 | `Radio City` ↔ startDate ↔ `3 July 2001` / `May 2008` |
| 8–10 | 0.585–0.587 | Radio City company / FM radio station / locatedIn India |

The responder answered "3 July 2001". It had the 2004 edge but did not connect a frequency to
"Radio City started broadcasting", and used Radio City's own start date instead. The fact was
retrieved but represented badly: the text says *Radio City* started in Mumbai in 2004, and the
graph says *91.0* broadcasts from Mumbai.

**"Which city did Radio City start in first?"** The answer (`2001 → startDate → Bengaluru`) is not
in the top 14. The top 10 are Radio City's own date edges (`3 July 2001`, `May 2008`), its other
facts, and `launchedIn · 2006 → Hyderabad` at rank 8, which is the city the responder named.
Nothing in the graph lets it compare "2001" with "2006": both are text, and one is a node.

---

## 5. Questions and answers

| Question | Answer | Correct answer | Result | Why |
|---|---|---|---|---|
| When was Radio City launched in Chennai? | "7 July 2006 in Chennai" | 7 July 2006 | ✅ | Joined from ranks 5 and 7 (§4.2) |
| Who is the CEO of Radio City? | "The data does not contain the CEO" | Abraham Thomas | ❌ | The sentence was never extracted (B4) |
| Where did Radio City launch in 2006? | "Hyderabad" | Hyderabad and Chennai | ⚠️ | Only Hyderabad's edge has `when=2006`; Chennai's date is on a date node |
| Which city did Radio City start in first? | "Hyderabad in 2006" | Bengaluru (2001) | ❌ | `2001 → Bengaluru` is a date node outside the top 10; years can't be compared (§4.4) |
| When did it start broadcasting in Mumbai? | "3 July 2001" | 2004 | ❌ | The `2004` edge was ranked first, but on `91.0`, not `Radio City`; the LLM used Radio City's own start date instead (§4.4) |

Each answer took about 12 s (two LLM calls plus SBS). The `graphrag` LLM runner must be
`http://ollama:11434` **without** `:1`, or every answer fails (B5).

---

## 6. What this means for the temporal design

| Failure seen here | Fix in the plan |
|---|---|
| Dates dropped when the LLM writes `null` | B3 fix: keep the triple, treat `null` as "not given" |
| Sentences lost by the chunker | B4 fix |
| Dates stored as nodes instead of times | Prompt rules plus a normaliser that turns `when` into a day number on the edge (T5, [temporal-store-design.md §3.6](temporal-store-design.md#36-ingestion)) |
| `when` in free text (`Current`, `earlier`) | The same normaliser, with "time unknown" for text it can't parse |
| Retrieval can't filter or rank by time | A time field in the planner plus a lifespan check after SBS ([temporal-store-design.md §3.7](temporal-store-design.md#37-reading)) |
| Facts from different times combined into one answer | The lifespan check drops paths not valid at the asked time |

These five questions, with the answers above, make a simple **baseline**: re-run them after each
fix and compare.

---

## Appendix: commands to reproduce

```text
telnet localhost 7777

lst                                   # graph 2 must show "op"

cypher                                # the stored graph
2
MATCH (n)-[r]-(m) RETURN n,r,m

sbs                                   # retrieval only, no LLM
2
When was Radio City launched in Chennai?

graphrag                              # full question answering
2
When was Radio City launched in Chennai?
http://ollama:11434                   # no ":1" here
ollama
gemma3:4b
```
