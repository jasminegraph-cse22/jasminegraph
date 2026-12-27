# Temporal GraphRAG on JasmineGraph: Real-World Use Cases

**Where a time-aware knowledge graph pays off, why our storage design fits, and where it would
have to change**

Written 10 Dec 2026. Companion to:

- [graph-structures.md](graph-structures.md): what the engine can store today and what is cheap
  to add (items T0–T5);
- [discussion-summary.md](discussion-summary.md): the design discussion, including the
  decision to keep normalised time **only** in the temporal store (option 2, §7).

Facts about other systems come from their own papers or documentation, read on 10 Dec 2026.
Numbers quoted are the authors' own results, not re-measured by us. Every source is listed in
[References](#references).

> **Viewing the figures.** The diagrams are Mermaid. GitHub renders them automatically.
> In VS Code, install *Markdown Preview Mermaid Support* (`bierner.markdown-mermaid`) and open
> the preview with `Ctrl+Shift+V`.

---

## Summary

- **The problem is real and measured.**
  - Across 12 LLMs, accuracy drops by up to 31 % on facts that change over time
    ([evolveQA](#r-evolveqa)).
  - Outdated documents in a RAG corpus lower accuracy even when the current document is also
    retrieved ([HoH](#r-hoh)).
  - LLMs get confused when several versions of a fact are in the prompt
    ([Temporal-conflict QA](#r-tcqa)).
- **Other temporal GraphRAG systems exist, and none partitions the graph itself.**
  - Zep/Graphiti, TG-RAG, DyG-RAG and T-GRAG keep time *inside* the fact record (on the edge, or
    as a fourth tuple element).
  - They run on one machine or on a graph database. Neo4j's Infinigraph (2025.12) can shard
    *properties* across machines, but it keeps the graph *structure* in one shard.
  - Most store time as a single point, not an interval. Only Zep ends facts.
- **Our design (option 2) splits the fact from its time:**
  - The **native store** keeps the fact and its evidence: raw `when`/`where` text and source.
  - The **temporal store** is the only holder of normalised time: one lifespan per
    `(source, type, target)`, kept as "added" and "ended" bitmaps.
  - **GraphRAG** retrieves paths by meaning first, then looks up a lifespan for each edge on
    the path.
- **Why that fits temporal GraphRAG:**
  - It checks that **every hop of a path was true at the same time**. Timeless GraphRAG gets this
    wrong, and vector RAG cannot do it at all.
  - It gives the LLM **one resolved timeline plus quoted evidence**, instead of conflicting
    mentions.
  - It keeps **full history** for "as of" questions and audits.
  - It replays the **whole graph as of a date** for algorithms such as BFS and PageRank.
  - It can **scale out** with JasmineGraph's partitions. That only matters for large
    **structured** data, though: graphs extracted from text by an LLM stay small, because
    extraction cost limits corpus size (§8.1).
- **Best-fitting use cases**, in ranked order:
  1. Corporate ownership and control (KYC, beneficial ownership, sanctions screening);
  2. company timelines from reports and transcripts (best text case), and news and geopolitical
     events (best scale case);
  3. cyber threat intelligence, and supply-chain risk.
- **Use cases that need storage changes beyond the plan:**
  - bitemporal "what did we know, and when" (audit, agent memory);
  - fuzzy dates from text;
  - n-ary events;
  - conflicting sources;
  - fine-grained clock time;
  - versioned node text (law).

  §7 says which ones a temporal GraphRAG actually *needs*.
- **Recommendation:** a **company-intelligence graph**. It combines registry ownership data, whose
  start and end dates serve as ground truth, with news and filings run through the KG
  builder. It covers every question type in §4 and has free data.
  - The registry is loaded **at full size** (millions of records, no LLM) to show scaling.
  - The text layer stays small, to show temporal KG construction.
  - §8 gives the evaluation plan, including a scale experiment against a single Neo4j instance.

---

## 1. Our design in one page

### 1.1 Where each kind of information lives

```mermaid
flowchart LR
    subgraph SRC["Sources"]
        TXT["Text<br/>news, filings, reports"]
        REG["Structured records<br/>registers, feeds"]
    end

    subgraph ING["Ingestion"]
        KG["KG builder<br/>LLM tuples + entity resolution"]
        TI["TemporalIngestor (T5)<br/>normalise when → day bucket<br/>start or end event"]
    end

    subgraph PART["Every partition"]
        NAT["Native store<br/>fact + raw when/where + source"]
        TMP["Temporal store<br/>(src, type, dst) → added / ended bitmaps"]
        VEC["Vector store<br/>node + edge-type embeddings"]
    end

    TXT --> KG
    KG --> NAT
    KG --> TI
    REG -->|"Kafka JSON with event time"| NAT
    REG --> TI
    TI --> TMP
    NAT --> VEC
```

| Store | Holds | Granularity | Answers |
|---|---|---|---|
| Native | The fact (`Alice -worksFor-> Acme`), raw `when` / `where` text, source document | One edge per **mention** | "What is connected?", and the quotes for the answer |
| Temporal | The fact's lifespan: the days it started and ended | One key per **fact** | "When?", "As of?", "What changed?", the graph as of a date |
| Vector | Embeddings of nodes and edge types | Per node or type | "Which part of the graph is this question about?" |

The design needs these planned items (details in
[graph-structures.md §3](graph-structures.md#3-what-is-cheap-to-add-the-temporal-trade-off)):

| Item | What it adds |
|---|---|
| **T1** | Snapshots are the data's own dates (day buckets), not arrival windows |
| **T2** | `worksFor` and `sues` between the same pair are separate facts |
| **T4** | Facts can end and restart (two bitmaps per key) |
| **T5** | The KG builder writes to the temporal store |

Plus two changes on the RAG side: a **time field in the plan**, and a **lifespan lookup** after
Semantic Beam Search (SBS).

### 1.2 How a temporal question is answered

```mermaid
flowchart LR
    Q["Question"] --> P["Planner<br/>+ time field<br/>(as of / between / when / latest)"]
    P --> S["Semantic Beam Search<br/>vector seeds + graph walk"]
    S --> PATHS["Short paths of facts<br/>+ raw evidence"]
    PATHS --> L["Lifespan lookup<br/>one key per edge"]
    L --> F["Keep, drop or annotate<br/>each path by the time field"]
    F --> R["Responder LLM<br/>facts + lifespans + quotes"]
```

```mermaid
sequenceDiagram
    actor U as Analyst
    participant P as Planner
    participant S as SBS on workers
    participant T as Temporal store
    participant R as Responder
    U->>P: Who controlled Acme Ltd on 1 March 2019?
    P->>S: entity Acme Ltd, relations owns and controls, as_of 2019-03-01
    S-->>P: 3 paths with 5 distinct facts, each with raw when text and source
    P->>T: lifespan of each of the 5 facts
    T-->>P: intervals per fact
    P->>R: facts alive on 2019-03-01, their lifespans, quoted evidence
    R-->>U: Beta Holdings since Jan 2019, controlled by Person A, with sources
```

**Cost of the lookup.**
- SBS returns a handful of short paths, so a question needs a few lifespan reads, not a
  full-graph scan.
- Each read is one key lookup plus a couple of bitmap operations: the last "added" and the last
  "ended" bit at or before the query day.
- Day buckets over 120 years need about 44 000 snapshot IDs, far inside the 32-bit range of a
  Roaring bitmap.

---

## 2. Why temporal GraphRAG is needed: the evidence

| Study | What it measured | Finding |
|---|---|---|
| [evolveQA](#r-evolveqa) (2025) | 12 LLMs on facts that change vs. facts that don't | Up to **31 % lower** accuracy on changing facts. In 32–45 % of cases a model gave the outdated answer in open form but picked the right option in multiple choice. |
| [HoH](#r-hoh) (2025) | RAG with outdated documents in the corpus | Outdated text **lowers accuracy even when the current text is also retrieved** |
| [Temporal-conflict QA](#r-tcqa) (2025) | LLMs given several versions of a fact | Models are misled by mixed versions; **organising facts by time** helps |
| [TimeQA](#r-timeqa) (NeurIPS 2021) | Questions whose answer flips when the date flips | Best model 46 % vs humans 87 % |
| [Microsoft GraphRAG](#r-graphrag) (2024) | Graph-based RAG for whole-corpus questions | A strong non-temporal baseline: time stays inside the text summaries |

### 2.1 Four ways timeless RAG fails

1. **The stale fact wins.** "Who is the CEO?" retrieves a 2019 article that says "CEO John".
2. **Mixed versions.** Three articles give three CEOs, and the LLM picks one or blends them.
3. **False chains.** Two true facts from different years are joined into a path that never
   existed at one moment. This is the failure graphs make *worse*, because traversal happily
   joins them.
4. **Unanswerable "when".** "When did Alice work for Acme?" needs start and end dates that the
   graph never stored.

### 2.2 The false chain, with a worked example

A bank asks: *"Was Company X controlled by a sanctioned person?"*

```mermaid
flowchart LR
    P["Person P<br/>(sanctioned 2012–now)"] -->|"owns<br/>2010–2014"| H["Holding H"]
    H -->|"owns<br/>2018–now"| X["Company X"]
```

A timeless graph finds the path `P → H → X` and answers **yes**. The lifespans say otherwise:

```mermaid
gantt
    title Lifespans of the facts on the path
    dateFormat YYYY
    axisFormat %Y
    section Path hops
    P owns H        :a1, 2010, 2014
    H owns X        :a2, 2018, 2026
    section Status
    P sanctioned    :a3, 2012, 2026
```

`P owns H` ended four years before `H owns X` began, so P **never** controlled X through H. The
answer is **no**, and the edges show why: the history is evidence, not a match.

Our lifespan lookup catches this: a path is kept only if **every hop is alive on a common day**,
and the answer gives that overlap.

- In this example the overlap is empty.
- If H had owned X from 2013, the overlap would be 2013–2014, and the answer would be "yes, in
  2013–2014".

---

## 3. The landscape: how other systems store time

| System | Domain | Where time lives | Point or interval | Facts end? | Two time axes? | Backend / scale | Evaluated on |
|---|---|---|---|---|---|---|---|
| [Microsoft GraphRAG](#r-graphrag) | Whole-corpus summaries | Only in text | — | — | — | Files and LLM summaries | Podcast and news corpora |
| [Zep / Graphiti](#r-zep) | Agent memory | On each edge: `t_valid`, `t_invalid` + `t'_created`, `t'_expired` | Interval | Yes: invalidated, kept | **Yes** (bitemporal) | Neo4j in the paper; Graphiti also supports FalkorDB, Kuzu and Amazon Neptune. No partitioning of its own | DMR, LongMemEval |
| [TG-RAG](#r-tgrag) | Finance transcripts | Quadruple `(v1, v2, e, τ)` + a year→quarter→month→day time tree | Point | No (all kept) | No | Not stated | ECT-QA (earnings calls) |
| [DyG-RAG](#r-dygrag) | General temporal QA | "Event units" with one timestamp; an interval is indexed by its start | Point | Not discussed | No | NetworkX + NanoVectorDB, one machine | TimeQA, TempReason, ComplexTR |
| [T-GRAG](#r-tgrag2) | Corporate reports | "Time-stamped, evolving graph" (abstract only) | Not checked | Not checked | Not checked | Not checked | Time-LongQA (annual reports) |
| [SAT-Graph RAG](#r-satgraph) | Law | Versioned, dated "Expressions" of each legal component | Version validity | Yes (repeal) | No | Not checked | Brazilian Constitution |
| [Registry GraphRAG](#r-shab) (ETH Zurich) | **Company registry** | Dated publication events linked to each company (`HAS_EVENT`); no validity periods on roles or stakes found | Point (event date) | Not modelled as intervals | No | Neo4j, one 16 GB machine; 5.2 M nodes, 4.7 M edges | 60 + 300 questions incl. "temporal history"; correctness 0.83 vs 0.26 for flat retrieval |
| [KYC Graph RAG](#r-kycrag) | **KYC / AML** | Only on transactions (dates, look-back windows); ownership and sanctions links carry no validity dates, and updates overwrite (MERGE) | Point (transaction date) | No | No | Neo4j; synthetic, ~10 K customers | 200 generated questions, RAGAS metrics |
| [AeonG](#r-aeong) (not RAG) | Temporal graph DB | Current store + history store, anchor + delta versions | Interval | Yes | No | Memgraph, one machine | Up to 5.73× less storage and 2.57× faster temporal queries than earlier approaches |
| [XTDB](#r-xtdb) (not graph) | Bitemporal SQL DB | Every row: valid time + system time | Interval | Yes | **Yes** | Standalone database | — |
| **JasmineGraph (planned)** | Temporal KG + RAG | **Separate store**: `(src, type, dst)` → added / ended day bitmaps | Many intervals per fact | Yes (T4) | One today (C1 adds the second) | **Partitioned across workers** | §8 |

### 3.1 What we take from this

- **No other temporal GraphRAG partitions the graph itself.**
  - Every system we found runs on one machine, or leaves scaling to its graph database.
  - The databases differ in what they split. Neo4j's Infinigraph ([I1](#r-infinigraph),
    available since 2025.12) shards **properties** across machines but keeps the **graph
    structure** in a single "graph shard".
  - JasmineGraph splits the **structure itself** across workers (METIS, FENNEL or hash), and each
    partition has its own native, temporal and vector store.
  - That is a real differentiator, but only for graphs large enough to need it, and only if we
    measure it (§8.1, §8.4).
- **Most systems store a point, not an interval.**
  - DyG-RAG reduces an interval to its start, and TG-RAG keeps a single `τ`.
  - Such systems cannot answer "When did Alice work for Acme?" or check that two facts overlapped.
  - Zep stores intervals. Our T4 bitmaps store **several** intervals per fact (join, leave,
    rejoin) under one key.
- **Everyone else stores time inside the fact.** That is simple, but each mention carries its own
  copy of the date, and copies disagree. We keep one normalised lifespan per fact and leave the
  mentions as evidence. That is exactly the "organise facts by time" fix that
  [Temporal-conflict QA](#r-tcqa) recommends.
- **Snapshot + delta is a proven storage idea.** AeonG's anchor+delta design (VLDB 2024) is
  the same idea as JasmineGraph's snapshot windows + delta files. We are not inventing an untested
  format.
- **Zep shows the value of a second time axis.** We do not have one yet (§7, C1).
- **Retrieval stays time-free; time is applied exactly afterwards.**
  - DyG-RAG mixes a time encoding into the text embedding, so time matching becomes fuzzy.
  - We keep semantic search time-free and then apply the date exactly. A fact alive on
    2019-03-01 is in; a fact that ended on 2019-02-28 is out.
  - The trade-off: we cannot rank by "roughly the right time".

---

## 4. Temporal question types and how our stores answer them

Every use case in §5 is described with these question types.

| | Type | Example | Store work | Timeless GraphRAG |
|---|---|---|---|---|
| **Q1** | As of | "Who owned Acme on 1 March 2019?" | Path from native; alive check on day *d* | Mixes all owners ever |
| **Q2** | When / how long | "When did Alice work for Acme?" | Lifespan intervals of one key | Only if a mention says so |
| **Q3** | Order | "Did the CFO leave before the profit warning?" | Compare start/end days of two keys | LLM guesses from text |
| **Q4** | What changed | "What changed in Acme's ownership in 2020–2022?" | Bits added or ended between two days, for keys around a node | Not possible |
| **Q5** | Time-consistent path | "Was X controlled by a sanctioned person while it supplied Y?" | Path + intersect the lifespans of every hop | **False chains** (§2.2) |
| **Q6** | Graph as of a date | "Which supplier was most central in 2021?" | Replay snapshot *S*, then HistoryBFS / HistoryPageRank | Not possible |
| **Q7** | Latest | "Who is the CEO now?" | Keys alive on the last day | Stale facts may win |

**Q5 and Q6 are where a graph and time together beat anything else.**
- A vector store has no paths.
- A timeless graph has paths but no lifespans.
- A temporal KG without RAG has no natural-language entry point.

The use cases below are ranked mostly by how much they depend on Q4–Q6.

---

## 5. Use cases

### 5.0 Overview

| | Use case | Temporal pattern | Key questions | Open data | Fit after plan | Verdict |
|---|---|---|---|---|---|---|
| U1 | Corporate ownership and control (KYC, sanctions) | Start / end, rejoin, % changes | Q1, Q4, **Q5** | Yes | High | **Top pick** |
| U2 | Company timelines from reports / transcripts | Dated events + roles | Q2, Q3, Q5 | Yes | High | Strong; less novel |
| U3 | Supply-chain risk | Start / end, multi-tier | **Q5, Q6** | Scarce | High | Good if data is found |
| U4 | Cyber threat intelligence | First / last seen, reuse | Q2, Q4, Q5 | Yes | High | Strong alternative |
| U5 | News and geopolitical events | Point events, many actors | Q2, Q3 | Yes | Medium | Use as a benchmark |
| U6 | Agent / enterprise memory | Facts replaced over time | Q1, Q7 | Yes | Medium | Incumbent (Zep) |
| U7 | Clinical patient timelines | Start / stop in hours, n-ary | Q1, Q5 | Credentialed | Low | Motivating, risky |
| U8 | Law "as of a date" | Text versions | Q1 | Varies | Low | Needs node versioning |
| U9 | IT operations (AIOps) | Topology drift | Q1, Q6 | Mostly private | High | Data is the blocker |
| U10 | Research literature | Grow-only | Q6 | Yes | Fits today | Low temporal novelty |

---

### 5.1 U1. Corporate ownership and control (KYC, beneficial ownership, sanctions)

**Problem.**
- Banks must know who **ultimately** owns or controls a customer company, often through several
  layers of holdings, and screen those people against sanctions lists.
- The answer depends on **the date**: the date of onboarding, of a payment, or of a regulator's
  question.
- The industry treats this as a graph problem with time attached. Examples:
  - Neo4j's KYC write-up is titled *"Can you see when the owners change?"* ([N1](#r-neo4jkyc));
  - OpenCorporates argues that legal-entity knowledge graphs need a validity timestamp and
    traceability on every fact ([N2](#r-opencorp));
  - OpenSanctions' `sanction.control` follows ownership, directorship and membership chains to
    designated entities ([N3](#r-ossc)).

**Questions.**
- Q1: "Who controlled Acme Ltd on the day we onboarded it?"
- Q5: "Was Acme controlled by a sanctioned person when it received this payment?"
- Q4: "What changed in Acme's ownership since onboarding?"
- Q2: "How long has Person A been a director of companies in this group?"
- Q7: "Who is the beneficial owner now?"

**Data (free).**

| Source | What it gives |
|---|---|
| [UK Companies House PSC register](#r-psc) (bulk) | Persons with significant control, with `notified_on` and `ceased_on` |
| [OpenSanctions](#r-osent) | FollowTheMoney `Ownership` and `Directorship` entities with start / end dates ([N4](#r-ftm)); sanction dates |
| [ICIJ Offshore Leaks](#r-icij) | Officer–entity relationships, with start / end dates in common imports |
| News, press releases | Text for the KG builder |

**Mapping to our stores.**

```mermaid
flowchart LR
    subgraph REG["Registry rows (structured)"]
        R1["PSC: Person A → Beta Holdings<br/>notified 2017-05-02, ceased —"]
        R2["Ownership: Beta → Acme 60 %<br/>2019-01-15 → —"]
    end
    subgraph TXT["News (text)"]
        T1["'Person A took control of Beta in spring 2017'"]
    end
    R1 -->|"Kafka, event time"| TS["Temporal store<br/>(A, controls, Beta): added 2017-05-02<br/>(Beta, owns, Acme): added 2019-01-15"]
    R2 -->|"Kafka, event time"| TS
    T1 -->|"constructkg + T5"| NS["Native store<br/>(A)-[controls {when:'spring 2017', src:news-12}]->(Beta)"]
    R1 --> NS
    R2 --> NS
```

**Why our design fits:**
1. **Q5 is the core question**, and it is exactly the per-edge lifespan check. Ownership chains
   are short, so it costs a few bitmap reads.
2. **Audit needs the past, not just the present.** The temporal store is grow-only, and "ended"
   is a bit, not a delete. So ownership can be reconstructed as of any day: "show me what it
   looked like at onboarding".
3. **One truth, many witnesses.**
   - The registry date becomes the lifespan.
   - News mentions stay in the native store as quotable evidence ("took control in spring 2017").
   - The Responder can cite both without the LLM having to reconcile dates.
4. **Restarts are normal:** directors leave and return. Several intervals per key handle that;
   a single `valid_from`/`valid_to` property pair cannot.
5. **Scale.** The UK register alone holds 5.48 M companies (end of FYE 2026) and 6.54 M PSC
   appointments (March 2025) ([N7](#r-chstats), [N8](#r-pscpq)). OpenSanctions and ICIJ (over
   810 K offshore entities, [N9](#r-icijabout)) add more. This data arrives **structured**, with
   no LLM step, so it can be loaded at full size. That is where partitioning matters. One machine
   can still hold the UK register alone; several jurisdictions together are a stronger test.

**Closest published work** (read in full or in large part on 11 Dec 2026):

| Work | What it does | What it does not do |
|---|---|---|
| [R1](#r-shab) Capozzi & Helbing (ETH), GraphRAG over the Swiss Official Gazette of Commerce | Real registry: 7 M records (2018–2025) → Neo4j with 5.2 M nodes. Company event history in date order; "temporal history" questions | Roles and stakes are not intervals that end; no "as of" or time-consistent path queries; one machine |
| [R2](#r-kycrag) Nie et al., Graph RAG for KYC due diligence | Ownership, sanctions and PEP links in Neo4j; text-to-Cypher agent; multi-hop "connected to a sanctioned entity" questions | Synthetic data; time only on transactions; ownership has no dates, so "sanctioned *at the time*" cannot be asked |
| Commercial products (Quantexa, Sayari) | GraphRAG-style assistants over very large entity and ownership graphs | Not published; time handling unknown |

So **GraphRAG for ownership and KYC is not new**. What we found no published work doing is:
- ownership and control as **intervals that end and restart**;
- **time-consistent multi-hop checks** (Q5: "controlled by a sanctioned person *while* …");
- measuring **false chains**;
- doing all of this on a **partitioned** store.

That narrower gap is our contribution. R1 and R2 are the related work to beat, and R1's benchmark design is a good model.

**Needs:**
- **Planned:** T1, T2, T4, T5.
- **T3:** ownership percentage bands change over time.
- **C1 (audit):** "what did we know at onboarding".
- **C5 (conflicts):** the registry and news disagree.

**Watch out:**
- `notified_on` / `ceased_on` are the dates **Companies House was notified**, per its API
  documentation ([N5](#r-chapi)). They lag the real change, which is a natural reason for C1.
- One person can have several active PSC entries ([N6](#r-pscdup)). Entity resolution must use
  company numbers and IDs, not just names.

---

### 5.2 U2. Company timelines from reports and transcripts

**Problem.**
- Analysts ask how a company's leadership, guidance, products and deals changed over time.
- Reports from different years each describe "the current" state, so plain RAG mixes them.
- Two temporal GraphRAG papers chose this domain:
  - [TG-RAG](#r-tgrag): ECT-QA, 480 earnings-call transcripts, 24 companies, 2020–2024;
  - [T-GRAG](#r-tgrag2): Time-LongQA, corporate annual reports.

**Questions.**
- Q5: "Who was CFO when the 2022 guidance was cut?"
- Q3: "Which acquisitions came before the CEO change?"
- Q4: "How did the segment structure change from 2021 to 2023?"

**Pattern.** Dated events plus roles with start and end. Much of the time is relative
("this quarter", "last year"), so the **document date** must anchor it (fix plan in
[discussion-summary §4.4](discussion-summary.md#44-fix-plan)).

**Why our design fits:**
- The **KG-from-text path is the heart of our system.** T5 makes it temporal.
- The same fact is repeated in every quarterly call. Option 2 turns many mentions into one
  lifespan, while every mention stays as evidence.
- We can compare directly against published numbers: on ECT-QA, TG-RAG reports a correct score
  of 0.599 vs 0.410 for HippoRAG2.

**Needs:**
- **Planned:** T1, T2, T4, T5.
- **C2:** fuzzy phrases ("in the second half").
- Document-date anchoring.

**Watch out:**
- **Novelty is lower**, since published systems already exist. Distinguish ours with Q5/Q6 and
  the single source of truth.
- **Scale is not an argument here.** A few hundred documents give a graph that fits easily on
  one machine (§8.1).
- Check that ECT-QA is publicly released before relying on it.

---

### 5.3 U3. Supply-chain risk

**Problem.**
- Exposure to a disruption depends on **who supplied whom at that time**, often two or three
  tiers away.
- One study argues vector RAG treats each fact as isolated and misses the supplier links that
  carry risk. It feeds the LLM sub-graphs found by traversal, but its edges have no time
  ([S1](#r-scagent)).
- Another uses LLMs to rebuild **temporal** firm networks from web archives (precision 0.92,
  recall 0.65) and studies the chip shortage ([S2](#r-scfirms)).

**Questions.**
- Q5 + Q1: "Which tier-2 suppliers did X depend on during the 2021 chip shortage?"
- Q2 / Q3: "When did X switch from supplier A to B?"
- Q6: "Which firm was the most central supplier in 2021 compared with 2024?" (HistoryPageRank
  already exists.)

**Why our design fits:**
- It is multi-hop and time-bound at once (Q5).
- Whole-graph-as-of-date analytics (Q6) come from snapshot replay, which the existing history
  algorithms already use.
- Supply networks are large, which favours partitioning.

**Needs:**
- **Planned:** T1, T2, T4, T5.
- **T3:** volumes or shares.
- **C4:** disruption events (a fire, a flood) that involve many firms.

**Watch out:**
- Open supplier data is scarce.
- Links extracted from text are incomplete (recall 0.65 above).

---

### 5.4 U4. Cyber threat intelligence (CTI)

**Problem.**
- Threat actors reuse infrastructure and tools; a domain resolves to an IP for a while, then
  moves.
- Analysts ask what was linked to what, **and when**.
- The exchange standard already models this: **STIX 2.1 relationship objects have optional
  `start_time` and `stop_time`** ([X1](#r-stix)).
- Research is already extracting attack knowledge graphs with LLMs, including step-by-step
  temporal attack models ([AttacKG+](#r-attackg)).

**Questions.**
- Q5: "Which campaigns used this IP while it pointed to domain D?"
- Q4: "What techniques has group G added since 2023?"
- Q2: "When was this malware first and last used by G?"

**Why our design fits:**
- STIX `start_time`/`stop_time` map **directly** onto "added" and "ended" bits.
- Infrastructure reuse means **repeated intervals per fact**, which bitmaps store naturally.
- Report text goes through the KG builder, and each claim keeps its report as the source.

**Needs:**
- **Planned:** T1, T2, T4, T5.
- **C5:** vendors disagree.
- **C6:** only if raw logs are ingested (seconds).

**Watch out:** stay at report and intel level, not raw logs.

---

### 5.5 U5. News and geopolitical event timelines

**Problem.**
- Questions about who met, sanctioned or attacked whom, and when.
- Standard data: GDELT and ICEWS. ICEWS has over 5 million events from 2005–2015.
- Benchmarks:
  - [MultiTQ](#r-multitq) has 500 K questions on ICEWS05-15 at year, month and day
    granularity;
  - [CronQuestions](#r-cron) is year-level.
- One study compares graph queries with vector RAG on GDELT ([G1](#r-gdelt)).
- Another argues geopolitical events often involve **many actors**, which strains two-entity
  temporal KGs ([G2](#r-polecat)).

**Fit:**
- Point events are a single "added" bit with no end, which is easy.
- Day buckets match day-level questions.
- **Scale:** GDELT held about 564 M event records and 1.73 B event-mention records in its 2021
  count ([G3](#r-gdeltsize)). It is the largest open dataset in this document, structured, and
  the clearest test of partitioning.

**Gaps:**
- Multi-actor events (C4).
- A bitmap records *whether* something happened on a day, not *how many times*. Counts must come
  from the native store's mention edges.

**Verdict:** best used as an **evaluation benchmark** (MultiTQ through the Kafka path) and a
**scale test** (GDELT), not the headline use case.

---

### 5.6 U6. Long-term agent and enterprise memory

**Problem.**
- Assistants must track facts about users and projects that change: "I moved to Berlin".
- [Zep](#r-zep) built a bitemporal KG on Neo4j for this and reports 71.2 % vs 60.2 %
  (full-context baseline) on LongMemEval with gpt-4o.

**Fit:**
- "Ended" bits are Zep's invalidation.
- Raw text in the native store plays the role of Zep's "episodes".

**Gaps:**
- Needs both time axes (C1).
- Needs message-level time (C6).
- Needs real deletion for personal data (C8).
- Graphs are per user and small, so partitioning matters less.
- A strong open-source incumbent exists ([Graphiti](#r-graphiti)).

**Verdict:** not the main use case, but LongMemEval is a useful **generality test**.

---

### 5.7 U7. Clinical patient timelines

**Problem.**
- Medication starts and stops, diagnoses, labs.
- [CliCARE](#r-clicare) turns long cancer records into patient-specific temporal KGs because LLMs
  reason poorly over long records.
- MIMIC-IV's `prescriptions` table has `starttime` and `stoptime` timestamps on over 17 million
  rows ([M1](#r-mimic)).

**Fit:**
- Intervals map onto start/end bits.
- Q5 has a natural clinical form: "were two interacting drugs active at the same time?"

**Gaps:**
- Hour-level time (C6).
- Dose, route and indication on each fact (C4).
- Lab values are time series (C9, out of scope).
- Credentialed data access and privacy.

**Verdict:** strong motivation for the thesis introduction, but a risky main use case.

---

### 5.8 U8. Law "as of a date"

**Problem.**
- Laws change through amendments, repeals and consolidations.
- [SAT-Graph RAG](#r-satgraph) separates an abstract legal Work from its **versioned, dated
  Expressions** to retrieve the text in force on a date.
- A companion paper calls component-level versioning a prerequisite ([L2](#r-lrmoo)).

**Fit:**
- `amends` and `repeals` edges with lifespans work.
- "Which version applied on day *d*?" is a Q1.

**Gap:** what changes is a **node's text**. Our native store cannot even update a property
today (T0b), let alone keep text versions (C7).

**Verdict:** needs the most storage work of any case.

---

### 5.9 U9. IT operations (AIOps)

**Problem.**
- Root-cause analysis over service-dependency graphs whose topology changes with every
  deployment.
- A 2026 review finds that **73 %** of studies centred on service-dependency graphs do not
  describe how they handle topology drift ([A1](#r-aiops)).
- The same review says plain RAG ignores topology.

**Fit:**
- `dependsOn` and `deployedTo` edges with start/end bits.
- "Topology at incident time" is Q1 / Q6.
- "Blast radius at time T" is HistoryBFS.

**Gaps:**
- Metrics and logs are time series (C9) at second resolution (C6).
- Data is mostly private.

---

### 5.10 U10. Research literature

- Citations and co-authorship only grow, so they fit the temporal store **today**. Replaying
  historical data needs T1.
- The interesting temporal GraphRAG question ("how did the consensus on X change?") needs claims
  that are **superseded**, which means end events (T4) and claim extraction.
- Low novelty for the temporal store itself.

---

## 6. Combining use cases: one company-intelligence graph

U1, U2 and U3 share the same entities (companies and people), so one graph can serve all three
and answer questions none of them can answer alone. It also exercises every part of
JasmineGraph:

- structured ingestion through Kafka;
- KG-from-text through `constructkg`;
- the temporal store;
- the vector store;
- partitioning.

```mermaid
flowchart LR
    A["Person A"] -->|"controls<br/>2017–now"| B["Beta Holdings"]
    B -->|"owns 60 %<br/>2019–now"| C["Acme Ltd"]
    A -->|"directorOf<br/>2016–2019"| C
    C -->|"suppliesTo<br/>2020–2023"| G["Gamma Motors"]
    L["Sanctions list"] -.->|"lists<br/>2021–now"| A
    N1["News, 2022-03:<br/>'Gamma relies on Acme for brake parts'"] -.->|"evidence"| C
```

**Cross-use-case question:** *"Which of Gamma Motors' suppliers were controlled by a sanctioned
person while they were supplying Gamma?"*

| Path | Hop lifespans | Common days | Counts? |
|---|---|---|---|
| A –controls→ Beta –owns→ Acme –suppliesTo→ Gamma, with A listed | 2017–now ∩ 2019–now ∩ 2020–2023 ∩ 2021–now | **2021–2023** | **Yes** |
| A –directorOf→ Acme –suppliesTo→ Gamma, with A listed | 2016–2019 ∩ 2020–2023 ∩ 2021–now | none | No (false chain) |

The answer: *"Yes, Acme Ltd, from 2021 to 2023, through Beta Holdings (60 %, since Jan 2019).
Sources: registry, sanctions list, news of March 2022."*

Timeless GraphRAG would also report the directorship path. Vector RAG would find the news
article but not the ownership chain.

**Data for the combined graph:**

| Layer | Source |
|---|---|
| Ownership, control, directors | UK PSC + OpenSanctions |
| Sanctions with dates | OpenSanctions |
| Leadership and events | Filings, press releases, transcripts (KG builder) |
| Supplier links | Filings and news (KG builder; sparse) |
| Scale layer (optional) | GDELT events that mention the same companies, via Kafka |

The registry and GDELT layers are large and skip the LLM. They show partitioning. The text
layer is small and shows temporal KG construction.

---

## 7. Use cases that need changes to the storage structure

The planned items (T1, T2, T4, T5, and T3 for attributes) cover the core. The changes below go
**beyond** the plan. For each one: which use cases trigger it, and whether a temporal GraphRAG
genuinely **needs** it.

```mermaid
quadrantChart
    title Storage changes beyond the plan
    x-axis Low effort --> High effort
    y-axis Nice to have --> Necessary for temporal GraphRAG
    quadrant-1 Necessary, plan carefully
    quadrant-2 Necessary, do early
    quadrant-3 Optional
    quadrant-4 Out of scope for the FYP
    C2 Fuzzy dates: [0.30, 0.85]
    C5 Source conflicts: [0.25, 0.75]
    C1 Bitemporal: [0.50, 0.65]
    C4 Event nodes and node lifespans: [0.55, 0.60]
    C8 Real deletion: [0.45, 0.30]
    C6 Fine clock time: [0.80, 0.35]
    C7 Versioned node text: [0.85, 0.25]
    C9 Time series values: [0.90, 0.12]
```

### C1. Second time axis: "what did we know, and when?" (bitemporal)

- **Triggered by:**
  - U1 audits ("what did the bank know at onboarding?");
  - U6 agent memory;
  - registry dates that lag reality (§5.1).
- **Why the plan isn't enough:** T1 replaces arrival time with event time, so we lose the record
  of *when we learned* a fact.
- **Change:** keep **today's arrival-time bitmaps** next to the new event-time bitmaps. The
  temporal store already computes arrival snapshots, so this is a second bitmap family per key,
  not new logic. A query then takes two dates: "as of day *d*, as known on day *k*". This is the
  same idea as [Zep](#r-zep) and [XTDB](#r-xtdb).
- **Effort:** medium; changes the file format.
- **Necessary?** For audit-style use cases, **yes**. Otherwise it is a strong stretch goal.

### C2. Fuzzy and uncertain dates

- **Triggered by:** every text use case. LLMs output "early 2000s", "around 1945", "last spring".
- **Why the plan isn't enough:** a bit is either set or not; there is no "maybe".
- **Change:**
  - a third bitmap per key, **"possibly alive"**, alongside "certainly alive";
  - parse fuzzy text with the Library of Congress [EDTF](#r-edtf) conventions (`1945?`
    uncertain, `1945~` approximate), now part of ISO 8601-2.
- **Option 2 already helps:** the raw phrase is kept in the native store, so the Responder can
  say "around 1945 (source wording)" instead of a false exact date.
- **Effort:** low–medium.
- **Necessary?** **Yes** for KG-from-text, or exact-date answers will be confidently wrong.

### C3. Attribute history (planned as T3, listed for completeness)

- **Triggered by:** ownership percentage bands (U1), job titles, risk scores, prices.
- **Necessary?** **Yes for U1**: crossing an ownership threshold is the event that matters.

### C4. Event nodes and node lifespans (n-ary facts)

- **Triggered by:**
  - multi-actor geopolitical events (U5, [G2](#r-polecat));
  - disruption events (U3);
  - prescriptions with dose and route (U7);
  - M&A deals (acquirer, target, price, date).
- **Why the plan isn't enough:**
  - The temporal key is `(src, type, dst)`, so only binary facts have lifespans.
  - Reifying the event as a node with role edges works as a modelling convention today, but the
    **node** itself (a company dissolved, a deal completed) has no lifespan.
  - Research on hyper-relational KGs shows why flattening n-ary facts into triples loses
    information ([StarE](#r-stare)).
- **Change:** allow temporal keys for nodes, `(node, "exists")`, and a modelling rule for event
  nodes.
- **Effort:** medium.
- **Necessary?** For U3/U5/U7, **yes**; for U1/U2, only helpful.

### C5. Conflicting sources

- **Triggered by:** registry vs news (U1), vendor vs vendor (U4), report vs report (U2).
- **Why the plan isn't enough:** there is one lifespan per key, so which source wins?
- **Change:**
  - a source-priority policy inside `TemporalIngestor`, e.g. registry > filing > news, and
    newer > older within the same rank;
  - a per-key **"conflicted" flag** so the Responder can say "sources disagree" and quote both
    from the native store.
- **Effort:** low–medium.
- **Necessary?** **Yes**, as soon as there are two sources.

### C6. Fine-grained clock time

- **Triggered by:** clinical hours (U7), logs (U4, U9), chat messages (U6), payments.
- **Why the plan isn't enough:**
  - Second-level buckets over years produce huge snapshot counts.
  - Replay cost grows with the number of snapshots.
- **Change:** per-graph bucket size, or interval lists instead of bitmaps. This is the
  "continuous-time store" that graph-structures.md marked *not recommended*.
- **Necessary?** **No** for our recommended use cases; days are enough.

### C7. Versioned node text

- **Triggered by:** law (U8), and any changing documents or profiles.
- **Change:**
  - T0b (property update);
  - T3 applied to node text;
  - a Work/Expression model like [SAT-Graph RAG](#r-satgraph).
- **Effort:** high.
- **Necessary?** Only for U8.

### C8. Real deletion

- **Triggered by:**
  - personal data (U6, U7), e.g. erasure requests;
  - wrong LLM extractions that should vanish, not "end".
- **Why the plan isn't enough:** the temporal store is grow-only, and "ended" still means "was
  true".
- **Change:** tombstones + compaction of delta files.
- **Effort:** medium.
- **Necessary?** For personal data, yes. For company data, retract-by-source is enough.

### C9. Numeric time series

- **Triggered by:** lab values, metrics, prices.
- **Change:** don't put them in the graph. Link a node to an external time-series store.
- **Out of scope.**

### Not storage changes (modelling only)

- **Where.** Make places `Location` nodes with `locatedIn` edges. They get lifespans like any
  other fact, with no new storage.
- **Relative time** ("last year"). A pipeline fix: anchor to the document date.

### 7.1 Which use case needs what

✓ = required, (✓) = helpful, blank = not needed.

| | T1 | T2 | T3 | T4 | T5 | C1 | C2 | C4 | C5 | C6 | C7 | C8 |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| U1 Ownership / KYC | ✓ | ✓ | ✓ | ✓ | ✓ | (✓) | ✓ | | ✓ | | | |
| U2 Company timelines | ✓ | ✓ | | ✓ | ✓ | | ✓ | (✓) | ✓ | | | |
| U3 Supply chain | ✓ | ✓ | (✓) | ✓ | ✓ | | ✓ | ✓ | (✓) | | | |
| U4 Threat intel | ✓ | ✓ | | ✓ | ✓ | | ✓ | | ✓ | (✓) | | |
| U5 News / geopolitics | ✓ | ✓ | | | (✓) | | (✓) | ✓ | | | | |
| U6 Agent memory | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | ✓ | | ✓ | ✓ | | ✓ |
| U7 Clinical | ✓ | ✓ | ✓ | ✓ | (✓) | | (✓) | ✓ | | ✓ | | ✓ |
| U8 Law | ✓ | ✓ | ✓ | ✓ | ✓ | | | | | | ✓ | |
| U9 AIOps | ✓ | ✓ | | ✓ | | | | | | ✓ | | |

---

## 8. Choosing the FYP use case

### 8.1 Scale: does the use case need a distributed store?

JasmineGraph's main difference from the systems in §3 is that it partitions the graph. That only
counts if the use case produces a graph large enough to need it.

**Text-only graphs stay small.**
- In GraphRAG, the LLM calls that extract the graph are most of the indexing cost, and they grow
  with corpus size ([P1](#r-grcost), [P2](#r-granalysis)).
- So a text corpus we can afford to run through an LLM gives a graph that fits on one machine.
  TG-RAG's earnings-call set is 480 documents (1.58 M tokens); Zep's DMR benchmark has 60
  messages per conversation.
- Partitioning pays off where **large structured data** enters **without** the LLM, through
  Kafka.

| Use case | Data | Realistic size | Enters via | Needs partitioning? |
|---|---|---|---|---|
| U5 News / geopolitics | GDELT | ~564 M events, ~1.73 B event mentions (2021 count) | Structured | **Yes.** Clearest scale test |
| U1 Ownership / KYC | UK register + OpenSanctions + ICIJ | 5.48 M companies, 6.54 M PSC appointments (UK only); 810 K+ offshore entities | Structured | Large; one machine can still hold the UK alone. Several jurisdictions are a stronger test |
| U10 Research literature | Citation graphs | Large | Structured | Yes, but low temporal novelty |
| U7 Clinical | MIMIC-IV | 17 M+ prescription rows | Structured | Medium–large; access is credentialed |
| U3 Supply chain | Filings, web archives | Medium | Mostly LLM | Sometimes |
| U4 Threat intel | Reports (telemetry would be huge, but see C6) | Small–medium | LLM | Rarely |
| U2 Company timelines | Transcripts, reports | Hundreds of documents | LLM | No |
| U6 Agent memory | Chats | Small per user | LLM | No |

**How other systems scale, compared with JasmineGraph:**

| System | How it scales | What is split |
|---|---|---|
| Zep / Graphiti | Through its database: Neo4j, FalkorDB, Kuzu or Amazon Neptune | Depends on the database |
| Neo4j Infinigraph ([I1](#r-infinigraph), [I2](#r-infiniblog)) | Property sharding, since 2025.12, self-managed only | **Properties** go to property shards; **structure** stays in one graph shard |
| TG-RAG, DyG-RAG | One machine | Nothing |
| **JasmineGraph** | Partitions across workers | **Structure and properties**: each partition has its own native, temporal and vector store; edges that cross partitions go to a central store |

**JasmineGraph's own scaling limits for this design:**
1. **The temporal store is written by the master** (`StreamHandler`), so it does not grow with
   workers. Any scale claim needs it written and served on the workers.
2. **KG construction is limited by the LLM**, not by storage. More partitions do not make
   extraction faster.
3. **Paths that cross partitions** go through the central store for edges between partitions. A
   time-consistent path (Q5) may need lifespan lookups on several partitions.
4. **Concurrent queries.** A University of Moratuwa thesis found JasmineGraph met its
   service-level target only with fewer than 6 concurrent users on a single-host cluster
   ([J1](#r-jgsla)).
5. **No variable-length paths in Cypher**, so ownership chains of unknown depth rely on SBS or
   fixed-length patterns.

**No published head-to-head numbers.** We found no JasmineGraph benchmark against Neo4j or
similar systems. There is a 2020 distributed GCN link-prediction study on JasmineGraph
([J2](#r-jggcn)), but it is not a storage comparison. Ask the supervisors for internal results;
otherwise the scale experiment in §8.4 produces them.

### 8.2 Scoring

Each criterion is scored 1 (poor) to 5 (good):

- **Data:** free, open data.
- **Time:** real start *and* end dates.
- **Text:** needs KG-from-text, which shows off our LLM pipeline.
- **Eval:** ground truth or benchmarks exist.
- **Fit:** works after the planned items, without C-items.
- **New:** how much of the idea is not already published. This is based on targeted searches on
  10–11 December 2026, **not a systematic literature review**, so treat it as provisional.
- **Scale:** realistic data is large enough that partitioning matters (§8.1).

| | Data | Time | Text | Eval | Fit | New | Scale | **Total** |
|---|---|---|---|---|---|---|---|---|
| U1 Ownership / KYC | 5 | 5 | 4 | 4 | 4 | 3 | 4 | **29** |
| U4 Threat intel | 4 | 4 | 5 | 2 | 4 | 3 | 2 | **24** |
| U3 Supply chain | 2 | 4 | 5 | 2 | 4 | 4 | 3 | **24** |
| U2 Company timelines | 4 | 3 | 5 | 5 | 5 | 1 | 1 | **24** |
| U5 News / geopolitics | 5 | 2 | 3 | 5 | 3 | 1 | 5 | **24** |
| U10 Research literature | 5 | 1 | 4 | 2 | 5 | 2 | 4 | **23** |
| U6 Agent memory | 4 | 4 | 5 | 5 | 2 | 1 | 1 | **22** |
| U7 Clinical | 2 | 5 | 3 | 3 | 2 | 3 | 3 | **21** |
| U9 AIOps | 2 | 5 | 2 | 2 | 4 | 3 | 3 | **21** |
| U8 Law | 3 | 4 | 4 | 2 | 1 | 3 | 1 | **18** |

**Why the New scores changed (11 Dec 2026):**
- **U1 dropped from 5 to 3.** GraphRAG over a real company registry ([R1](#r-shab)) and for KYC
  ([R2](#r-kycrag)) is already published. Only the temporal part (§5.1) is still open.
- **U2 dropped from 2 to 1.** Besides TG-RAG and T-GRAG, a 2026 survey of LLM agents for
  financial KGs ([R3](#r-finkgsurvey)) lists more temporal work on company reports, and
  [FinDKG](#r-findkg) builds a timestamped KG from financial news.
- **U5 dropped from 2 to 1.** Temporal KG question answering on ICEWS is an active research
  field with many LLM methods.
- **U3 and U4 are unchanged**, but only targeted searches back them. Temporal supply-chain and
  threat-intel GraphRAG returned nothing; non-temporal GraphRAG for threat intel does exist.

**What the scores show:**
- **U1 stays first (29)** because it is the only case strong on both text and scale, and its
  temporal gap is real.
- Four cases tie for second (24).

```mermaid
quadrantChart
    title Candidate use cases
    x-axis Much extra storage work --> Little extra storage work
    y-axis Weak data and evaluation --> Strong data and evaluation
    quadrant-1 Best FYP candidates
    quadrant-2 Good data but heavy changes
    quadrant-3 Avoid
    quadrant-4 Good fit but hard to evaluate
    U1 Ownership KYC: [0.78, 0.85]
    U2 Company timelines: [0.85, 0.80]
    U4 Threat intel: [0.72, 0.52]
    U3 Supply chain: [0.65, 0.32]
    U5 News events: [0.50, 0.85]
    U6 Agent memory: [0.30, 0.80]
    U7 Clinical: [0.18, 0.40]
    U8 Law: [0.10, 0.35]
    U9 AIOps: [0.60, 0.22]
    U10 Literature: [0.95, 0.58]
```

### 8.3 Recommendation

**Build the company-intelligence graph of §6: U1 as the core, U2 for text, U3 where data
exists, and a large structured layer to show scale.**

- **Ground truth comes free.** Registry start and end dates serve as reference lifespans (with the
  notification lag noted in §5.1), so we can
  measure date accuracy instead of judging it by hand.
- **Both ingestion paths are used.** Registry rows go through Kafka; news and filings go through
  the KG builder. The temporal store must reconcile them (C5), which is a real research point.
- **Q5 is the headline.** "Controlled by a sanctioned person *while* …" is a question with clear
  business value that timeless GraphRAG gets wrong (§2.2).
- **The temporal part is open, not the domain.** GraphRAG for registries and KYC is published
  ([R1](#r-shab), [R2](#r-kycrag)), but neither models ownership as intervals that end, nor
  checks that a path holds at one date. Claim that narrower gap, and compare against R1 and R2.
- **It can show scale honestly.**
  - The full registry, and optionally GDELT events about the same companies, enter through
    Kafka without the LLM. They test partitioning.
  - The text layer stays small, which is where LLM cost keeps every system anyway.
  - Prerequisite: the temporal store must run on the workers (§8.1, limit 1).

### 8.4 Evaluation plan

**Questions.**
- Generate them from registry lifespans per type Q1–Q7, using
  [TimeQA](#r-timeqa)'s rule: *changing the date in the question changes the answer*.
- Include deliberate false-chain questions (§2.2).

**External checks:**
- ECT-QA (U2), if released, to compare with TG-RAG's published score;
- MultiTQ (U5) through the Kafka path, for temporal KGQA.

**Baselines:**

| | System |
|---|---|
| B0 | Vector RAG over the same text |
| B1 | Today's JasmineGraph GraphRAG, with no lifespans |
| B2 | Route A: dates as edge properties, filtered by Cypher |
| B3 | A single Neo4j instance with `valid_from` / `valid_to` edge properties (scale experiment only) |
| **Ours** | Option 2 with lifespan lookup |

**Answer-quality metrics:**
- accuracy per question type;
- **false-chain rate**;
- date error (days or months off);
- latency added by the lookup;
- bytes per fact (native vs temporal).

**Scale experiment.**

| | |
|---|---|
| Data | Registry (several jurisdictions) or GDELT, loaded through Kafka with event time |
| Sizes | About 10 M, 100 M and 500 M edges |
| Cluster | 1, 2, 4 and 8 workers |
| Compare | Ours vs B3, on the same data and the same questions |
| Measure | Ingestion rate (edges/s); latency of "graph as of a date" (Q6); latency of the lifespan lookup and of Q5 paths; storage bytes per fact; query latency with 1–10 concurrent users |
| Report | Where the curves cross, i.e. the graph size at which partitioning starts to pay. If they never cross at our sizes, say so. |

---

## 9. Honest limitations of our design

| Limitation | Effect | Mitigation |
|---|---|---|
| Time questions touch two stores | One extra lookup per edge on the path | Paths are short; batch the lookups per partition |
| The temporal store is written by the master's stream handler today | It does not scale with workers, and lookups from SBS on workers need a route to it | Write and serve temporal partitions on the workers (needed before any scale claim) |
| KG construction is limited by the LLM | More partitions do not speed up extraction | Keep the text layer small; show scale with structured data (§8.1) |
| Paths across partitions | Central-store reads plus lifespan lookups on several partitions | Batch the lookups per partition; measure in the scale experiment |
| Concurrent queries | A UoM study met its service target only below 6 users on one host ([J1](#r-jgsla)) | Include concurrency in the scale experiment |
| Day buckets | No times finer than one day | Enough for U1–U5; see C6 |
| Dates are only as good as the normaliser | A wrong parse is a wrong lifespan | Keep raw text (option 2), C2 for fuzzy dates, C5 for conflicts |
| One time axis after T1 | Cannot answer "what did we know then" | C1 |
| Retrieval ignores time until after SBS | A relevant fact may be beamed out by older, more similar facts | Widen the beam when a time field is set, or let SBS check lifespans during expansion |

---

## References

**Evidence that RAG struggles with time**
- <a id="r-evolveqa"></a>*When Facts Change: Probing LLMs on Evolving Knowledge with evolveQA* — https://arxiv.org/abs/2510.19172
- <a id="r-hoh"></a>*HoH: A Dynamic Benchmark for Evaluating the Impact of Outdated Information on RAG* — https://arxiv.org/abs/2503.04800
- <a id="r-tcqa"></a>*Question Answering under Temporal Conflict* — https://arxiv.org/abs/2506.07270
- <a id="r-timeqa"></a>Chen et al., *A Dataset for Answering Time-Sensitive Questions* (TimeQA, NeurIPS 2021) — https://arxiv.org/abs/2108.06314

**Temporal GraphRAG and related systems**
- <a id="r-graphrag"></a>Edge et al., *From Local to Global: A GraphRAG Approach to Query-Focused Summarization* — https://arxiv.org/abs/2404.16130
- <a id="r-zep"></a>*Zep: A Temporal Knowledge Graph Architecture for Agent Memory* — https://arxiv.org/abs/2501.13956
- <a id="r-graphiti"></a>Graphiti (open source) — https://github.com/getzep/graphiti
- <a id="r-tgrag"></a>*RAG Meets Temporal Graphs: Time-Sensitive Modeling and Retrieval for Evolving Knowledge* (TG-RAG, ECT-QA) — https://arxiv.org/abs/2510.13590
- <a id="r-tgrag2"></a>*T-GRAG: A Dynamic GraphRAG Framework for Resolving Temporal Conflicts* (Time-LongQA) — https://arxiv.org/abs/2508.01680
- <a id="r-dygrag"></a>*DyG-RAG: Dynamic Graph Retrieval-Augmented Generation with Event-Centric Reasoning* — https://arxiv.org/abs/2507.13396
- *STAR-RAG: Right Answer at the Right Time* — https://arxiv.org/abs/2510.16715
- *Temporal Knowledge Graph Question Answering: A Survey* — https://arxiv.org/abs/2406.14191
- <a id="r-multitq"></a>MultiTQ, *Multi-granularity Temporal Question Answering over Knowledge Graphs* (ACL 2023) — https://aclanthology.org/2023.acl-long.637.pdf
- <a id="r-cron"></a>CronQuestions, *Question Answering Over Temporal Knowledge Graphs* — https://arxiv.org/abs/2106.01515

**Temporal databases and data models**
- <a id="r-aeong"></a>Hou et al., *AeonG: An Efficient Built-in Temporal Support in Graph Databases* (PVLDB 17) — https://www.vldb.org/pvldb/vol17/p1515-lu.pdf
- <a id="r-xtdb"></a>XTDB, *Time in XTDB* — https://docs.xtdb.com/about/time-in-xtdb
- <a id="r-edtf"></a>Library of Congress, *Extended Date/Time Format (EDTF)* — https://www.loc.gov/standards/datetime/
- <a id="r-stare"></a>Galkin et al., *Message Passing for Hyper-Relational Knowledge Graphs* (StarE) — https://arxiv.org/abs/2009.10847
- Wikidata, *Help:Qualifiers* (start time / end time on statements) — https://www.wikidata.org/wiki/Help:Qualifiers

**U1 Ownership, KYC, sanctions**
- <a id="r-shab"></a>[R1] Capozzi & Helbing, *Agentic Graph Retrieval-Augmented Generation for Auditable Commercial Registry Analysis* (Swiss Official Gazette of Commerce) — https://arxiv.org/abs/2605.18770
- <a id="r-kycrag"></a>[R2] Nie, Liu, Wang, *AI Application in Anti-Money Laundering for Sustainable and Transparent Financial Systems* (§7: Graph RAG + KYC) — https://arxiv.org/abs/2512.06240
- <a id="r-finkgsurvey"></a>[R3] *LLM Agents for Financial Knowledge Graphs: A Survey* — https://arxiv.org/abs/2611.33584
- <a id="r-findkg"></a>Li & Sanna Passino, *FinDKG: Dynamic Knowledge Graphs with LLMs for Detecting Global Trends in Financial Markets* (ICAIF 2024) — https://arxiv.org/abs/2407.10909
- <a id="r-neo4jkyc"></a>[N1] Neo4j, *Corporate KYC: Can you see when the owners change?* — https://neo4j.com/blog/financial-services/corporate-kyc-can-you-see-when-the-owners-change/
- <a id="r-opencorp"></a>[N2] OpenCorporates, *Why legal-entity knowledge graphs are essential for 2026* — https://blog.opencorporates.com/2025/10/01/legal-entity-knowledge-graphs
- <a id="r-ossc"></a>[N3] OpenSanctions, *Down the ownership chain: introducing sanction.control* — https://www.opensanctions.org/articles/2026-08-13-sanction-control/
- <a id="r-osent"></a>OpenSanctions, *Entity structure* — https://www.opensanctions.org/docs/entities/
- <a id="r-ftm"></a>[N4] OCCRP Aleph, *FollowTheMoney* (Directorship example with start and end dates) — https://docs.aleph.occrp.org/developers/explanation/followthemoney
- <a id="r-psc"></a>UK Companies House, *People with significant control (PSC)* dataset — https://www.data.gov.uk/dataset/people-with-significant-control-psc
- <a id="r-chapi"></a>[N5] Companies House Public Data API specifications — https://developer-specs.company-information.service.gov.uk/
- <a id="r-pscdup"></a>[N6] Companies House forum, *PSCs – multiple active entries for same individual* — https://forum.companieshouse.gov.uk/t/pscs-multiple-active-entries-for-same-individual/2061
- <a id="r-icij"></a>ICIJ, *Offshore Leaks Database* (download) — https://offshoreleaks.icij.org/pages/database
- <a id="r-chstats"></a>[N7] Companies House, *Companies register activities: statistical release, April 2025 to March 2026* — https://www.gov.uk/government/statistics/companies-register-activities-statistical-release-april-2025-to-march-2026/companies-register-activities-statistical-release-april-2025-to-march-2026
- <a id="r-pscpq"></a>[N8] UK Parliament written answer on PSC appointments (6,540,159 as of 31 March 2025) — https://parallelparliament.co.uk/question/7829/companies-registration
- <a id="r-icijabout"></a>[N9] ICIJ, *About the Offshore Leaks Database* (810,000+ offshore entities) — https://offshoreleaks.icij.org/pages/about

**U3 Supply chain**
- <a id="r-scagent"></a>[S1] Heus, Bookstaber, Sharma, *Exploring Network–Knowledge Graph Duality: A Case Study in Agentic Supply Chain Risk Analysis* — https://arxiv.org/abs/2510.01115
- <a id="r-scfirms"></a>[S2] *Reconstructing temporal multi-relational firm networks at scale using LLMs: the semiconductor industry* — https://arxiv.org/abs/2605.15842

**U4 Cyber threat intelligence**
- <a id="r-stix"></a>[X1] OASIS `stix2` Python library, STIX 2.1 API (Relationship `start_time` / `stop_time`) — https://stix2.readthedocs.io/en/v3.0.1/api/stix2.v21.html
- <a id="r-attackg"></a>*AttacKG+: Boosting Attack Knowledge Graph Construction with LLMs* — https://arxiv.org/abs/2405.04753

**U5 News and geopolitics**
- <a id="r-gdelt"></a>[G1] *Talking to GDELT Through Knowledge Graphs* — https://arxiv.org/abs/2503.07584
- <a id="r-polecat"></a>[G2] *Toward Better Temporal Structures for Geopolitical Events Forecasting* — https://arxiv.org/abs/2601.00430
- *A Comprehensive Evaluation of LLMs on Temporal Event Forecasting* — https://arxiv.org/abs/2407.11638
- <a id="r-gdeltsize"></a>[G3] GDELT Project, *Creating a planetary-scale open dataset: just how big is GDELT?* (2021) — https://blog.gdeltproject.org/creating-a-planetary-scale-open-dataset-just-how-big-is-gdelt/

**U7 Clinical**
- <a id="r-clicare"></a>*CliCARE*: temporal KGs from longitudinal cancer EHRs — https://arxiv.org/abs/2507.22533
- <a id="r-mimic"></a>[M1] MIMIC-IV documentation, `prescriptions` table — https://mimic.mit.edu/docs/IV/modules/hosp/prescriptions.html

**U8 Law**
- <a id="r-satgraph"></a>*An Ontology-Driven Graph RAG for Legal Norms* (SAT-Graph RAG) — https://arxiv.org/abs/2505.00039
- <a id="r-lrmoo"></a>[L2] Component-level versioning of legal norms (LRMoo) — https://arxiv.org/abs/2506.07853

**U9 AIOps**
- <a id="r-aiops"></a>[A1] Review of graph-based RAG for AIOps root-cause analysis (CMC, 2026) — https://www.techscience.com/cmc/v88n3/68074/html

**Scale**
- <a id="r-infinigraph"></a>[I1] Neo4j Operations Manual, *Sharded property databases (Infinigraph): overview* — https://neo4j.com/docs/operations-manual/current/scalability/sharded-property-databases/overview/
- <a id="r-infiniblog"></a>[I2] Neo4j, *Property sharding in Infinigraph: smarter scaling for rich graph databases* — https://neo4j.com/blog/graph-database/property-sharding-infinigraph/
- The Register, *Neo4j's "property sharding" promises to overcome scalability struggle* (2025) — https://www.theregister.com/2025/09/11/neo4j_property_sharding_to_address_scalability_challenge/
- <a id="r-grcost"></a>[P1] Microsoft Tech Community, *GraphRAG costs explained* — https://techcommunity.microsoft.com/blog/azure-ai-foundry-blog/graphrag-costs-explained-what-you-need-to-know/4207978
- <a id="r-granalysis"></a>[P2] *In-depth Analysis of Graph-based RAG in a Unified Framework* — https://arxiv.org/abs/2503.04338
- <a id="r-jgsla"></a>[J1] University of Moratuwa thesis on SLA-aware concurrent query execution in JasmineGraph — https://dl.lib.uom.lk/bitstreams/e01f0b35-1237-40a1-b0cc-54928b848e32/download
- <a id="r-jggcn"></a>[J2] *Memory-efficient GCN-based distributed link prediction* (IEEE Big Data 2020, slides; uses JasmineGraph) — https://www.slideshare.net/slideshow/memory-efficient-graph-convolutional-network-based-distributed-link-prediction/240141728
