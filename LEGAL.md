# LEGAL – realmrun

**Not legal advice.** This file records how the project tries to stay legally clean and which questions are
still open. A lawyer (Austria/EU) must review it before the repository is made public (§7).

## 1. What this project is
realmrun is an independent, unofficial engine that aims to run a 1998 turn-based fantasy strategy game
natively on Linux, using **the user's own legally obtained game files** (requires your own copy of
Warlords III: Darklords Rising – sold today by GOG/Slitherine and Steam/SNEG). The game is **closed source**;
realmrun is a **clean-room engine** and contains no original code.

**Correction (2026-10-30):** "Frontier" is **not** a GOG edition. It is an unofficial fan expansion on ModDB
(page "Frontier v1.4.2 Public Release", 2025-12-22, archive `WL3Frontier_1.4.3.zip`, author PlanewalkerTanthos and
team). Its zip contains the original game's patched `Darklord.exe`, Windows DLLs and the original soundtrack
(`MUSIC/Track02-20.ogg`) and has **no licence text** – it must never be bundled (docs/MODS.md). It is not affiliated with, endorsed by or connected to the rights holders (Strategic Studies
Group, Brøderbund successors, Slitherine, SNEG, GOG) or any mod author. All trademarks belong to their owners
and are used only nominatively.

**Naming rule:** the project, binaries, package ids, icons and store/web pages use only the neutral name
`realmrun`. The game may be named **only** in the phrase "requires your own copy of Warlords III: Darklords
Rising". Internal technical docs name original *file names* (e.g. `Darklord.exe`) only where needed to locate
the user's files.

## 2. Licences
| part | licence |
|---|---|
| realmrun source code and docs (this repo) | GPL-3.0-or-later for code, CC BY 4.0 for docs (D-004, accepted 2026-10-30). Repo stays private until the lawyer review below (§7) |
| SDL2 (runtime dependency, not vendored) | zlib |
| planned optional deps: stb_vorbis | public domain / MIT |
| FFmpeg libavcodec (Smacker decoder, D-005 accepted) | LGPL-2.1+ (dynamic linking only) |
| gamecontrollerdb.txt (SDL_GameControllerDB) | zlib |
| Game data, exe, music, video, art, text | proprietary – **never** in this repo or in our releases; user supplies |
| Mods | see docs/MODS.md – none bundled |
| Default-on mod set (D-011) | Frontier, The Huge Wars, The Elves Return installed and active by default; Code Patch fixes reimplemented from scratch, on by default – **written permission from the author on file** (trixy, 2026-10-30, `docs/legal/trixy-W3CP-permission-2026-10-30.md`; credit required: "Warlords III Code Patch by trixy"); mod permissions for Frontier / THW / TER still requested, see §6 Q8 |
| Never shipped, never fetched by the installer | the Code Patch files (exe patch), any no-CD patch/crack, the v1.02 patch, the MP3 soundtrack (OST), Frontier's `Darklord.exe`/DLLs/`MUSIC/` |

## 3. Clean-room / interoperability approach
- Legal basis we rely on (to be confirmed by a lawyer): EU Directive 2009/24/EC Art. 5(3) (a lawful user may
  observe, study and test a program to find its underlying ideas) and Art. 6 (decompilation strictly limited
  to what is needed for interoperability of an independently created program); AT §40d/§40e UrhG;
  CJEU C-406/10 *SAS Institute v WPL* (functionality, programming language and data file formats are not
  protected as such).
- Two roles, kept apart:
  1. **Research** (may look at the user's own copy of the original program and data): produces only *facts*
     – file format descriptions, field meanings, rule formulas described in prose/tables, observed
     behaviour, hashes. Output goes to `docs/FORMATS.md` and `docs/research/` notes.
  2. **Implementation** (writes realmrun code): works from those docs and from black-box observation of the
     running game. Never pastes or transliterates disassembly/decompiler output.
- Forbidden in the repo: original or decompiled code, disassembly listings, copied resource data (art,
  palettes, fonts, sounds, music, video, texts, manual excerpts, dialog layouts dumped verbatim), the
  original exe/DLLs, mod files, box art, logos, the game's names in branding.
- Allowed in the repo: our own code; structural descriptions of formats; SHA-256 hashes; file/dir names
  needed to locate the user's files; short factual notes (e.g. "record is 252 bytes, name at offset 0").

## 4. Research method (REA)
Reverse-engineering tool: **REA** (`rea` CLI v6.8.0 on the project box) with the **Ghidra 12.1.4**
provider (Apache-2.0), installed in `~/tools` on the box (not in this repo).
- Inputs: only the owner's own installed copy (GOG 1.02 + Frontier, hashes in `manifests/`), stored in the
  gitignored `gamedata/` folder on the research box. Nothing is uploaded anywhere.
- Done so far (2026-10-30):
  - `rea analyze Darklord.exe` → binary overview (segments, 3068 procedures, 1096 defined strings).
  - `rea search Darklord.exe --mode regex` over strings → the list of data file names/paths and INI section
    names the program opens (recorded as facts in FORMATS.md).
  - `rea analyze` on the shim DLLs (`SMACKW32.DLL`, `win32.dll`, `ddraw.dll`) → identification only
    (Watcom-built Smacker runtime; MinGW ogg-winmm build; cnc-ddraw).
  - Plain hex/structure inspection of the user's data files (record sizes, magic strings, PCX header).
  - `rea analyze` on the Code Patch DLLs (`wl3-code-patch.asi`, `blind-patcher.dll`) and a structure parse of
    `wl3-code-patch.bin` (spec S-M5-W3CP). The patch author permits disassembly (docs/legal/ file); still only
    group names, site counts and changed constants go into FORMATS.md, raw output stays in `gamedata/rea/`.
    The patch's "old bytes" are fragments of the original exe and are **not** a licence to study the exe
    (that stays under §6 Q1).
- Default: **no decompilation.** Clean-room engine only; no copying, transliterating or "porting" of original code.
- Narrow exception, only after a lawyer says yes (§6 Q1): function-level decompilation
  (`rea decompile`, `rea function`). If used, it is limited to file loaders/savers needed to read the
  user's data (interoperability), notes describe *format facts only*, and raw decompiler output stays in
  `gamedata/rea/` (gitignored, never published).
- Every research session is logged in `docs/research/LOG.md` (date, tool, input hash, question, facts found).

## 5. Compliance checklist (run before every merge to main; mandatory before going public)
- [ ] `git ls-files` contains no `.exe .dll .smk .pcx .bmp .wav .ogg .w3c .res .ttf .dat` from the game
      (`tools/check-clean.sh`, runs in CI).
- [ ] No original strings longer than a file name / key name copied into code or docs.
- [ ] No decompiler/disassembly output in the repo (grep for `FUN_`, `DAT_00`, `undefined4`, `__thiscall`).
- [ ] Mods: none bundled; each mod's licence + installer action listed in docs/MODS.md.
- [ ] Installer only reads user-supplied files and verifies SHA-256; downloads only from official mod pages.
- [ ] README disclaimer present; no game logo/box art/screenshots of original art in repo or README.
- [ ] Project name neutral (realmrun); no "Warlords" in repo name, binary name, icon or package id; the game is
      named only in "requires your own copy of …".
- [ ] Default-on mods only via user's copy or permitted official download (§6 Q8 answered or permission on file).
- [ ] No Code Patch files, no-CD patch, v1.02 patch or MP3 soundtrack shipped or fetched.
- [ ] Credit "Warlords III Code Patch by trixy" + ModDB link present in README, settings screen and in-game credits
      (condition of the 2026-10-30 permission).
- [ ] No original code copied; decompilation only if §6 Q1 is answered yes, and then only as described in §4.
- [ ] Third-party licences listed (§2) and their notices shipped with binaries.
- [ ] Research log up to date (§4).
- [ ] Release artifacts contain only our binaries + licence notices (CI artifact retention 3 days).

## 6. Open legal questions for Ziji (do not guess – needs decision or lawyer)
1. **Lawyer question – decompilation in narrow cases.** Does Art. 6 / §40e UrhG allow decompiling only the
   file loaders of the user's copy (e.g. the SAGE `.RES`, map and save readers) where format inspection alone
   fails, to build a *replacement* engine – or is only black-box study (Art. 5(3)) allowed? Until answered we
   stay with observation + format inspection (current state). Original code is never copied either way.
2. Game EULA: read 2026-10-30 – `EULA.txt` in the install is only the generic **GOG.com User Agreement**
   (GOG sp. z o.o.); §11.1(b) says reverse engineering/modding "depends on what the GOG content rights holder
   allows" and GOG cannot grant it. No game-specific EULA found in the install. Who that rights holder is: §8.
3. Who currently owns the "Warlords" / "Darklords Rising" trademarks in the EU/AT, and is the nominative
   statement "requires your own copy of Warlords III: Darklords Rising" safe (EUTMR Art. 14)?
4. Frontier, The Huge Wars and The Elves Return have **no licence**. Is an installer that downloads them from
   their official pages on the user's machine (no re-hosting) acceptable (*GS Media* C-160/15,
   *Filmspeler* C-527/15)? Ziji approved **asking** the authors for written permission; drafts are in
   `docs/outreach/` (**not sent** – each needs Ziji's final OK, sent by Ziji himself). Note: The Huge Wars and
   The Elves Return were made by SSG designer Stephen Hand and were once offered on SSG's official site, so the
   rights may sit with SSG / the current Warlords III rights holder rather than with him personally – which
   party must grant permission is itself a lawyer question.
5. Frontier's archive contains the original soundtrack and a patched original exe. Is extracting only
   Frontier's own data files from it on the user's machine enough to stay clean?
6. Project licence for our code (D-004) and whether to accept outside contributions (CLA/DCO).
7. Is a public launch wanted at all, and under which account/organisation?
8. **Open – default-on third-party mods without permission.** Ziji requires the full mod set to be installed
   and active by default (D-011). While permissions are pending: may the installer download Frontier / The
   Huge Wars / The Elves Return from the official page on the user's machine by default, or only use a copy
   the user obtained? And may we ship from-scratch reimplementations of the Code Patch fixes, on by default,
   named after the patch, without trixied's permission (ideas/functionality vs. expression; name use)? Until
   answered: user's own copy only, nothing bundled, permission requests in `docs/outreach/` (not sent).
   **Code Patch part answered 2026-10-30:** trixy granted any non-malicious use (use, modify, repurpose,
   include in products, disassemble) with the credit "Warlords III Code Patch by trixy"; verbatim text in
   `docs/legal/trixy-W3CP-permission-2026-10-30.md`. Frontier / THW / TER part still open.

## 7. Recommendation
Get a short review by an Austrian/EU IP lawyer of §3–§6 **before** making the repository public or
publishing binaries. Keep the repository private until then. Status: open – **Ziji to arrange**.

Background research (Ziji's box): `/workspace/legal/mod-licensing-ja2-warlords3.md` (2026-10-30).

## 8. Rights holder (research 2026-10-30 – facts from sources only, not legal advice)
Question: who holds the rights/licence of *Warlords III: Darklords Rising* today? Nobody was contacted.

| # | Source | What it shows |
|---|---|---|
| R1 | `README.TXT` §VI in the owner's GOG install (same file in backup + Frontier copy) | "Copyright (c)1998 Strategic Studies Group. All Rights Reserved. Warlords is a trademark of Strategic Studies Group. Reign of Heroes, Darklords Rising, Red Orb Entertainment, Red Orb Zone, and Broderbund are trademarks and/or registered trademarks of Broderbund Software, Inc. Red Orb Entertainment is a division of Broderbund Software, Inc." The editor note requires "written consent and approval from Red Orb Entertainment" for commercial use of editor-made assets. |
| R2 | `EULA.txt` in the install (SHA-1 c6c16e0c…, identical in both copies) | Generic GOG.com User Agreement; §10.1 "GOG content is owned by its developers/publishers and licensed by us"; §11.1(b) RE/modding depends on the rights holder. Names no game rights holder. |
| R3 | GOG store page <https://www.gog.com/en/game/warlords_iii_darklords_rising> | Store page: "Company: Strategic Studies Group / Slitherine Ltd.". API <https://api.gog.com/products/1233068155>: GOG release 2019-11-20. Local `goggame-1233068155.info` only confirms the product id (no company field). |
| R4 | Slitherine/GOG press release 2019 (quoted at <https://www.wargamer.fr/la-trilogie-warlords-ressort-sur-gog/>, <https://www.gamewatcher.com/slitherine-warlords-gog-com>) | Slitherine announces the Warlords trilogy on GOG; developer named as SSG. Does not say Slitherine owns the IP (contrast: same release says Slitherine "acquired the rights" of *Master of Magic*). |
| R5 | Steam <https://store.steampowered.com/app/2916220/Warlords_III_Darklords_Rising/> | Released 2024-05-15; "Developer: Strategic Studies Group", "Publisher: SNEG", "Franchise: Warlords". |
| R6 | Broderbund press release 1996-08-13 (archived SSG site) <https://web.archive.org/web/19970630152320/http:/www.ssg.com.au/index_files/Broderbund.html> | "an agreement providing Broderbund with worldwide publishing rights to Warlords III" – the release mentions no transfer of ownership/copyright. |
| R7 | Wikipedia *Broderbund* <https://en.wikipedia.org/wiki/Broderbund> | Broderbund bought by The Learning Company (1998) → Mattel (1999) → Gores (2000) → 2001 entertainment holdings to **Ubi Soft**, Broderbund name to Riverdeep. |
| R8 | Wikipedia *Warlords III* <https://en.wikipedia.org/wiki/Warlords_III:_Darklords_Rising>, *Strategic Studies Group* <https://en.wikipedia.org/wiki/Strategic_Studies_Group> | Developer SSG, publisher Red Orb Entertainment; SSG still exists (Australia, CEO Roger Keating after 2011); Steve Fawkner left in 2003 (Infinite Interactive). |
| R9 | ssg.com.au <https://www.ssg.com.au/> | Company site live ("Copyright © 2008 by Strategic Studies Group"), has a "Warlords Information" page; news last updated 2010. |
| R10 | USPTO records via furm.com: <https://furm.com/trademarks/warlords-75643219>, <https://furm.com/trademarks/warlords-75642741>, <https://furm.com/trademarks/warlords-battlecry-75798309> | SSG (Strategic Studies Group Pty. Ltd., Drummoyne NSW) filed WARLORDS (cl. 28, board/card games) 1999 – both **abandoned** 2001; WARLORDS BATTLECRY (cl. 9, reg. 2579420) **cancelled** 2009. No live US registration for WARLORDS (computer games) by SSG found. |
| R11 | Infinite Interactive (MobyGames <https://www.mobygames.com/company/4177/infinity-plus-two-pty-ltd/>), Ubi Soft press release 2003 <https://spong.com/press_release/4565/> | Ubi Soft published *Warlords IV* (Infinite Interactive); Infinite Interactive acquired by 505 Games (2021). Concerns later Warlords titles, not Warlords III. |

**What the sources support:** copyright in the Warlords III game (code, art, data) was held by **Strategic
Studies Group** in 1998 (R1), with Broderbund/Red Orb as publisher under a publishing agreement (R6; the full contract is not public). Today the
game is sold digitally with SSG named as developer and **Slitherine** (GOG, 2019) and **SNEG** (Steam, 2024) as
publishers/distributors (R3–R5), which is consistent with SSG still holding the rights and licensing
distribution – but no source states the current owner explicitly.

**Confidence:** medium that SSG holds the copyright in the game today; low on who holds the
"Darklords Rising" / "Reign of Heroes" marks (Broderbund's in 1998, R1; the Broderbund → TLC → Mattel → Ubi Soft /
Riverdeep chain, R7, does not show whether they went to Ubi Soft, Riverdeep, back to SSG, or lapsed); unknown
for live EU/AT trademark registrations (EUIPO eSearch and TMview were **not** checked – no machine-readable
result obtained; USPTO only via a third-party mirror, R10).

**Questions for the lawyer (add to §6):**
- RH1: Is SSG (Strategic Studies Group Pty. Ltd., Australia) the current copyright holder of Warlords III /
  Darklords Rising, and did any rights pass to Broderbund's successors (Ubisoft / Riverdeep / HMH) beyond the
  1996 publishing licence?
- RH2: What role do Slitherine (GOG) and SNEG (Steam) have – distributor/licensee only, or rights holder?
- RH3: Who owns "Warlords", "Darklords Rising", "Reign of Heroes" as trademarks in the EU/AT today (EUIPO,
  Austrian Patent Office, WIPO Madrid) – needs an official register search (§6 Q3).
- RH4: Given §11.1(b) of the GOG agreement defers to the rights holder and no game EULA was found: which
  party's terms govern reverse engineering/modding for the owner's GOG copy (relevant to §6 Q1), and does the
  1998 README editor clause (Red Orb consent for commercial use) still bind anyone?
- RH5: For The Huge Wars / The Elves Return (§6 Q4): if SSG is the rights holder, is SSG the party to ask?

