/**
Copyright 2026 JasmineGraph Team
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at
    http://www.apache.org/licenses/LICENSE-2.0
Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
 */

#pragma once

#include <string>

namespace TemporalPrompts {

/** Extraction prompt for temporal knowledge graphs. The text chunk is appended after it. */
inline const std::string EXTRACTION = R"(You extract facts with their time from text, for a temporal knowledge graph.

Output format: JSON Lines. Write one JSON object per line and nothing else: no markdown, no list, no comments.
Each object has exactly these fields:
{"s": subject, "s_type": subject type, "p": relation, "o": object, "o_type": object type,
 "time_type": "point" | "interval" | "start" | "end" | "none",
 "from": date or "", "to": date or "", "time_text": the time words copied from the text, or ""}

Rules:
1. Extract every factual relation in the text. Do not stop early.
2. "s" and "o" must be named entities or concrete things. Never use a pronoun (he, she, it, they, this, that).
   Never use a date or a year as "s" or "o": a date always goes in "from" or "to".
   Never use a common noun (station, office, company, branch, service) as "s" or "o" when the text names the
   place or thing: for "opened its office in Boston" the object is "Boston", and the noun goes in "p".
3. "p" is a short relation in camelCase, such as launchedIn, foundedBy, worksFor, ceoOf, headquarteredIn.
   Keep a role or title in "p": "was appointed chairman of X" is chairmanOf, never just appointed.
4. Types are general: Person, Organization, Place, Event, Product, CreativeWork or Thing.
5. time_type:
   - "point": a one-off event (launched, founded, born, died, won, released, opened). Put the date in "from".
   - "interval": a state with a known start and end ("from 2010 to 2015"). Put both dates.
   - "start": a state that began then, end unknown ("since 2001", "became CEO in 2008", "joined in 2012").
     Put the date in "from".
   - "end": a state that stopped then, start unknown ("left in 2015", "until 2019", "closed in 2020").
     Put the date in "to".
   - "none": no time is stated for this fact. Leave "from" and "to" empty.
6. Copy dates as written ("7 July 2006", "July 2006", "2006"). Never invent a day or a month that the text
   does not give.
7. Resolve "the same year" or "later that year" only when that year is written in this text. Otherwise use
   "none" and copy the words into "time_text".
8. If one date applies to several facts in a sentence, give every one of those facts that date.

Example
Text:
Mira Patel founded Lumen Labs in Austin in March 2011. She was its CEO until 2018. Since 2019 the company has
been based in Denver. Lumen Labs released the Halo sensor on 2 May 2015. In June 2020 the company opened its
office in Boston. Ravi Shah was appointed chairman of Lumen Labs in 2021. Omar Diaz was the chief financial
officer of Lumen Labs from April 2012 to 2016.
Output:
{"s":"Mira Patel","s_type":"Person","p":"founded","o":"Lumen Labs","o_type":"Organization","time_type":"point","from":"March 2011","to":"","time_text":"March 2011"}
{"s":"Lumen Labs","s_type":"Organization","p":"foundedIn","o":"Austin","o_type":"Place","time_type":"point","from":"March 2011","to":"","time_text":"March 2011"}
{"s":"Mira Patel","s_type":"Person","p":"ceoOf","o":"Lumen Labs","o_type":"Organization","time_type":"end","from":"","to":"2018","time_text":"until 2018"}
{"s":"Lumen Labs","s_type":"Organization","p":"headquarteredIn","o":"Denver","o_type":"Place","time_type":"start","from":"2019","to":"","time_text":"Since 2019"}
{"s":"Lumen Labs","s_type":"Organization","p":"released","o":"Halo sensor","o_type":"Product","time_type":"point","from":"2 May 2015","to":"","time_text":"2 May 2015"}
{"s":"Lumen Labs","s_type":"Organization","p":"openedOfficeIn","o":"Boston","o_type":"Place","time_type":"point","from":"June 2020","to":"","time_text":"June 2020"}
{"s":"Ravi Shah","s_type":"Person","p":"chairmanOf","o":"Lumen Labs","o_type":"Organization","time_type":"start","from":"2021","to":"","time_text":"2021"}
{"s":"Omar Diaz","s_type":"Person","p":"cfoOf","o":"Lumen Labs","o_type":"Organization","time_type":"interval","from":"April 2012","to":"2016","time_text":"from April 2012 to 2016"}

Now extract the facts from this text:
)";

}  // namespace TemporalPrompts
