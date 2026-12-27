# Corvane Foods: test questions and expected answers

Corvane Foods is fictional. Every answer below comes only from the two text files.

## How to run

The master container reads the host's `/tmp`. Copy the text to a path no earlier graph used (an existing path
resumes that graph instead of building a new one):

```bash
cp tests/integration/temporalrag/corvane_foods/corvane_foods.txt /tmp/corvane_run1.txt
cp tests/integration/temporalrag/corvane_foods/corvane_foods_update.txt /tmp/corvane_update.txt
```

Then, in `telnet localhost 7777`:

1. `tconstructkgl` with `/tmp/corvane_run1.txt` (runner `http://ollama:11434:1`, engine `ollama`, model
   `gemma3:4b`, chunk size `2048`). Wait until `lst` shows the graph as `op`.
2. `tgraphrag` with questions 1–17 (runner `http://ollama:11434`, no `:1`).
3. `tupdatekgl` with the graph ID and `/tmp/corvane_update.txt`, then questions 18–21. The workers that built the
   graph must still be running.

Results with gemma3:4b (graph built 2026-12-27): 13 of 17 fully correct before the update, all 4 after it. Q4, Q9
and Q11 add an unrelated fact to a correct answer; Q5 fails because the model does not place the 2018 acquisition
inside Vikram Sethi's term, although the right facts are retrieved.

## After `tconstructkgl` with corvane_foods.txt

| # | Question | Expected answer | What it tests |
|---|---|---|---|
| 1 | Who founded Corvane Foods? | Anika Rao and Daniel Mercer | plain fact, two facts with the same date |
| 2 | When was Corvane Foods founded? | 14 March 2009 | point, day precision |
| 3 | Who was the CEO of Corvane Foods in 2012? | Anika Rao | as-of inside an interval (2009–2015) |
| 4 | Who was the CEO of Corvane Foods in 2018? | Vikram Sethi | as-of on an open start (since January 2016) |
| 5 | Who was the CEO of Corvane Foods when it acquired GreenLeaf Snacks? | Vikram Sethi | multi-hop: event date, then role on that date |
| 6 | Who was the CFO of Corvane Foods in 2021? | Meera Iyer | as-of: picks the open start, not the ended interval |
| 7 | Where was Corvane Foods headquartered in 2012? | Pune | value that changed over time |
| 8 | Where is Corvane Foods headquartered now? | Bengaluru | current (as of today) |
| 9 | Which markets did Corvane Foods enter after 2015? | United Arab Emirates (May 2017) | after filter: Sri Lanka (2013) must be excluded |
| 10 | Who founded the company that Corvane Foods acquired in 2018? | Tara Bose | multi-hop through another entity |
| 11 | Which products did Corvane Foods launch before 2020? | Morning Oats (2011), Spice Trail (2019) | before filter: Morning Oats Plus (2021) excluded |
| 12 | What was the first product Corvane Foods launched? | Morning Oats (2 September 2011) | first / earliest ordering |
| 13 | Which retail partner did Corvane Foods work with between 2017 and 2018? | FreshCart | between filter on an interval |
| 14 | When did Corvane Foods withdraw from the United Arab Emirates market? | 2021 | point, year precision |
| 15 | Until when was Daniel Mercer the CTO of Corvane Foods? | 2018 | interval end |
| 16 | Where did Anika Rao study? | Fergusson College | undated fact |
| 17 | Who was the CEO of Corvane Foods in 2025? | Vikram Sethi (before the update) | baseline for the update |

## After `tupdatekgl` with corvane_foods_update.txt

| # | Question | Expected answer | What it tests |
|---|---|---|---|
| 18 | Who is the CEO of Corvane Foods now? | Leena Thomas (since April 2023) | new fact supersedes an open one |
| 19 | When was Vikram Sethi the CEO of Corvane Foods? | January 2016 to March 2023 | start and end from different documents paired |
| 20 | Which companies has Corvane Foods acquired? | GreenLeaf Snacks (2018), BlueRiver Dairy (2024) | facts from both documents |
| 21 | Where did Corvane Foods open an office in 2022? | Singapore | common-noun repair ("its office in Singapore") |

Checks that need no question:
- No node ID from the first build is reused; Leena Thomas, Singapore and BlueRiver Dairy get new IDs.
- The GreenLeaf Snacks acquisition in the update file is a duplicate: running the update twice adds no edges.
- `MATCH (n)-[r]->(m) RETURN n.name, r.type, m.name, r.valid_from, r.valid_to` shows the stored time ranges.
