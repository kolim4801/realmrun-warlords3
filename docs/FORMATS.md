# Data formats (interoperability notes)

Status: first pass, 2026-10-30. Sources: observation of the owner's own installed files (hex/structure
inspection) and the list of file names/paths the main exe opens, obtained with REA + Ghidra string
inventory (method: LEGAL.md §4). No original data, art, text or code is reproduced here; only structure.

Legend: ✅ understood enough to load, 🟡 partly, ❌ unknown.

## Containers and media
| ext / file | what | status | plan |
|---|---|---|---|
| PCX | ZSoft PCX v5, RLE, 8 bpp, 1 plane, 256-colour palette appended (0x0C marker). E.g. city screens 630x450. Full field-level spec: §"M1 implementation spec (S-M1-01)" | ✅ | own decoder (trivial) |
| BMP | Windows BMP, 8 bpp, BI_RGB (uncompressed), 256×RGBQUAD palette, bottom-up (STRAT_L 200×250, STRAT_S 100×125; embedded palette, not WAR3.PAL). Detail: §"M1 record spec (S-M1-02)" | ✅ | SDL_LoadBMP |
| PAL `WAR3.PAL` (1280 B), `WIN.PAL` (1024 B) | palettes; **corrected** (S-M1-01): both are 256×3-byte RGB (6-bit VGA range), not RGBQUAD; WIN.PAL has 256 trailing bytes, WAR3.PAL has 512 (two 256 B blocks); S-M1-02 measured these as 256-entry index→index remap/shade tables (purpose ?). Detail: §"M1 implementation spec (S-M1-01)", §"M1 record spec (S-M1-02)" | 🟡 | confirm layout |
| WAV | PCM sound effects (ARMY/*NN.wav etc.) | ✅ | SDL_LoadWAV |
| OGG `MUSIC/TrackNN.ogg` | music; replaces the original CD-audio tracks (via the ogg-winmm shim: CD track N → TrackNN.ogg) | ✅ | stb_vorbis or SDL_mixer; map CD track no. → file |
| SMK | RAD Smacker v2 video (intros, campaign cut-scenes, e.g. DLINTRO.SMK, BANEREVG/*.SMK) | ✅ (public format) | FFmpeg libavcodec smacker decoder (LGPL) or clean decoder; never ship SMACKW32.DLL |
| TTF `FONTS/UNCIAL.TTF` | font used by UI | ✅ | SDL_ttf, loaded from user's files |
| RES `DATA/War3.RES`, `mpwar3.res`, `War3Ed.RES` | SSG "SAGE 4" UI resource file, magic `[SAGE40]`: 40-B header + font directory (N×40 B) + record-array sections (bitmap/widget refs, geometry) + layout-tree/string-pool tail. Raw in-memory dump (live pointers interleaved). Full structural spec: §"SAGE RES layout spec (S-M3-01)" + §"Tail layout tree (S-M3-01b)" | 🟡 (header/fonts/sections + tail framing/blob-chain/44-B node/class codes mapped; per-class field semantics + tree-nesting encoding (?)) | own reader T-M3-02; widget engine T-M3-03 |
| TEX `SAGETEXT.TEX` | SAGE text/string resource | ❌ | |
| W3C | campaign pack, 29-B ASCII signature magic (see §"Campaign flow spec (S-M6-01a)"), then an embedded-path directory of `CAMPAIGN\<name>\...` + `SCENARIO\<code>\...` files (S-M6-01a supersedes the earlier "compressed stream" guess); unpacked by `war3cmpn.exe` | 🟡 | installer uses already-unpacked `CAMPAIGN/<name>/` dirs from the user's install; own unpacker later |
| exe resources (.rsrc ~950 KiB) | Win32 dialogs/menus/bitmaps/strings of the exe | 🟡 | read from user's exe at runtime with a PE resource reader (never copied to repo) |

## Fixed-size binary records (C structs dumped to disk, little-endian, NUL-terminated strings)
One record per file; full field maps + invariants + open questions in §"M1 record spec (S-M1-02)".
| ext | size | contents seen | status |
|---|---|---|---|
| ARM (unit type) | 252 B (206/206) | name[16]@0, desc[128]@0x10, id/basename[9]@0x90, 7 stat bytes @0x99 (move/str/hits + 4), 9-B string sub-slots (type/race, class, ≤4 ability/terrain, placement), u16 cost tail @0xe2 | 🟡 (field map S-M1-02; semantics S-M1-02b over 206 files) |
| ITM (item) | 216 B (218 B variant) | name[32]@0, desc[128]@0x20, id[16]@0xa0, u16 numeric block @0xb0; size 216 **or** 218 (2 trailing B) | 🟡 (field map S-M1-02) |
| HER (hero class) | 1380 B | class name[32]×2, desc[128]@0x40, id/id+M/id+F basenames @0xc0, 21×32-B name table, per-level tables | 🟡 (header mapped S-M1-02) |
| CIT (city graphic set) | 80 B | 4 × 20-B entries = level name + uninitialised tail; only names matter | ✅ names (S-M1-02) |
| PGS (side/player graphics set) | 228 B | 7×u16 header, side name[32]@0xe, 20×9-B unit/army-set basenames @0x2e | 🟡 (field map S-M1-02) |
| FLG (flag) | 9 B | basename[9] of the matching PCX | ✅ (S-M1-02) |
| AVR (advisor) | 1216 B | advisor portrait/text set | ❌ |
| SPL, SHI, TER, SIT, STT, BON, RUI, SHP, LST | various | spells, shields, terrain, sites, ?, bonuses, ruins, ship marker (SHP = 1 byte), scenario list | ❌ |
| COMBAT.DAT 13 B, PREF.DAT 16 B, OPTIONS.DAT/.NET 42 B, OPT101.DAT 24 B | user options/preferences (bytes, no strings) | ❌ (diff by toggling options in-game) |
| HISTORY.DAT | hall of fame / history (628 B) | ❌ |

## Text formats
| file | format | status |
|---|---|---|
| `*.rul` (Default.rul, Frontier.rul) | INI-like: `[SECTION]` + `Key=Value`; values int, range `a,b`, dice `NdM+K`, `On/Off`, `VeryLow..VeryHigh`; `//` comments. Sections **actually present** in Default.rul/Frontier.rul (S-M1-01): HEROES, ALLIES, QUESTS, BUILDING, ARMYSETS, COMBAT, SEARCHING, MERCENARIES (8, same order/keys in both). CITIES, SIDES, RULES, OPTION are exe-string-table names only — not in either sampled file. Full EBNF: §"M1 implementation spec (S-M1-01)" | ✅ (structure); semantics per key = rules work |
| SCREEN.INI | `640 480 8` (w h bpp) – rewritten on each start | ✅ |
| VIDEO.INI, W3.DAT, net.ini | one-line settings | ✅ |
| `CITY/*.txt`, `T_*.TXT`, `LOSS%d.TXT`, `RESIGN*.TXT`, `CAMPN.TXT` | plain text for UI | ✅ |
| ARMY.INI, CITY.INI, HERO.INI, ITEM.INI, DIPLOM.INI (per scenario) | INI | 🟡 |

## Scenario / campaign layout (from exe path strings)
Per scenario dir `SCENARIO\<name>\` (also `RandScen\<name>\`, `CAMPAIGN\<name>\`):
`SCENARIO.DAT, MAP.DAT, TERRAIN.DAT, TERRCOL.DAT, CITY.DAT, RUIN.DAT, SITE.DAT, ITEM.DAT, AREA.DAT,
SIDES.DAT (SIDES1..7), MISC.DAT, HeroNmF.Dat, HeroNmM.Dat, STRAT_L.BMP, STRAT_S.BMP, *.INI`.
Campaign: `CAMPAIGN.DAT`, `CAMPN<N>.PCX`, `OPT<N>.DAT`, `LOSS<N>.TXT`, `CAMPN.TXT`, `REWARD%d.DAT`, `HEROID%d.DAT`.
Random map generator: `RANDOM\<set>\{CITYNAME,RUINNAME,SITENAME}.TXT, MISC.DAT, MISC2.DAT, TERRCOL.DAT, STRAT_*.BMP`.
Saves: `SAVES\%s.SAV`, `NETSAVES\%s.SAV`, PBEM `EMAIL\%s.EML`. All ❌ (binary) – top priority after RES.

## Directory map (install root)
ADVISOR, ARMY, BANEREVG (videos), CAMPAIGN, CITY, CPGS/PGS, DATA, EDPICTS/PICTS, EMAIL, FLAGS, FONTS, HERO,
ITEMS, MUSIC, NETSAVES, RANDOM/RANDSCEN, SAVES, SCENARIO, SETS, SHIELD, SPELL, SSGData, TERRAIN, VIDEO, WORLD.
File names are case-insensitive on Windows (mixed case on disk, e.g. `STDCAST0.PCX` vs `stdcast1.PCX`) →
the engine needs a case-insensitive path resolver (one directory index at startup).

## M1 implementation spec (S-M1-01)

Status: 2026-10-30. Source: byte/structure measurement of the owner's sample files under `gamedata/install/`
(152 PCX, `WIN.PAL`+`war3.pal`, 4 WAV, 3 OGG, `Default.rul`+`Frontier.rul`, `manifests/*.txt`) and the existing
exe string inventory (`gamedata/rea/search-formats.json`). Facts only — no pixel/sample/string data
reproduced; only section/key names and file-name patterns (LEGAL.md §3). Hand-off: `docs/research/HANDOFF-LOG.md`.
Feeds T-M1-01..06.

### PCX (152 files sampled)
Standard 128-byte ZSoft PCX v5 header. Shared by all 152 files: Manufacturer=0x0A, Version=5, Encoding=1
(RLE), BitsPerPixel=8, NPlanes=1; Reserved byte (offset 64) and the 54-byte filler (offset 74-127) are 0 in
every file. The 16-colour EGA colormap field (offset 16-63) is non-zero in 80/152, zero in 72/152 — unused by
an 8bpp/1-plane decoder (palette comes from the EOF block below); ignore it. PaletteInfo (offset 68-69) is 0
in 77 files and 1 in 75 — decoder must accept both. HDpi/VDpi (offset 12-15) take 7 different values across
the sample (72, 100, 304, 480, 600, 640, 800) that don't correlate with real DPI — treat as noise, don't
interpret. Image rect gives width 128-1024 px, height 83-768 px across the sample.

BytesPerLine (offset 66-67, u16 LE) formula confirmed on all 152 files: `bytesPerLine = width + (width & 1)`
(pad to even only for odd width — 12/152 files are odd-width and get +1; the other 140 have bpl==width).
RLE-decoding `bytesPerLine*height` bytes from offset 128 up to the palette marker matched exactly on all 152
files (no under/overrun). A 256-colour palette block is present in **152/152** sampled files: 1 byte `0x0C`
followed by 768 bytes, at `fileSize-769`; none of the sample omits it. File sizes range 2500-744525 B.

```
pcx_file      = pcx_header pixel_data palette_block ;
pcx_header    = manufacturer version encoding bpp xmin ymin xmax ymax
                hdpi vdpi colormap16 reserved nplanes bytes_per_line
                palette_info hscreen vscreen filler54 ;      (* 128 bytes *)
manufacturer  = %x0A ;  version = %x05 ;  encoding = %x01 ;  bpp = %x08 ;  nplanes = %x01 ;
pixel_data    = rle_run* ;                                   (* decodes to bytes_per_line*height bytes *)
rle_run       = literal_byte | (run_byte value_byte) ;
run_byte      = %xC0-FF ;                                     (* low 6 bits = run count 1..63 *)
palette_block = %x0C 256rgb ;                                 (* 1 + 768 bytes, at fileSize-769 *)
```

### WAR3.PAL / WIN.PAL layout
Both files are a bare byte dump — no RIFF/PAL container signature. Measured layout for **both** is 256 × 3-byte
RGB entries (6-bit VGA DAC range 0-63 per channel — confirmed by clean monotonic ramps inside the stream, e.g.
a greyscale ramp and a blue→cyan ramp at fixed entry offsets), i.e. a 768 B RGB block, **not** 4-byte RGBQUAD
(corrects the earlier guess above).
- `WIN.PAL`: 1024 B = 768 B RGB block + 256 B trailing block (values 0-217, 57 distinct) of unconfirmed purpose.
- `war3.pal`: 1280 B = 768 B RGB block (different content from WIN.PAL's) + **two** more 256 B trailing blocks
  (offsets 768-1023 and 1024-1279; ranges 10-244 and 15-239) — the two blocks differ from each other and from
  WIN.PAL's trailing block. Matches the "remap/shade table" idea in kind, but there are two tables, not one.
- Both trailing-block purposes stay ❌; a decoder only needs the 768 B RGB block to render 8bpp PCX/BMP.

### WAV (4 files sampled)
All 4 are canonical RIFF/WAVE, 16-byte PCM `fmt ` chunk (format tag 1, no extension), one `data` chunk; one
file (`connect.wav`) additionally has a 4-byte `fact` chunk between `fmt ` and `data` — a chunk walker must
skip unknown chunks by their size field, not assume a fixed offset to `data`.

| file(s) | channels | rate (Hz) | bits | block align | extra chunks |
|---|---|---|---|---|---|
| 3× `ARMY/*.wav` | 1 | 22050 | 16 | 2 | none |
| `connect.wav` | 1 | 44100 | 16 | 2 | `fact` (4 B) |

All 4: format tag 1 (PCM), byte rate = rate×blockAlign (no VBR), no `LIST`/`cue ` chunks. Decoder needs
RIFF/WAVE/PCM-`fmt `/`data` only, tolerant of an optional `fact` chunk and RIFF odd-chunk padding.

### OGG (3 files sampled, all `MUSIC/TrackNN.ogg`)
Identical Vorbis identification-header parameters across all 3: version 0, 2 channels, 44100 Hz, nominal
bitrate ≈500 kbit/s (max/min unset = 0), block sizes 256/2048 samples. First Ogg page carries exactly the
30-byte identification packet, one logical stream per file. A plain single-stream Vorbis decoder (e.g.
stb_vorbis) is sufficient for this sample — no chained/multiplexed streams observed.

### `.rul` grammar (Default.rul, Frontier.rul — 2 files, identical structure)
2436/2437 B, pure ASCII (0 bytes >0x7F), CRLF throughout (105/105 lines, 0 bare LF/CR), no BOM, no
leading/trailing whitespace on any line, max line length 72 chars. Layout: a 16-line leading comment block
(every line starts `//`) before the first section; in this sample **no comments occur inside or between
sections** (0 inline, 0 interior full-line) — but a parser must still accept a `//`-only line anywhere, not
just at the top, since this sample doesn't prove it can't happen elsewhere.

8 sections, all upper-case, same exact order in both files: `HEROES, ALLIES, QUESTS, BUILDING, ARMYSETS,
COMBAT, SEARCHING, MERCENARIES` — identical section set/order and 72 identical key names/order in both files,
0 duplicate keys. 4 section names from the exe string table (`CITIES, SIDES, RULES, OPTION`) do **not** occur
in either sampled file — they belong to some other INI-like file/override not in this sample; a parser must
not assume these 8 sections are the complete set. All 72 keys use `MixedCase` (no ALL-CAPS, no snake_case);
5/72 values differ between Default.rul and Frontier.rul (same key, same value shape, different magnitude —
Frontier is a value-only rebalance of the identical schema).

Value shapes (144 values checked across both files — every key's shape is consistent between Default.rul
and Frontier.rul, so the per-file key count below doubles cleanly to the two-file total; no empty values,
no shape besides the 5 below observed):

| shape | count | observed detail |
|---|---|---|
| integer | 72 (36 keys × 2 files) | no negative integers in this sample |
| range `a,b` | 8 (4 keys × 2 files) | comma, no surrounding space; every sample's first term is negative |
| dice `NdM+K` | 20 (10 keys × 2 files) | every sample carries a `+K` modifier; no bare `NdM`, no `-K` seen |
| `On`/`Off` | 28 (14 keys × 2 files) | exact casing `On`/`Off` only |
| word enum | 16 (8 keys × 2 files) | 2 distinct words occur in this sample (a quality-tier adjective pair); wider tier scale plausible but unconfirmed beyond these 2 |

Whitespace: both `key = value` and `key=value` occur; 10 lines carry a literal TAB immediately before `=`
(never after) — accept tab-or-space runs on either side of `=`. Section header lines are always exactly
`[NAME]`, no inline comment or trailing text.

```
rul_file       = header_comment* section* ;
header_comment = "//" text CRLF ;
section        = "[" 1*UPPER "]" CRLF kv_line* ;
kv_line        = key ws* "=" ws* value ws* CRLF | "//" text CRLF | blank_line ;
key            = ALPHA (ALPHA / DIGIT)* ;             (* MixedCase, no spaces seen *)
value          = integer / range / dice / onoff / word ;
integer        = ["-"] 1*DIGIT ;
range          = integer "," integer ;                 (* no space around comma, in this sample *)
dice           = 1*DIGIT "d" 1*DIGIT "+" 1*DIGIT ;      (* "+K" present in every sample seen *)
onoff          = "On" / "Off" ;
word           = 1*ALPHA ;                              (* open enum; only 2 values seen here *)
```

### Case-insensitivity
- 0 same-directory filename collisions across the whole sampled tree — safe to build a case-insensitive index
  without original-case ambiguity (on this install).
- File **and directory** names mix case inconsistently: some dirs all-caps (e.g. `ARMY`), others mixed (e.g.
  `Ereg`, `FRONTIER-DOCS`) — the VFS must index every path component case-insensitively, not just filenames.
- Fixed-size records that store a bare basename (the 9-byte FLG record) are NUL-padded with no path separator
  and no case change — stored with the same spelling as the matching PCX's basename. One sampled FLG record
  has a non-zero byte after the implicit terminator (offset 8) — same "uninitialised tail byte" pattern
  already noted for CIT records; readers must not assume the 9th byte is always 0.
- No backslash byte found inside any sampled in-game data file (`.flg`, `.rul`, `.ini`, `.txt` under game
  dirs). Backslash-separated relative paths (`SCENARIO\<name>\...` etc.) occur only in the exe's internal
  string table (already catalogued above under "Scenario / campaign layout" / "Directory map") — never inside
  data-file content. The VFS therefore only ever needs to translate `\`→`/` in the path templates it already
  builds itself from those catalogued patterns, then resolve case-insensitively; it never needs to scan file
  contents for path separators.

### Manifest line grammar (`manifests/*.sha256.txt`)
Both sampled manifest files: ASCII, LF line endings (0 CRLF), trailing newline at EOF, `#`-comment lines only
at the top (3 and 2 respectively), no blank lines. Two line shapes coexist:
1. **Per-file** (`frontier-1.4.3-claw.sha256.txt`, 17 data lines):
   `<64-hex-lowercase-sha256><2+ spaces><filename><space padding to a fixed column><kind>[ (<note>)]`.
   `kind` ∈ {`base`,`mod`,`shim`}, optionally suffixed `?` (2/17 lines — uncertain classification). The space
   padding aligns the kind column at a fixed absolute column in this file; that's cosmetic, not a fixed-width
   requirement — a parser should split on the first run of ≥2 spaces after the hash, then take the kind as the
   first whitespace-delimited token of what remains.
2. **Per-archive** (`mod-archives.sha256.txt`, 4 data lines):
   `<64-hex-lowercase-sha256><2 spaces><free-text name> (<source>[, <status note>])`. No `kind` token, no
   column padding; the parenthetical can carry a free-text status note (one sample entry marks an archive not
   in active use).

```
manifest     = (comment_line / data_line)* ;
comment_line = "#" text LF ;
data_line    = hash 1*ws filename 1*ws kind [ws "(" text ")"] LF
             / hash 1*ws name ws "(" text ")" LF ;
hash         = 64HEXDIG ;                       (* lowercase *)
kind         = ("base" / "mod" / "shim") ["?"] ;
```

Required checker behaviour (T-M1-01 VFS manifest check):
- **comments**: lines starting `#`, and blank lines, are skipped — never matched against the filesystem.
- **missing**: a manifest filename not found under the data root → reported by name; verification fails
  (install aborts per INSTALLER.md step 1).
- **mismatch**: file found but its SHA-256 differs from the manifest entry → reported separately from
  missing (different remediation: re-download vs. locate the right file).
- **extra**: files present under the data root with no manifest entry are **not** errors — neither sampled
  manifest attempts full install-tree coverage, so it's an allow-list of files the engine depends on, not an
  exhaustive listing. A checker must not fail on unlisted files; logging them is optional, failing is not.
- Matching is by filename as written in the manifest, case-insensitive (per the case-insensitivity facts
  above), resolved through the same VFS index T-M1-01 builds — not a second, separate path-walk.

## Rules semantics (S-M5-01)
Status: 2026-10-31. Role: clean-room spec; engine: Claude (Opus 4.8). Method = LEGAL.md §4 observation of
DATA files and the owner's shipped editor documentation only — **no decompilation or disassembly** (LEGAL §6
Q1 open). Sources: the key names and section layout of `Default.rul` / `Frontier.rul`, the value-format legend
in those files' own 16-line header comment, the shipped `Editors/Game Editor Instructions.txt`, and the W3CP
fix spec (§"Warlords III Code Patch fix spec (S-M5-W3CP)") where a fix touches a rule key. Input hash list
(gitignored, local-only): `gamedata/rea/S-M5-01-input-hashes.sha256.txt` (3 files). This section gives, per
key, its **meaning, unit, value shape/range, Frontier-vs-Default delta (direction/magnitude only), and the
consuming subsystem**. It is the consumer spec for T-M5-02 (combat), T-M5-03 (heroes/quests/ruins) and T-M5-04
(spells/diplomacy). Anything a source does not prove is written `(?)`; combat resolution is prose/tables only,
with the unknown formula parts `(?)` for the later L3 Proton parity runs.

**No balance tables are reproduced.** Per the facts-only rule, this section never prints a key's literal default
value or a full tuned table; it states the value *shape* (from the grammar histogram above), the *meaning*, and,
for the keys that differ between the two files, the *direction and rough magnitude* of the Frontier change. The
actual numbers live in the owner's shipped `Default.rul` / `Frontier.rul`, not here.

### Value units and the two files
The files' own header comment documents five value formats, which fix the unit for every key below:
- **integer** — a plain count / percent / gold amount / turn number (36 keys).
- **range `min,max`** — an inclusive `[min,max]` clamp (4 keys, all in `[COMBAT]`; every sampled first term is
  negative, so these are two-sided clamps around 0).
- **dice `NdM+K`** — a random roll of `K` plus `N` M-sided dice (expected value `K + N·(M+1)/2`); 10 keys, all
  rewards. Every sampled die carries a `+K` modifier.
- **`On`/`Off`** — a boolean feature switch (14 keys).
- **relative tier** — the documented ordinal scale `VeryLow < Low < Average < High < VeryHigh` (8 keys). Only
  `Average` and `VeryHigh` actually occur in the two sampled files; the wider 5-tier scale is from the file
  comment's legend, so a reader must accept all five.

`Default.rul` is the base ruleset; `Frontier.rul` is a **value-only rebalance of the identical 8-section / 72-key
schema** (same section set, order, key names, order and value shapes — proven in the grammar section above).
Exactly **5/72 values differ** between them; all five are called out in their rows and summarised at the end.
Subsystem tags used below: **heroes, allies, quests, building, armysets, combat, searching, mercenaries**.

### `[HEROES]` (21 keys — hero appearance, cost, caps, experience)
Hero recruitment is offered to a side by chance each eligible turn; the editor text confirms heroes carry a
level, strength/movement statistics, a move-bonus flag, abilities (e.g. Engineer, Leadership) and item slots,
which the XP keys below feed.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| FirstHeroCost | gold to accept the first hero offered to a side | gold | dice | same | heroes |
| NextHeroCost | gold to accept each later hero (larger than first) | gold | dice | same | heroes |
| FirstHeroChance | chance the first hero is offered (single-player) | % | integer | same | heroes |
| FirstHeroMultiplayerChance | same, multiplayer game | % | integer | same | heroes |
| NextHeroChance | chance a subsequent hero is offered (SP) | % | integer | same | heroes |
| NextHeroMultiplayerChance | same, multiplayer | % | integer | same | heroes |
| BonusHeroesIfNone | grant a bonus hero to a side holding none | switch | On/Off | same | heroes |
| ExtraBonusHeroesIfNoneMultiplayer | extra such bonus heroes in multiplayer | switch | On/Off | same | heroes |
| BonusHeroesIfNoneTurn | turn gate for the "if none" bonus (from/until turn N `(?)`) | turn | integer | same | heroes |
| InitialHeroes | sides begin the game with a hero | switch | On/Off | same | heroes |
| InitialType1Heroes | restrict the initial hero to "type 1" (a hero class/category `(?)`) | switch | On/Off | same | heroes |
| SubsequentHeroes | heroes beyond the first may appear at all | switch | On/Off | same | heroes |
| MaxHeroesPerSide | cap on simultaneous heroes per side | count | integer | same | heroes |
| XPForBlessing | XP for receiving a blessing (temple) | XP | integer | same | heroes |
| XPForEasyQuest | XP for completing an easy quest | XP | integer | same | heroes / quests |
| XPForAverageQuest | XP for an average quest | XP | integer | same | heroes / quests |
| XPForHardQuest | XP for a hard quest | XP | integer | **higher** (Frontier raises it by over half again) | heroes / quests |
| XPForVictoryInCity | XP for winning a battle in a city | XP | integer | same | heroes / combat |
| XPForVictoryInOpen | XP for winning a battle in the open | XP | integer | same | heroes / combat |
| XPForDefence | XP for a successful defence | XP | integer | same | heroes / combat |
| XPForSearching | XP for a successful search | XP | integer | same | heroes / searching |

(`?`) The precise "chance per turn vs per event" cadence and whether `BonusHeroesIfNoneTurn` is a start or end
turn are not provable from the key names alone → L3 parity.

### `[ALLIES]` (4 keys — monster allies that accompany heroes)
Allies are the free units that arrive with a hero (distinct from mercenaries, which are bought). The editor's
ruin-reward list and hero placement confirm allies as a hero-attached unit group.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| NewHeroAllies | a newly arriving hero brings allied units | switch | On/Off | same | allies / heroes |
| HeroAllyNumbers | how many allies accompany a hero | tier | relative | same | allies |
| HeroAllyQuality | strength/quality of those allies | tier | relative | same | allies |
| FirstHeroAllies | the first hero also arrives with allies | switch | On/Off | same | allies / heroes |

### `[QUESTS]` (5 keys — quest availability and tuning)
The three `*Quests` switches gate which difficulty bands can be generated; the two tier keys bias difficulty and
reward. **The quest *reward magnitudes* (gold/hunt quest dice) are not in the `.rul`** — W3CP F-17 changes them
in code (see §S-M5-W3CP F-17), so they live in the engine, not this schema `(?)`. W3CP F-15 (one quest taken per
turn; cancel penalty) and F-16 (quest bound to the active hero, not one owner) likewise govern quest *cadence /
ownership* with no `.rul` key → documented only via the W3CP cross-reference, `(?)` here.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| EasyQuests | enable generation of easy quests | switch | On/Off | same | quests |
| AverageQuests | enable average quests | switch | On/Off | same | quests |
| HardQuests | enable hard quests | switch | On/Off | same | quests |
| QuestDifficulty | overall difficulty bias of generated quests | tier | relative | same | quests |
| QuestGenerosity | overall reward generosity of quests | tier | relative | same | quests |

### `[BUILDING]` (4 keys — gold costs to build / upgrade structures)
Integer gold costs. The editor text confirms cities have a **level** and that cities/sites are placeable
structures; these keys are the player-side build/upgrade prices (distinct from a city's income, which W3CP F-13
scales by level in code and which is **not** a `.rul` key `(?)`).

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| BuildCity | gold to build a city | gold | integer | same | building |
| BuildSite | gold to build a (special) site | gold | integer | same | building |
| BuildLevel2 | gold to upgrade a city to level 2 | gold | integer | same | building |
| BuildLevel3 | gold to upgrade a city to level 3 | gold | integer | same | building |

### `[ARMYSETS]` (2 keys — custom army-set budget)
The editor text states that when **designing a custom army set** the game uses a points budget, and that the
scenario editor explicitly **removes** this limit for scenario authoring — so `ArmySetPoints` is the standard-play
budget that `ArmySetSlotLimits` can additionally constrain per slot.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| ArmySetPoints | point budget for a custom army set | points | integer | same | armysets |
| ArmySetSlotLimits | enforce per-slot limits within an army set | switch | On/Off | same | armysets |

### `[COMBAT]` (19 keys — bonus clamps, special-effect chances, medals)
Four `*Limit` **range** keys clamp named combat modifiers to an inclusive `[min,max]` band (first term negative,
so the modifier is clamped around 0). Nine `Base*Chance` integers are the base percent trigger chances for combat
special effects. The medal keys gate and rank battlefield medals.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| FinalBonusLimit | clamp on the summed final combat bonus | [min,max] | range | **lower floor raised** (Frontier's negative floor is a couple of points shallower; upper cap identical) | combat |
| MoraleFearLimit | clamp on the morale/fear modifier | [min,max] | range | same | combat |
| LeadershipChaosLimit | clamp on the leadership-vs-chaos modifier | [min,max] | range | same | combat |
| FortifySiegeLimit | clamp on the fortify-vs-siege modifier | [min,max] | range | same | combat |
| BaseDiseaseChance | base chance the Disease effect triggers | % | integer | same | combat |
| BasePoisonChance | base chance of Poison | % | integer | same | combat |
| BaseParalyzationChance | base chance of Paralyzation | % | integer | same | combat |
| BaseCurseChance | base chance of Curse | % | integer | same | combat |
| BaseAssassinationChance | base chance of Assassination | % | integer | same | combat |
| BaseLightningChance | base chance of Lightning | % | integer | same | combat (W3CP F-04) |
| BaseAcidChance | base chance of Acid (Acid Rain) | % | integer | same | combat (W3CP F-04) |
| BaseMedalChance | base chance to award a medal | % | integer | same | combat |
| MedalsForRegulars | regular units may earn medals | switch | On/Off | same | combat |
| MedalsForMercs | mercenaries may earn medals | switch | On/Off | same | combat |
| MedalsForAllies | allies may earn medals | switch | On/Off | same | combat |
| MedalDice1 | threshold for medal rank 1 | roll gate | integer | same | combat |
| MedalDice2 | threshold for medal rank 2 | roll gate | integer | same | combat |
| MedalDice3 | threshold for medal rank 3 | roll gate | integer | same | combat |
| MedalDice4 | threshold for medal rank 4 | roll gate | integer | same | combat |

`MedalDice1..4` are four integers that **decrease monotonically** from rank 1 to rank 4; most plausibly the roll
gate for each successive medal rank (higher rank = lower gate = rarer), but the exact comparison and whether they
interact with `BaseMedalChance` is `(?)` → L3 parity.

**Combat resolution (prose; formula `(?)`).** What the schema proves: a battle applies a set of additive combat
modifiers — at least morale/fear, leadership/chaos and fortify/siege (each individually clamped by its `*Limit`
range), plus terrain, medal and hero contributions — which combine into a **final combat bonus that is itself
clamped by `FinalBonusLimit`**. Independently, each combat **special effect** (disease, poison, paralyzation,
curse, assassination, lightning, acid) triggers on its own `Base*Chance` percent roll. **The actual arithmetic**
— how the modifiers sum, how a hero's strength and the final bonus map to a hit/kill, how `Base*Chance` combines
with unit-specific chances, and the medal roll — **is not provable from the `.rul` and is left `(?)` for the L3
Proton+Frontier combat-script parity runs (T-M5-02).** W3CP **F-04** (`acid-lightning-bugs`) additionally fixes
two combat interactions that touch these keys: an Acid-hit army should still strike back with its own Lightning,
and an attacker's Lightning should be blocked by the defender's Lightning Warding. F-04's spec notes the exact
behaviour is "manual wording → S-M5-01 `(?)`": the precise retaliation/Warding interaction is **not** resolved
here and stays `(?)` pending the manual / trixy / observation. W3CP **F-11** (`hp`) raises the maximum-hits cap,
which is a combat/display constant **not** present in the `.rul` → code constant, `(?)` here.

### `[SEARCHING]` (12 keys — search success and ruin/site rewards)
Two success-chance regimes (an early-game window then the normal rate), a guardian-strength tier, and the reward
rolls for ruins. The editor text confirms a ruin has a **monster** (guardian) and one or more **rewards**, and
that with multiple rewards the engine picks one at random — matching the separate `Ruin*` reward keys below.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| GuardianDifficulty | strength tier of ruin/site guardians | tier | relative | same | searching |
| EarlyBaseSuccessChance | base search-success chance in the early window | % | integer | same | searching |
| EarlyBaseSuccessTurn | last turn the early success chance applies | turn | integer | same | searching |
| BaseSuccessChance | base search-success chance after the early window | % | integer | same | searching |
| RuinGoldNormal | gold reward from a normal ruin | gold | dice | same | searching |
| RuinGoldAGrade | gold reward from an A-grade ruin | gold | dice | same | searching |
| RuinManaNormal | mana reward from a normal ruin | mana | dice | **re-shaped**: smaller die + larger flat add → slightly higher mean, lower variance | searching |
| RuinManaAGrade | mana reward from an A-grade ruin | mana | dice | **re-shaped** the same way (smaller die, larger add; higher mean, lower variance) | searching |
| RuinAlliesNormal | number of allies won from a normal ruin | count | dice | same | searching / allies |
| RuinAlliesAGrade | number of allies from an A-grade ruin | count | dice | same | searching / allies |
| RuinSageGemValue | gold value of a sage's gem reward | gold | dice | same | searching |
| RuinSageMapSize | extent of map revealed by a sage "reveal map" reward | tier | relative | **larger**: Default = mid tier, Frontier = top tier | searching (W3CP F-19) |

W3CP **F-19** (`map-view`) enlarges the sage map-reveal to match `RuinSageMapSize VeryHigh`; since **Frontier.rul
already sets the top tier**, F-19 may be a no-op under the Frontier preset (as F-19's own row notes) `(?)`.
"A-grade" vs "normal" ruin tiers are a reward-quality distinction the keys prove exists; the rule that selects a
ruin's grade is `(?)`.

### `[MERCENARIES]` (5 keys — mercenary offers)
Mercenaries are bought units offered by chance; distinct from allies (free, hero-attached). W3CP **F-20**
(`production-time`, default **off** in W3CP) revalues mercenary/ally **quest-reward** production-point tables, but
those tables are not `.rul` keys → `(?)` here, documented only via the W3CP cross-reference.

| key | meaning | unit | shape | Frontier Δ | consumer |
|---|---|---|---|---|---|
| BaseMercChance | base chance mercenaries are offered | % | integer | same | mercenaries |
| FreeMercChance | chance an offer is free (no gold cost) `(?)` | % | integer | same | mercenaries |
| BaseMercNumber | number of mercenaries in an offer | count | dice | same | mercenaries |
| BaseMercQuality | quality tier of offered mercenaries | tier | relative | same | mercenaries |
| BaseMercPrice | price tier of offered mercenaries | tier | relative | same | mercenaries |

### The 5 Frontier-vs-Default deltas (direction/magnitude only)
All other 67 keys are byte-identical between the two files; Frontier changes exactly these five:
1. **`[HEROES] XPForHardQuest`** — raised (over half again the Default XP) → hard quests give more hero XP.
2. **`[COMBAT] FinalBonusLimit`** — the negative floor of the final-bonus clamp is raised a couple of points
   (shallower penalty); the positive cap is unchanged → combat bonuses bottom out less harshly.
3. **`[SEARCHING] RuinManaNormal`** — die replaced by a smaller die with a larger flat add → higher mean, lower
   variance of normal-ruin mana.
4. **`[SEARCHING] RuinManaAGrade`** — same re-shaping → higher mean, lower variance of A-grade-ruin mana.
5. **`[SEARCHING] RuinSageMapSize`** — raised from a mid tier to the top tier → a sage ruin reveals much more map
   (and renders W3CP F-19 a likely no-op under Frontier).

### Open questions (S-M5-01) — carried to T-M5-02..04 / L3 Proton parity
- **Combat formula** (T-M5-02): how the clamped modifiers sum into the final bonus, how strength + final bonus
  resolve a hit/kill, how `Base*Chance` combines with unit-specific effect chances, and the `MedalDice1..4` roll
  — all `(?)`; prose only above.
- **F-04 retaliation/Warding** (T-M5-02): the exact Acid→Lightning strike-back and Lightning-vs-Warding rule is
  "manual wording → S-M5-01 `(?)`" and remains open (manual / trixy / observation).
- **Hero cadence** (T-M5-03): per-turn vs per-event meaning of the `*Chance` keys; start/end semantics of
  `BonusHeroesIfNoneTurn`; what "type 1" hero means in `InitialType1Heroes`.
- **Quest reward magnitudes & cadence** (T-M5-03): gold/hunt quest dice (W3CP F-17), one-quest-per-turn and
  quest-ownership rules (W3CP F-15/F-16) are governed outside the `.rul` → `(?)` until coded/observed.
- **City income / upkeep / site income** (T-M5-03/-05): W3CP F-13/F-14/F-18 scale these by city level / city
  count / site type in code; no `.rul` key proves the base values → `(?)`.
- **Max-hits cap** (T-M5-02): W3CP F-11 raises it, but it is a code/display constant, not a `.rul` key → `(?)`.
- **Ruin grade selection** (T-M5-03): the rule choosing "normal" vs "A-grade" for a ruin is `(?)`.
- **Relative-tier → number mapping** (all tier keys): the `VeryLow..VeryHigh` scale's numeric effect per subsystem
  is `(?)` → L3 parity.

## M1 record spec (S-M1-02)

Status: 2026-10-30. Source: byte/structure measurement of the owner's sample files under `gamedata/install/`
(3 `.ARM`, 3 `.ITM`, 3 `.HER`, 10 `.CIT`, 3 `.PGS`, 10 `.FLG`, `STRAT_L.BMP`, `STRAT_S.BMP`, `WIN.PAL`,
`war3.pal` = 36 files). Facts only — no original bytes, display names, descriptions or text reproduced; at
most a few generic enum words (`Human`, `Fly`, `City`) appear as field examples (LEGAL.md §3). Hash list:
`gamedata/rea/S-M1-02-sample-hashes.sha256.txt` (gitignored). Feeds T-M1-05 (record readers), T-M1-06 (BMP).

### Facts common to all six record types
- **One record per file**: file size == record size for every sampled file; these are template files, not
  record arrays. A reader reads the whole file as a single struct — no per-record stride / count loop.
- **Endianness**: little-endian (x86 struct dump). Multi-byte integers are u8 / u16 LE (no u32 field confirmed
  as meaningful in the sample).
- **Strings**: fixed-offset, fixed-width slots, ASCII, **NUL-terminated**. A reader must truncate at the first
  `0x00` within the slot and **must not** assume the rest of the slot is zero: several types carry
  uninitialised host memory (pointer-like bytes) *after* the terminator (confirmed in CIT/PGS/FLG; ARM/ITM
  name/description happen to be zero-padded in this sample, but the reader should not rely on that).
- **Round-trip**: unknown / reserved / post-NUL bytes should be retained verbatim if ever re-serialised; do not
  zero them (needed for any future save/editor work). For M1 (read-only viewer) they are simply ignored.
- **Invariant check**: validate `fileSize == expected` (per type below; ITM accepts 216 **or** 218), then read
  fixed offsets. basename fields reference other files and must be resolved **case-insensitively** through the
  VFS (T-M1-01): the stored basename is often lower-case while the target file on disk is upper/mixed case.

### FLG (flag) — 9 B ✅
| off | size | type | field |
|---|---|---|---|
| 0x00 | 9 | char | PCX basename (≤8 chars + NUL), DOS 8.3 stem of the side's flag art (`FLAGS/<name>.PCX`) |

Byte 0x08 is the NUL terminator for an 8-char name but holds uninitialised garbage in 2/10 samples (7-char
names) — reader stops at the first NUL. No path separator, no case change. Reader need: the basename → load
the flag PCX via VFS.

### CIT (city graphic set) — 80 B ✅ (names)
4 entries × 20 B, each = a NUL-terminated level name at the entry start + uninitialised tail (pointer-like
junk) to fill 20 B. Only the names are meaningful.
| off | size | field |
|---|---|---|
| 0x00 | 20 | level-0 name (constant `Ruin` in all 10 samples) |
| 0x14 | 20 | level-1 name (city tier, varies per set) |
| 0x28 | 20 | level-2 name (varies) |
| 0x3c | 20 | level-3 name (varies) |

Longest name seen = 11 chars + NUL (fits the 20-B slot). Reader need: the 4 tier labels; the city graphic
itself comes from the matching `CITY/<stem>.PCX` (same file stem). `?`: whether entry 0 is semantically fixed
or just constant here; exact in-slot name width.

### ARM (unit type) — 252 B 🟡
| off | size | type | field | notes |
|---|---|---|---|---|
| 0x00 | 16 | char | unit name (display) | |
| 0x10 | 128 | char | description | |
| 0x90 | 9 | char | id / basename (= file stem) | graphics/sound/ship key, `ARMY/<id>*` |
| 0x99 | 7 | u8[7] | per-unit stat bytes | move/strength/hits + 4 (see S-M1-02b) |
| 0xa0 | 18 | char | type/race + class — **2 × 9-B sub-slots** | slot0 @0xa0 = type/race, slot1 @0xa9 = unit/move class |
| 0xb2 | 36 | char | ability / terrain-bonus — **4 × 9-B sub-slots** | slot0 @0xb2 primary (fly/terrain/none), slots1–3 @0xbb/0xc4/0xcd extra terrain |
| 0xd6 | 9 | char | placement / home-terrain — **1 × 9-B sub-slot** | e.g. `city`/`field`/`none` |
| 0xdf | 1 | u8 | `?` (0..5, mostly 1; 147/206 set) | |
| 0xe2 | 2 | u16 | production **cost** (gold) — round, 1..2000 | r=+0.84 vs strength, +0.92 vs tier @0x9d |
| 0xe4 | 2 | u16 | second cost/value u16 (20..1000) `?` | r=+0.97 vs 0xe2 but equal only 11/206 — distinct (AI value / point cost / sell `?`) |
| 0xe6 | 1 | u8 | `?` (0..52; 0xe7 always 0; 178/206 set) | |
| 0xe8 | 1 | u8 | `?` (0..6; 171/206 set; r=+0.52 vs cost) | |
| 0xf5 | 1 | u8 | near-constant **238** (237..240) | corrects the S-M1-02 3-sample "u16 751..1774" (that was 238 + 256·0xf6, an artefact) |
| 0xf6 | 1 | u8 | `?` (0..10) | |
| 0xf7 | 1 | u8 | `?` (2..6, mostly 4) | |
| 0xf8 | 1 | u8 | =5 (196/206) else 0 — near-const | |
| 0xfa | 1 | u8 | `?` (0..4) | |

Measured over **all 206 `*.ARM`** in the owner Frontier install (111 `ARMY/` incl. `FR_*` mod files + 95
`SSGData/` scenario army-set files); every file is exactly 252 B. Always-zero/reserved tail offsets: 0xe0,
0xe7, 0xe9–0xef, 0xf1–0xf3, 0xf9, 0xfb. **Do not treat 0xe1/0xe3/0xe5/0xf0/0xf4 as fields** — their
intermittent nonzero bytes track *writer provenance*, not unit data (e.g. 0xf4=160 in all 95 `SSGData/` files
and only 7/111 `ARMY/` files): corpus-wide confirmation of the "records embed uninitialised host memory"
property (S-M1-02 open-question 6). Reader need (viewer): name, id/basename (→ sprite PCX / SHP / wav), the
type/class/ability/placement strings; the `?` numeric fields stay opaque.

#### Unit stat semantics (S-M1-02b)
**String slots are 9-byte sub-slots** — the same 9-B convention as the id slot @0x90. Only the **leading
NUL-terminated token** of each 9-B slot is meaningful; the remaining bytes of a slot hold uninitialised host
memory (pointer junk), so a reader must stop at the first NUL *within each 9-B slot* and never scan across slot
boundaries. Casing varies by author/army-set (e.g. `Human`/`human`, `Fly`/`FLY`) — a style difference across
army sets, not a format difference; match tokens case-insensitively. Vocabularies (case-folded, key-like
tokens; counts = files with that slot populated):

- **type/race** @0xa0 (199/206 set) — 19 tokens: `animal demon dragon dwarf element elf flying gnoll golem
  halfling human infantry machine monster none orc ship siege undead`.
- **unit/move class** @0xa9 (83/206 set) — 12 tokens: `cavalry dragon element fly flying horse human infantry
  monster ship siege undead`.
- **ability / terrain-bonus** @0xb2 block, 4 sub-slots pooled (167/206 have slot0; 22/206 have ≥2 slots) — 10
  tokens: `desert desertdk dungeon fly forest hills ice marsh none woods`. slot0 is the primary ability or
  terrain-bonus (`fly` 49, `none` 34, a terrain token 84); slots1–3 add further terrain bonuses.
- **placement / home-terrain** @0xd6 (166/206 set) — 8 tokens: `city desert field hills ice marsh none woods`.

**7 stat bytes @0x99..0x9f** (all 206 nonzero). Pearson r is against the gold cost @0xe2 (n=206).
*(Note: the S-M1-02b statistical correlation guesses for `@0x99`, `@0x9b`, `@0x9c`, and `@0x9d` below are **superseded** by direct binary proof `[P]` in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → "Bonus format resolutions from W3CP": when creating a unit from `.ARM`, the game copies the 6 bytes `@0x9a..0x9f` into the live unit's `stat[0..5]`, proving `@0x9a` = strength, `@0x9b` = movement points, `@0x9c` = hits, and `@0x9d` = base production time in turns, while `@0x99` is not copied into `stat[0..5]` and its exact role is `(?)`.)*

| off | idx | range | r vs cost | reading |
|---|---|---|---|---|
| 0x99 | 0 | 5..60 (commonly ×5; exceptions e.g. 14,22) | −0.62 | `(?)` *(superseded S-M1-02b guess: "move points" from anti-correlation with cost; see §"Bonus format resolutions from W3CP" `[P]`, which proves move points = `@0x9b`)* |
| 0x9a | 1 | 1..9 | +0.84 | **strength** (classic Warlords 1–9; confirmed `[P]` as `stat[0]`) |
| 0x9b | 2 | 13..50 | +0.25 | **movement points** (`[P]` `stat[1]`, +4 in level-2/3 cities under F-13; *supersedes S-M1-02b guess "hits"*) |
| 0x9c | 3 | 1..4 | +0.45 | **hits (HP)** (`[P]` `stat[2]`, +1 in level-3 cities under F-13, capped at 4 vanilla / 7 under F-11; *supersedes S-M1-02b guess "`?` view/sight-range candidate"*) |
| 0x9d | 4 | 1..5 | +0.92 | **base production time in turns** (`[P]` `stat[3]`, incremented by +1 on `.ARM` load under F-20; cleanly bands cost with median 80/350/650/1000/1500 for 1..5 turns; *supersedes S-M1-02b "`?` level vs production-turns"*) |
| 0x9e | 5 | 1..16 | +0.80 | `?` (copied to `stat[4]` `[P]`; upkeep / gold-per-turn candidate) |
| 0x9f | 6 | 1..6 | +0.19 | `?` (copied to `stat[5]` `[P]`; combat/view stat candidate, r=+0.59 vs 0x9b) |

**For T-M4-04 (movement):** move points = byte `@0x9b` (`[P]`, superseding the earlier S-M1-02b `@0x99` guess); **move type** = the `fly` token in ability slot0 @0xb2
and/or the class token @0xa9 (`flying`/`ship`/`cavalry`/`siege`/…); terrain-bonus set = the ≤4 ability
sub-slots. **For T-M5-02 (combat):** strength `@0x9a`, hits `@0x9c` (`[P]`, superseding the earlier S-M1-02b `@0x9b` guess; see `docs/BACKLOG.md` `12h-fix` to update `src/core/combat.h`), ability/terrain tokens as above. **For
T-M4-05 (production):** gold cost = u16 @0xe2; base production time in turns = byte `@0x9d` (`[P]`, superseding the earlier S-M1-02b `?`); `@0x9e` (upkeep candidate) and the @0xe4 second value correlate with cost but
their exact roles stay `?` pending play observation.

**Synthetic fixture recipe (T-M4-04 / T-M5-02 / T-M4-05).** Build a 252-B buffer: ASCII name@0x00, desc@0x10,
id@0x90 (≤8 chars + NUL); 7 stat bytes @0x99 (e.g. 0x99=20, str@0x9a=4, move@0x9b=22, hits@0x9c=2, build_turns@0x9d=2, 0x9e=3, 0x9f=3);
type/race token @0xa0 (e.g. `human`), class token @0xa9 (e.g. `infantry`), ability slot0 @0xb2 (`fly` or a
terrain token) with optional extra terrain tokens @0xbb/0xc4/0xcd, placement @0xd6 (`city`); cost u16 @0xe2
(e.g. 400), second value u16 @0xe4, 0xf5=238, 0xf8=5. **Fill the unused bytes of every 9-B string sub-slot and
the reserved tail with arbitrary nonzero junk** so the test exercises the "stop at NUL within each 9-B slot /
ignore trailing-junk bytes" rule. Expected reader behaviour: str/move/hits/build_turns from `@0x9a..0x9d` (`[P]`);
move type from ability-slot0 and/or class @0xa9; terrain bonuses from the ≤4 ability sub-slots; cost from
@0xe2; all `?` fields (`@0x99`, `@0x9e`, `@0x9f`) opaque.

### ITM (item) — 216 B (**218 B variant seen**) 🟡
| off | size | type | field | notes |
|---|---|---|---|---|
| 0x00 | 32 | char | item name (display) | |
| 0x20 | 128 | char | description | |
| 0xa0 | 16 | char | id / basename (= file stem) | icon/graphic key, `ITEMS/<id>*` |
| 0xb0 | 2 | u16 | `?` (64..120) | |
| 0xb2 | 1 | u8 | `?` (1/4) | |
| 0xb3 | 1 | u8 | flag `?` (0x00/0x11) | |
| 0xb4 | 2 | u16 | value/price `?` (600..5000) | |
| 0xb6 | 2 | u16 | =0 | |
| 0xb8 | 2 | u16 | `?` (7..15) type/index | **Superseded by S-M5-04 (§2.1, §4.2):** `0xb8..0xd7` = 2 × 16-B `EffectSlot` records (`slot 0` @0xb8, `slot 1` @0xc8) |
| 0xba | 2 | u16 | `?` (0..9) | **Superseded by S-M5-04 (§2.1, §4.2):** `slot 0` `param1` (`u16@0xba`), `param2` (`u16@0xbc`), `ref_code[10]` (`0xbe..0xc7`) |
| 0xc8 | 2 | u16 | `?` set only in the 218-B sample (=3) | **Superseded by S-M5-04 (§4.2):** `slot 1` `effect_code` (`u16@0xc8`), populated in `44/84` of 216-B and `16/16` of 218-B `.ITM` files |
| 0xca | 2 | u16 | `?` (=3) | **Superseded by S-M5-04 (§4.2):** `slot 1` `param1` (`u16@0xca`), `param2` (`u16@0xcc`), `ref_code[10]` (`0xce..0xd7`) |

**Size variance**: 2/3 samples are 216 B, 1/3 is 218 B (two extra trailing bytes, `00 00`). Field offsets
through 0xd7 are identical in all three; the extra 2 B are at the tail. Reader must **not** hard-assert a single
ITM size — read the fixed structure (through 0xd7) and tolerate 0–2 unknown trailing bytes. Why the size varies
= `?`. Reader need (viewer): name, id/basename (→ icon), value; rest opaque.

### PGS (side / player graphics set) — 228 B 🟡
| off | size | type | field | notes |
|---|---|---|---|---|
| 0x00 | 2 | u16 | =8 (const) `?` | |
| 0x02 | 2 | u16 | =1 (const) | |
| 0x04 | 2 | u16 | `?` (11..82) | |
| 0x06 | 2 | u16 | =0 | |
| 0x08 | 2 | u16 | =2 (const) | |
| 0x0a | 2 | u16 | `?` (8..15) | |
| 0x0c | 2 | u16 | `?` (0..6) | |
| 0x0e | 32 | char | side name (NUL-term; uninitialised pointer-junk tail) | |
| 0x2e | 20×9 | char[9]×20 | army-set / unit basenames (NUL-term, uninit tail), 0x2e..0xe1 | |
| 0xe2 | 2 | — | trailing (NUL in sample) `?` | |

All 20 basename slots are filled in the sample (8-char DOS stems). Reader need (viewer): side name + the list
of unit/army-set basenames (→ enumerate the side's army set via VFS). `?`: header u16 meanings; whether the
entry count is fixed at 20 or encoded in the header; army-sets-vs-individual-units distinction.

### HER (hero class) — 1380 B 🟡
| off | size | type | field | notes |
|---|---|---|---|---|
| 0x00 | 32 | char | class name | |
| 0x20 | 32 | char | class name (second copy; identical in sample) `?` | |
| 0x40 | 128 | char | description | |
| 0xc0 | 9 | char | id / basename (= file stem) | portrait/sound key |
| 0xc9 | 9 | char | id + `M` (male variant key) | |
| 0xd2 | 9 | char | id + `F` (female variant key) | |
| 0xdb | ~52 | mixed | count/enum bytes + enum-as-string slots (`None`) at 0xe0, 0x104 | `?` |
| 0x10f | 21×32 | char[32]×21 | name table (per-class spell/ability/unit names `?`), 0x10f..0x3ae, some empty | **Superseded by S-M5-04 (§4.1):** `0x10f..0x24e` = 10 male rank titles, `0x24f..0x26e` = 32-B zero separator, `0x26f..0x3ae` = 10 female rank titles |
| 0x3af | ~437 | u8/u16 | per-level numeric stat tables (single bytes interleaved with NUL padding) | **Partially superseded by S-M5-04 (§4.1):** `0x3af..0x3d1` zero pad, `u16@0x3d2` `starting_ap` (`?`), `0x3d4..0x3e7` `u16[10]` XP thresholds, `0x3e8..0x3fb` `u16[10]` AP grants, `0x3fc..0x49b` `EffectSlot[10]` class skills/spells, `0x49c..0x4af` `u16[10]` AP costs (`0x4b0..0x563` still `?`) |

Reader need (viewer): class name + portrait basename; the name table and per-level tables are gameplay data,
retained as opaque bytes. `?`: purpose of the duplicate class name; subdivision/meaning of the 21×32-B table;
per-level table layout; the `None` enum-as-string slots.

### BMP strategic minimaps — STRAT_L, STRAT_S (T-M1-06) ✅
Classic Windows BMP: 14-B `BITMAPFILEHEADER` (`BM`, fileSize, reserved=0, pixOffset=1078) + 40-B
`BITMAPINFOHEADER`. 8 bpp, 1 plane, **compression=0 (BI_RGB, uncompressed)**, biSizeImage=0, biClrUsed=0
(⇒256), biClrImportant=0, xppm=yppm=0. Palette = 256 × RGBQUAD (B,G,R,0) = 1024 B at offset 54; pixels at
1078. Height is **positive ⇒ bottom-up rows**. Rows padded up to a 4-byte boundary (both sample widths 200/100
are already /4, so no padding here, but a loader must still pad-round). Dimensions: STRAT_L **200×250**,
STRAT_S **100×125** (S = half L); pixel bytes 50000 / 12500 == fileSize−1078 exactly.
These BMPs carry their **own** embedded 8-bit RGBQUAD palette (full 0-255 range), independent of `WAR3.PAL` —
unlike PCX, which uses the external 6-bit VGA palette. Reader: `SDL_LoadBMP` via the VFS handles header,
palette and bottom-up rows directly (T-M1-06); no custom decoder needed.

### PAL trailing block (follow-up to S-M1-01)
Re-confirmed: both PALs start with a 768-B RGB block (6-bit VGA, max 63). New measurement of the trailing
bytes: each is a **256-entry byte table** whose values span the palette-index range (WIN.PAL 0-217 / war3.pal
10-244 and 15-239), 57-68 distinct values, **not** an identity ramp and **not** monotonic — consistent with an
index→index **remap/shade table** (shadow / fade / team-recolour `?`). WIN.PAL has **one** such table (1024 B =
768+256); war3.pal has **two** (1280 B = 768+256+256), differing from each other. Purpose stays `?`; the viewer
needs only the 768-B RGB block.

### Variants across files / mods
- Frontier-mod unit files (`FR_*.ARM`) sit beside base files and use the **same** 252-B layout / offsets —
  a value rebalance, not a format change (same pattern as the `.rul` finding in S-M1-01). S-M1-02b confirms
  this across all 206 files: base `ARMY/`, `FR_*` mods and `SSGData/` scenario army-sets share one 252-B
  layout; only token casing and value balance differ.
- ITM size varies (216/218) **within one install**; all other types are a single fixed size in the sample.
- No endianness or field-shift variation observed — every field is at a fixed offset.

### Open questions (S-M1-02)
1. ARM: **resolved by S-M1-02b** (206-file corpus — see §"Unit stat semantics (S-M1-02b)"): string slots are
   9-B sub-slots (0xa0 = 2, 0xb2 = 4, 0xd6 = 1); @0x99 = move, @0x9a = strength, @0x9b = hits, @0xe2 = gold
   cost. Residual `?`: exact label of the 0x9c/0x9d/0x9e/0x9f stat bytes (view / tier-or-build-turns / upkeep /
   combat), the @0xe4 second cost-value role, and the small tail bytes 0xdf/0xe6/0xe8/0xf5–0xfa.
2. ITM: **partially resolved by S-M5-04 (§2.1, §4.2 over 100 `.ITM` files — see §"Spell file spec (S-M5-04)")**:
   `0xb8..0xd7` = 2 × 16-B `EffectSlot` records (`slot 0` @0xb8..0xc7, `slot 1` @0xc8..0xd7; supersedes the
   3-sample note that `0xc8`/`0xca` occur only in 218-B files). Residual `?`: why the record is 216 vs 218 B
   (`0xd8..0xd9` trailing `u16`); `0xb0..0xb2` numeric fields; `0xb3` flag.
3. HER: **partially resolved by S-M5-04 (§4.1 over 30 `.HER` files — see §"Spell file spec (S-M5-04)")**:
   `0x10f..0x3ae` = 10 male + 10 female 32-B rank titles separated by 32 zero bytes at `0x24f..0x26e`;
   `0x3af..0x4af` = 35-B zero pad + `u16@0x3d2` (`3..5`, exact role `?`) + `u16[10]@0x3d4` XP thresholds +
   `u16[10]@0x3e8` AP grants + `EffectSlot[10]@0x3fc` class skills/spells + `u16[10]@0x49c` AP costs. Residual
   `?`: purpose of the duplicate class name @0x20; `0xdb..0x10e` (`None` enum-as-string slots @0xe0/0x104);
   `u16@0x3d2` exact runtime role; `0x4b0..0x563` tail bytes.
4. PGS: header u16 meanings; whether the 20-entry basename list is a fixed count or header-driven; army-set vs
   unit semantics.
5. CIT: whether level-0 (`Ruin`) is semantically fixed; in-slot name width.
6. Records embed uninitialised host memory after NUL terminators — harmless for reading, but byte-exact
   re-serialisation cannot reproduce originals (fine for a clean-room writer; flag for save-compat work).
7. Small sample (3 each for ARM/ITM/HER/PGS): observed value ranges are lower bounds and enum sets are
   incomplete — a later L2 pass over the full user install should re-confirm counts/offsets (T-M1-05 criterion).

## New-game per-side setup (S-M3-02: string inventory + screen observation)
Source: string inventory of the user's `Sagetext.tex` (sha256 482b4f68) and `Darklord.exe` (9c1a29a1), 2026-10-30
(LEGAL §4 observation; no decompilation, no screen layout). Facts, paraphrased; meaning of options not confirmed
by play is marked **(?)** and stays a question until the setup screen is observed in the owner's copy.
- Per-side type is one value from: not used · human (local) · remote human (network) · computer at **three levels**
  (named Knight = level 1, Lord = level 2, Warlord = level 3). → AI "type" = these three difficulty levels; no
  separate AI personality/type list was found.
- Sides can be **renamed** ("rename side"), and a **new side** can be named (?: custom/random-map games only).
- A separate **Neutrals** side exists (not player-selectable (?)).
- "Personalities" with a point limit (none / unlimited / N points), offered per side (?: hero or side traits).
- Victory conditions: last warlord standing, most cities, most victory points, most money, king of the hill,
  capture the flag, fortress.
- Turn time limit: none, 30 s, 1 min, N min, N.5 min; a game-length setting: unlimited, N min, 1 turn, N turns (?).
- Further setup choices whose target is unclear (?): "scenario / all owned / one each", "1 per city / 1–4 per city",
  random map on/off (network: only player 1 = host may pick a random map).
- **Not found** in either string inventory: a team setting, a colour picker, a handicap/starting-gold setting, a
  "hotseat" or "simultaneous" label. Teams look like in-game diplomacy (alliances, "allied victory") (?); side
  colour/banner looks fixed per side slot (?). The GOG store page lists "Simultaneous Turns" – mode still unknown
  (S-M4-02).
- Max side count per scenario: not established here (README: up to 8 network players) (?).

### Observed setup screens (S-M3-02 observation, 2026-10-30)
Source: black-box play of the owner's Frontier install (`Darklord.exe` sha256 9c1a29a1) under Wine 10.0 on the box
(Xvfb 1024x768, game at 640x480, wined3d renderer `gdi`, ALSA null sink). Screenshots stay in box-local notes, not
in the repo. Defaults below may reflect the owner's saved preferences (install-local options file) (?).
- **Launcher** before the game: Single Player / Multi Player, screen resolution 640x480 / 800x600 / 1024x768.
- **Main menu**: New Campaign, New Scenario, Random Map, Load Game, Credits, Quit. Global toggles on the same
  screen: Standard Data, Show Intro, AI Chooses Personalities, Standard Sides Only, and a slider
  "Personalities: <limit>" (observed value Unlimited).
- **Select New Scenario**: two lists (World, Scenario) with scroll bars, a preview picture, Cancel / Okay.
- **Per-side setup screen** (after picking a scenario): scenario name at the top; **8 side panels** in a 2x4 grid
  (Archipelago has 8 sides); per panel: side name drawn in the side colour, a type icon, a type text, a personality
  text, the side's shield on the right, a coloured orb above the panel and small markers left/right/below (?).
  - **Type** is changed by clicking the type icon; it cycles **Warlord (Lvl 3) → Off → Human → Knight (Lvl 1) →
    Lord (Lvl 2) → Warlord (Lvl 3)** (the Human text did not render under Wine; icon matches the Human side) (?).
    Observed default: one Human side, all other sides Warlord (Lvl 3) (?: may be the saved preference).
  - **Personality** text ("No Personality") opens a Personalities screen per side: "Limit: <n>", "Total Points",
    a list of traits with effect and point cost, Cancel / Delete / Add / Okay. Traits observed (first page):
    Strong Strength +1 1pt, Very Strong +2 2pt *(updated by S-M3-02c §1: `3pt` in `Sagetext.tex` and `p1.png`)*, Herculean +3 5pt; Fast Move +3 1pt, Very Fast +6 2pt, Lightning +9
    3pt; Informed View +2 1pt, Farseeing View +4 2pt; Heroic hero 40% discount 1pt, Legendary 80% 2pt; Merchant
    items 80% discount 1pt; Famous mercs 40% discount 1pt, Renowned 80% 2pt; Disciplined production time -1 4pt;
    further: Rich income +5/city 1pt, Opulent (?), a "Double Chance Medals" 2pt entry (?); list longer than
    observed (?) *(full 22-trait list resolved in S-M3-02c §1)*. → **Personalities are per-side point-bought traits**, not AI behaviour types.
  - **Orb above a panel** opens a side chooser (shield preview, name field, list, Delete / Edit / New / Cancel):
    sides are picked/created/edited there (custom sides). **No colour picker was seen**; colour/shield belong to
    the side (?).
  - **Options panel** (right): difficulty Beginner / Intermediate / Advanced / Advanced Hidden / Psycho (observed:
    Intermediate); Turn Time Limit slider (None); Victory Conditions text (Last Warlord Standing); Duration slider
    (Unlimited) with Turns / Time choice; buttons Edit Options, EMail toggle, Main Menu, Begin Play.
  - **No team setting** on this screen (teams stay in-game diplomacy (?)).
- **Customize Options** (Edit Options): razing No Razing / On Capture / Any Time; Viewing Options: Spy on Enemies,
  Discover Ruins, See in Stacks, See in Cities, Hidden Map, Fog of War; Neutral Cities: Active, Weaker Armies,
  Stronger Armies; **City Setup: Scenario / (label not rendered, likely All Owned (?)) / One Each / Custom** with a
  slider; **Army Setup: Scenario / 1 Per City / (not rendered, likely 1–4 Per City (?)) / Custom** with a slider;
  Choose Capitols; Advisor, City Damage, Combat Dice (slider); Diplomacy, Hidden Ruins, Quests, Spells, Merchants,
  Mercenaries, Random Turns; Timed Vectoring, No Human Vector, a numeric slider (?); Preferences, Cancel, Okay.
  → the earlier "scenario / all owned / one each" and "1 per city / 1–4 per city" strings are the **City Setup**
  and **Army Setup** start options.
- Turn start of a human side shows a full-screen side banner (side name) that is dismissed by click; the map top
  bar shows the active side name and a wall clock (HH:MM, host local time).

## Redraw timing (S-M2-01, partial)
Source: two box-local black-box Wine 10.0 sessions on Xvfb using frame-change analysis of 60 fps `x11grab` captures of
the `640×480` game area without the X pointer (`-draw_mouse 0`) at one 60 Hz capture tick (`≈16.7 ms`) resolution:
(a) the 2026-10-30 session as above (`wined3d` GDI, `5–10 s` per case) for idle/menu/AI-turn/clock bullets, and
(b) a 2026-11-01 session on isolated Xvfb `:79` (`cnc-ddraw` GDI renderer, `128×160` `Archipelago`, `1.5–5.0 s`
captures per trial) for arrow-key and edge scrolling. Wine software rendering (`wined3d` / `cnc-ddraw` GDI) and X11
input delivery: **timing is indicative, not the native original (?)**; any Win32-internal event or timer mechanism
(`WM_KEYDOWN`, timer objects) is an inference from black-box frame timing and is marked **(?)**.
- **Menus / setup screens, idle**: no frame changes at all (static; no animation, no periodic redraw).
- **Pointer motion on a menu**: one redraw per pointer event (software-drawn game cursor): ≈50 changes/s at
  ≈60 Hz input, ≈6/s at 10 Hz input — i.e. **input-driven, no fixed frame rate**.
- **AI turn on the map, idle view**: no changes in a 10 s window (progress orb updates only as the AI advances).
- **Own turn on the map, idle**: two periodic animations with distinct periods: **water animation ≈300 ms per step**
  (18 ticks), 4-phase cycle (≈1.2 s period), affecting all visible water; a **sprite animation ≈200 ms per step**
  (12 ticks) local to an army/flag near the selected city (?: which sprite; whether water and sprite animations are
  driven by two independent periodic timers or by `×3` / `×2` multiples of a shared `100 ms` / 6-tick base map timer
  is **(?)**, and the `12`-tick sprite animation was not re-measured during scrolling **(?)**).
- **Top-bar clock** updates on the minute.
- **Arrow-key scrolling** (observed 2026-11-01 on `128×160` `Archipelago` during an own turn on isolated Xvfb `:79`, `640×480+0+0` window, `cnc-ddraw` GDI renderer, `ffmpeg -f x11grab -framerate 60 -draw_mouse 0` + Python frame-difference / template-shift analysis over both the `456×356` tactical viewport at `(36, 84, 456, 356)` where **`1 tile = 48×48 px`** — confirmed by `48 px` per-tile scroll shifts, `TERRAIN/DATA/plains0.PCX` (`a5316822`, `384×192` = `8×4` tile sheet; whether all `TERRAIN/DATA/*.PCX` share `384×192` is **(?)**), and `PICTS/ARMY0..8.PCX` (`PICTS/ARMY0..7.PCX` `43f860b5`, `PICTS/ARMY8.PCX` `86c92b74`, all `9/9` `576×96` = `12×2` sprite sheets), superseding the unmeasured `40×40 px` estimate in `S-M3-02b` §5 — and the `8×7 px` outer viewport box on the `100×125` strategic minimap at `(535, 4, 100, 125)` where `1 tile = 25/32 = 0.78125 minimap px` and the `456×356 px = 9.50 × 7.42` visible-tile span projects to `7.42 × 5.79` minimap px, drawn as a 1-px-thick rectangle from `(bx, by)` to `(bx + 7, by + 6)` = `7×6 px` stroke-to-stroke / `8×7 px` inclusive outer bounds; trial counts per sub-case below; **Wine + X11 timing is indicative, not native (?)**):
  - **Single key taps** (`xdotool key Left/Right/Up/Down`, `3` trials × `4` directions = `12` taps total, `3` trials per direction): every tap (`12/12`) steps the camera by **exactly `1 tile` (`48 px` tactical shift; `1 px` minimap box shift when `floor(tile × 25/32)` advances, quantisation rule extrapolated from the `25/32` ratio (?))**, with `0` extra repeat steps. The minimap box updates on the X11 key-injection frame (`0–1` ticks), whereas the tactical viewport redraws on the next **6-tick (`100.0 ms`, `10.0 Hz`) redraw slot** (inferred from black-box frame timing as immediate key-event handling on `WM_KEYDOWN` vs a `100 ms` periodic map timer **(?)**), lagging the minimap update by **`0–4` ticks (`0.0–66.7 ms`, mean `1.33` ticks = `22.2 ms`, median `1.0` tick = `16.7 ms`)**.
  - **Key held (`xdotool keydown`/`keyup`, `4` trials total with default X11 auto-repeat `660 ms` delay / `25 Hz` rate — `1` trial per direction: `Down` `3.5 s`, `Up` `3.5 s`, `Right` `3.0 s`, `Left` `3.0 s` — plus `3` trials × `1.5 s` hold on `Down` with `xset r off`)**:
    - **Mechanism**: with X11 auto-repeat disabled (`xset r off`, `3` trials × `1.5 s` hold on `Down`), holding the arrow key produces **only the single initial `1-tile` (`48 px`) step on `keydown` and `0` repeat steps while held** (`3/3` trials). From black-box X11 observation, held-key scrolling under Wine is driven by discrete X11 key-repeat events (`1 tile = 48 px` camera target advance per event) rather than internal key-state polling (inferred as `WM_KEYDOWN`-driven **(?)**; internal Win32 message handling and whether native Win95 DirectInput or `WM_KEYDOWN` repeat differs are **(?)**).
    - **Step rate (first-step delay vs repeat)**: under default X11 auto-repeat (`660 ms` delay, `25 Hz` = `40.0 ms` = `2.4` ticks/repeat), the **minimap box** steps `1 tile` on `keydown`, waits a first-repeat delay of **`40–42` ticks (`666.7–700.0 ms`, mean `40.5` ticks = `675.0 ms`, median `40.0` ticks = `666.7 ms`)**, and then repeats every **`2–5` ticks (`33.3–83.3 ms`, mean `3.04–3.09` ticks = `50.7–51.5 ms`, median `3.0` ticks = `50.0 ms` over `n = 200` steps; matches `60 / (25 × 25/32) = 3.072` ticks)**. The **tactical viewport** redraws its initial `1-tile` (`48 px`) step on the first 6-tick slot, waits **`36–42` ticks (`600.0–700.0 ms`)** for key repeat to begin, and then redraws on the **6-tick (`100.0 ms`, `10.0 Hz`) redraw grid** (inferred timer object **(?)**; across all `f >= 80` viewport redraws in the `4` directional trials: **median `6.0` ticks = `100.0 ms`, mean `5.14–6.39` ticks = `85.7–106.5 ms`, spread `1–18` ticks with observed interval set `{1, 2, 3, 4, 6, 12, 18}` ticks** — where `1–4`-tick sub-intervals occur when a 1-frame GDI blit tear splits a `6`-tick slot such as `3 + 1 + 2 = 6`, and `12`- or `18`-tick intervals occur when a `6`-tick step crosses uniform water with no pixel change until the `18`-tick water phase or at the end of the hold; across land-shift steps only, interval range is `6–18` ticks (`6–36` in `Up`) with median `6.0` ticks and mean `6.80–7.88` ticks).
    - **Step distance**: each key-repeat event (inferred `WM_KEYDOWN` **(?)**) adds `1 tile` (`48 px`), and at `25 Hz` (`40.0 ms`) repeat a single `6`-tick (`100.0 ms`) tactical viewport redraw slot coalesces at most `3` steps — **`1–3` tiles (`48–144 px`) per `100.0 ms` slot**, with `1 tile` (`48 px`) on partial slots at repeat startup/release and alternating **`2 tiles` (`96 px`) and `3 tiles` (`144 px`)** during steady `25 Hz` input (mean **`2.5 tiles = 120 px` per `100.0 ms` slot = `25.0 tiles/s = 1200 px/s`**). Larger **`4–5` tile (`192–240 px`, `4` tiles in `Down`/`Up`, up to `5` tiles in `Right`/`Left`) detected shifts** are **`12`-tick (`200.0 ms`) detected intervals** spanning two consecutive `6`-tick slots when the first slot shifts across uniform water without a pixel change (`2 + 2 = 4` or `2 + 3 = 5` tiles).
    - **Acceleration over `3.0–3.5 s` holds**: **none** (1st-half vs 2nd-half minimap repeat interval mean `3.00–3.11` ticks vs `3.04–3.11` ticks; tactical redraw distance remains `2–3` tiles per `6`-tick slot throughout).
    - **Water timer interaction**: the `18`-tick (`300.0 ms = 3 × 6` ticks) water animation shares the same 6-tick phase grid (whether via a single shared `100 ms` base timer or phase-aligned timers is **(?)**); on single taps and during held-key scrolling, every 3rd `6`-tick tactical redraw (`18` ticks apart) simultaneously advances the 4-phase water animation and shifts the camera without resetting, pausing, or drifting the water cycle.
- **Edge scrolling** (observed 2026-11-01 on `128×160` `Archipelago` during an own turn on isolated Xvfb `:79`, `640×480+0+0` window, `cnc-ddraw` GDI renderer, `ffmpeg -f x11grab -framerate 60 -draw_mouse 0` + Python frame-difference / template-shift analysis; pointer held at `0, 1, 2, 5 px` from each edge of the `640×480` window for `2.5–3.0 s`, `3` trials per distance and edge = `48` holds + `1` boundary-sweep probe; **Wine + X11 `cnc-ddraw` timing and edge hit-testing are indicative, not native (?)**):
  - **Trigger thresholds by edge (`0..639 × 0..479`)**:
    - **Left edge (`y = 240`)** and **Top edge (`x = 264`)**: **triggers at `0 px` (`x = 0` / `y = 0`) and `1 px` (`x = 1` / `y = 1`)** (`3/3` trials each); **does not trigger at `2 px` (`x = 2` / `y = 2`) or `5 px` (`x = 5` / `y = 5`)** (`0` steps in `3/3` trials each; active band is `0..1 px`).
    - **Right edge (`y = 240`)** and **Bottom edge (`x = 264`)**: **triggers at all four tested distances `0, 1, 2, 5 px`** (`x = 639, 638, 637, 634` and `y = 479, 478, 477, 474`; `3/3` trials each; boundary probe shows active band is `0..7 px` from the edge, `x >= 632` and `y >= 472`, with `0` steps at `>= 8 px`). Whether the narrower `0..1 px` Left/Top vs `0..7 px` Right/Bottom band is an original hot-zone asymmetry or a Win32 non-client border / `cnc-ddraw` cursor-clipping offset is unproven **(?)**.
  - **Step rate (first-step delay vs repeat, Wine-indicative (?))**: steps on the **6-tick (`100.0 ms`, `10.0 Hz`) redraw cadence** (inferred periodic timer **(?)**) at all triggering distances. First tactical viewport step occurs **`2–11` ticks (`33.3–183.3 ms`, typical `5–8` ticks = `83.3–133.3 ms`)** after the pointer enters the edge zone; subsequent tactical viewport steps occur every **`6` ticks (`100.0 ms`, median `6.0` ticks, `10.0 steps/s`; `1–12` ticks when 1-frame GDI blit jitter or uniform-water frames occur)** without a pause after the first step (whether native Win95 edge-scroll timing matches this `100 ms` cadence is **(?)**).
  - **Step distance & acceleration over `2.5–3.0 s` holds (Wine-indicative (?))**: unlike keyboard scrolling, **edge scrolling uses sub-tile pixel shifts with linear acceleration over the first `15` steps (`90` ticks = `1.50 s`)** (whether governed by an internal per-tick step table or timer delta in the native exe is **(?)**):
    - **Ramp phase (Steps `k = 1..15`, `0.0–1.50 s`)**: Step 1 shifts the tactical viewport by **`4 px`** (`1/12` tile), and each subsequent `6`-tick (`100.0 ms`) step increases the shift distance by **`+3 px`**: **`4, 7, 10, 13, 16, 19, 22, 25, 28, 31, 34, 37, 40, 43, 46 px`** (`d_k = 4 + 3(k - 1)` px, verified with `0.000` static-land pixel mismatch across all 4 directions and all triggering distances `0, 1, 2, 5 px`; cumulative ramp = `375 px = 7.8125 tiles` in `1.50 s`).
    - **Steady phase (Steps `k >= 16`, `1.50–3.0+ s`, `10–15` tile steps captured per `2.5–3.0 s` hold)**: from Step 16 (`1.50 s`) onward, step distance caps at **`48 px` (`1.0 tile`) per `6`-tick (`100.0 ms`) redraw** (**`480 px/s = 10.0 tiles/s`**) with no further acceleration over the `10–15` steady tile steps captured in `2.5–3.0 s` holds.
    - **Minimap box cadence during edge scroll**: during the initial `15`-step (`1.50 s`) sub-tile pixel ramp, minimap box steps space out at **`12–24` ticks (`200.0–400.0 ms`, 1st-half mean `10.52–11.44` ticks = `175.3–190.7 ms`)**; during the **`10–15` steady-phase tile steps** captured per `2.5–3.0 s` hold (`48 px / 6-tick`), observed minimap intervals form `[6, 6, 6, 12]` and `[6, 6, 12]` runs with **measured 2nd-half mean `7.66–7.71` ticks (`127.6–128.6 ms`, overall median `6.0` ticks = `100.0 ms` across `n = 360` intervals)**. Because only `10–15` steady tile steps were captured per hold, the integer-pixel quantisation rule and the full **`25`-step-per-`32`-tile (`192`-tick) cycle** — alternating four `[6, 6, 6, 12]` runs (`4` minimap px per `5` tile steps = `30` ticks) and three `[6, 6, 12]` runs (`3` minimap px per `4` tile steps = `24` ticks), with theoretical mean `192 / 25 = 7.68` ticks = `128.0 ms` — are **extrapolated from the `25/32 = 0.78125` px/tile ratio (?)**.
  - **Water timer interaction**: every 3rd `6`-tick (`100.0 ms`) edge-scroll redraw coincides with the `18`-tick (`300.0 ms`) water animation and advances both the water phase and the camera shift in the same frame without resetting or delaying the water cycle.
- Startup intro video runs in the 640x480 area; its frame rate under Wine software rendering was too low to be
  representative (?).
- Implication for D-016: in `realmrun`, event-driven redraw plus a single `100 ms` (6-tick) base map timer (driving active tactical scroll redraws at `×1 = 100 ms`, sprite animation at `×2 = 200 ms`, and water animation at `×3 = 300 ms`) and a per-minute clock reproduces the observed cadences while keeping idle menus at 0 redraws (whether the original executable uses a single unified `100 ms` base timer vs separate timers, and whether the `200 ms` sprite animation is phase-locked to it during scrolling, are **(?)**).

## SAGE RES layout spec (S-M3-01)

Status: 2026-10-30. Source: byte/structure measurement (python3 `struct`/byte scan — no `xxd` on the box) of the
owner's three SAGE resource files under `gamedata/install/DATA/`:
`War3.RES` (247492 B, sha256 `34d3b4fe…`), `War3Ed.RES` (118632 B, `0157449b…`), `mpwar3.res` (233352 B,
`00556301…`). **Method = LEGAL.md §4 observation / structure inspection only; LEGAL §6 Q1 is still open so NO
decompilation or disassembly of the game exe or the SAGE loader was done** — this is a black-box measurement of
the data files' byte layout. Facts only: no original bytes, no glyph/pixel data, no UI text, and no strings beyond
the few short *structural* tokens needed to name a field (the magic `[SAGE40]`, path prefixes `picts\`/`edpicts\`,
widget-name prefix `dlg_`, the generic face label `Arial`). Unproven interpretations are marked **(?)**. Feeds
T-M3-02 (`src/core/sage_res.{c,h}`).

**Nature of the container (read this first).** A `.RES` file is a **raw dump of in-memory SSG "SAGE 4" C++
containers**, written straight to disk. It therefore contains **live host pointers and uninitialised heap bytes**
interleaved with the meaningful data — exactly the "pointer-like junk after a field" pattern already documented for
the fixed-size records in S-M1-02, but pervasive here. Recurring 32-bit values such as `0x006cf270`, `0x5f829f93`,
`0xffffffff`, `0x7ce81000` are process addresses from the machine that wrote the file and **carry no portable
meaning — a reader must ignore them**. Consequence: a robust reader keys off the *sizes/counts* in the section
headers and the NUL-terminated name/reference strings, and must never dereference or validate the embedded
pointers. All multi-byte integers are **little-endian** (x86 dump); this is a hard assumption the reader must make
(flagged for ARM64 — decode via explicit byte shifts, see `tests/test_endian.c`).

### File header (offset 0, 0x28 = 40 bytes)
| off | size | type | field | observed / notes |
|---|---|---|---|---|
| 0x00 | 8 | char[8] | magic | exactly `[SAGE40]` (bytes `5b 53 41 47 45 34 30 5d`) in all three files — **validate** |
| 0x08 | 4 | u32 | version/format tag | `1` in all three (?) |
| 0x0c | 4 | u32 | reserved | `0` in all three (?) |
| 0x10 | 4 | u32 | font count `N` | `8` (War3.RES, War3Ed.RES), `7` (mpwar3.res) |
| 0x14 | 4 | u32 | font record size | `40` (0x28) in all three — stride of the font directory |
| 0x18 | 4 | u32 | font directory bytes | `N × 40` (320 / 320 / 280) — **invariant: `== count×40`** |
| 0x1c | 4 | u32 | reserved | `0` |
| 0x20 | 4 | u32 | — | `0x8200` (33280) in all three (?) |
| 0x24 | 4 | u32 | — | process pointer (`0x5f80…`) — **junk, ignore** |

The font directory begins immediately at **0x28**. `(0x10,0x14,0x18)` is effectively a `(count, recsize, nbytes)`
section header for the first section; the resource sections that follow use a 2-dword `(recsize, nbytes)` header
(below), with `count = nbytes / recsize`.

### Font directory (N records × 40 B, at 0x28)
Each 40-byte record describes one UI font. Only two fields are portable; the rest of the record is live pointers
(e.g. `0x004a0078`, `0x006cf270`, `0x5f829f93`, `0xffffffff`, `0x006cf254` repeat identically in every record of a
file — a dumped vtable/handle block). Measured fields:

| off (in rec) | size | type | field | notes |
|---|---|---|---|---|
| 0x00 | 4 | u32 | tag / flags (?) | `1` for records 0–1; reads `0x00005454` (`"TT\0\0"` → TrueType? **(?)**) for later records in War3*, `0x00006674` (`"tf"`) in mpwar3 — **(?)**, may be a 2-char type tag or dumped junk |
| 0x04 | 20 | — | runtime handle/pointer block | identical in every record of a file — **junk, ignore** |
| 0x18 | 4 | u32 | size/metric (?) | varies per record and per file: War3.RES `{0,11,20,16,9,12,48,14}`, War3Ed `{0,11,24,14,9,12,36,16}`, mpwar3 `{0,11,24,18,9,14,48}` — plausibly point size or a glyph/table count **(?)** |
| 0x1c | 4 | u32 | font id | sequential `1,2,3,4,5,6,7`; the **last** record repeats `2` (sentinel / different final-record layout **(?)**) |
| 0x20 | 8 | char[8] | face label | NUL-terminated if ≤7 chars, else **truncated to 8 with no terminator**. Observed structural values: `Arial` (fits+NUL+junk tail), `Uncial A…` (the "Uncial Antiqua" family, truncated to the 8-byte slot), and in mpwar3 a custom face stored as a filename stem+ext truncated to 8 (ends `.t`, i.e. a `…​.ttf` **(?)**). Treat as an 8-byte fixed slot; stop at first NUL, do not assume bytes past it are zero |

`mpwar3.res` uses a **different, bundled** font family (mpwar3 additionally carries 5 `*.ttf` reference strings in
its string pool — the font files it ships); `War3.RES`/`War3Ed.RES` reference the system Arial + the Uncial Antiqua
family. The engine loads the actual glyphs from TTFs on disk (T-M3-04: `FONTS/UNCIAL.TTF`; Arial → bundled
Liberation Sans), so the reader needs only the **face label + id** from this directory, not any glyph data.

### Resource record-array sections (after the font directory)
Immediately after the font directory (at `0x28 + fontDirBytes` — **0x168** for the 8-font files, **0x140** for
7-font mpwar3) comes a chain of **record-array sections**, each framed as:

```
section = recsize:u32 nbytes:u32 records:<nbytes bytes> trailer:12 ;   (* nbytes % recsize == 0 *)
```

i.e. an 8-byte header (record size, total record bytes), the packed fixed-size records, and a 12-byte container
trailer (dumped end/capacity pointers — junk). The next section begins at `cur + 8 + nbytes + 12`. **The first
five sections are consistent in record size across all three files** (strong signal this is the stable schema):

| # | recsize | nrecs (War3 / War3Ed / mpwar3) | content measured | role (?) |
|---|---|---|---|---|
| 0 | 60 | 165 / 166 / 164 | records each carrying one NUL-terminated name/reference: `picts\…` bitmap paths (~30/file), `edpicts\…` in the editor file, `dlg_…` widget/dialog names (18/file), plus live-pointer fields | **bitmap + widget/dialog resource table** |
| 1 | 52 | 56 / 51 / 51 | records with short NUL-terminated keys (animation/sound-style tokens) + pointer fields | named-resource table (?) |
| 2 | 32 | 206 / 208 / 205 | fixed 32-B records, small integer fields | id/index table (?) |
| 3 | 20 | 6 / 9 / 6 | fixed 20-B records; 640×480-space integers appear here | layout/geometry header rows (?) |
| 4 | 32 | 133 / 34 / 125 | fixed 32-B records; `0x280`(640)/`0x1e0`(480) dwords cluster here and just before | **widget geometry (x,y,w,h in 640×480)** (?) |

Each name-bearing record stores its string as a fixed-offset, NUL-terminated field with an uninitialised tail
(same rule as S-M1-02): truncate at the first `0x00`, keep the rest opaque. The in-record offset of the name and
the meaning of the surrounding small integers are **(?)** — the reader extracts the strings and the record
index; it does not need the pointer fields.

**Coordinate space:** the dword pair `0x00000280 0x000001e0` = **640 × 480** recurs throughout sections 3–4 and
the tail — UI geometry is authored in the fixed 640×480 render space (matches D-008 / D-010). `480` appears far
more often than `640` (full-height panels / per-row heights) **(?)**.

### Tail region (after section 4)
The remainder — the **bulk** of the file (≈ 85–223 KB of the 97–247 KB total) — is **not** a uniform record
array; the `(recsize,nbytes)` walk stops reproducing clean sections past section 4. It holds the per-screen
**layout trees** (nested widget geometry in 640×480 space) and the **UI string pool** (button/label text and the
remaining `picts\` bitmap references). Whole-file counts: `War3.RES` ≈ 5169, `War3Ed.RES` ≈ 2410, `mpwar3.res` ≈
4892 NUL-terminated ASCII strings ≥3 chars — most live in this tail. Its exact record grammar is **(?)** and is
**out of scope for T-M3-02's first pass**: the reader should expose the font directory + the five record-array
sections (fonts, names, bitmap/widget refs, geometry) and treat the tail as an opaque, string-scannable blob
until a follow-up spec (S-M3-01b) maps the layout-tree node format.

### Cross-file differences
- **mpwar3.res**: 7 fonts (not 8); bundled TTF family (face stored as a filename stem, 5 `*.ttf` strings in the
  pool); multiplayer resource set. Resource chain starts at **0x140** (shorter font dir).
- **War3Ed.RES**: the scenario-**editor** resource set — adds `edpicts\…` bitmap refs and ~18 absolute
  **`d:\…` build paths** (the developer's machine; present only in the editor file). Smaller overall.
- **War3.RES**: the main-game set; no `d:\` paths, no `.ttf` pool entries, Uncial Antiqua + Arial faces.
- No endianness or field-shift variation between files — every structural field is at the same fixed offset; only
  counts, the per-font size field, and the string pool differ. A value rebalance / content difference, not a
  format change (same conclusion as the `.rul` and `.ARM` findings in S-M1-01/02).

### Struct-like summary (normative subset a reader targets)
```
res_file   = file_header font_dir section* tail ;
file_header= "[SAGE40]" u32(version=1) u32(=0) u32(fontCount) u32(fontRecSize=40)
             u32(fontDirBytes) u32(=0) u32 u32 ;            (* 40 bytes; last two dwords junk *)
font_dir   = fontCount * font_rec ;                          (* at 0x28 *)
font_rec   = u32(tag?) byte20(ptr_junk) u32(size?) u32(id) char8(face_label) ;   (* 40 bytes *)
section    = u32(recsize) u32(nbytes) (nbytes/recsize)*record byte12(trailer_junk) ;
record     = <recsize bytes: small ints + fixed-offset NUL-term name/ref + ptr junk> ;
name_ref   = ascii_bytes NUL ;    (* face label, "picts\…"/"edpicts\…" bitmap path, or "dlg_…" widget name *)
tail       = <opaque layout-tree + string pool; grammar (?), S-M3-01b> ;
```

### Invariants a reader must validate
1. First 8 bytes == `[SAGE40]`; else reject (not a SAGE resource file).
2. `fontCount` (@0x10) in a sane range (observed 7–8; accept e.g. 1…64, reject 0 and absurd values).
3. `fontRecSize` (@0x14) == 40 and `fontDirBytes` (@0x18) == `fontCount × 40`; the font directory must fit in
   the file (`0x28 + fontDirBytes ≤ fileSize`).
4. For every section header: `recsize > 0`, `nbytes % recsize == 0`, and `header + 8 + nbytes + 12 ≤ fileSize`
   before trusting it as a record array; stop walking (treat the rest as tail) when this fails — it **will** fail
   after the stable sections, which is expected, not an error. *(Superseded in part by S-M3-02b §1: two empty
   screen blobs in `War3.RES` have `recsize == 0, nbytes == 0`, and the final section before EOF has no trailing
   12-byte prefix; skipping `(0, 0)` headers walks all 142 sections to exact EOF `0x3c6c4`.)*
5. Every name/reference field is read NUL-terminated within its record and **truncated at the first `0x00`**; bytes
   after the terminator are retained verbatim but never interpreted (they are uninitialised host memory).
6. **Never** dereference, range-check against the file, or re-serialise the embedded 32-bit pointer fields; a
   clean-room writer regenerates them as zero (byte-exact reproduction of an original is impossible — flag for any
   future editor/save-compat work).
7. Path references use `\` (DOS) separators and mixed case — resolve via the VFS case-insensitively and translate
   `\`→`/` (T-M1-01), same rule as the exe path templates.

### Synthetic-fixture recipe (for T-M3-02 CI — no game bytes)
Author a tiny valid `.RES` entirely from constants (little-endian), e.g. in the test's setup:
1. **Header (40 B):** `"[SAGE40]"`, then u32 `1`, `0`, `fontCount=2`, `40`, `fontDirBytes=80`, `0`, `0x8200`, `0`.
2. **Font directory (2 × 40 B):** per record write u32 `tag` (use `0` or `"TT\0\0"`), 20 bytes of filler (any
   constant — the reader must ignore it; include a non-zero byte to prove it does), u32 `size` (e.g. `12`), u32
   `id` (`1`, `2`), then an 8-byte face label (`"Arial\0"` + 2 filler bytes for rec 0; an exactly-8-char label
   with **no** terminator for rec 1, to exercise truncation).
3. **One resource section (recsize 60):** header u32 `60`, u32 `120` (2 records). In record 0 place a `dlg_…`
   widget name and in record 1 a `picts\…` bitmap path, each NUL-terminated at a fixed in-record offset (document
   the offset you choose; pad the rest with filler incl. post-NUL non-zero bytes). Append a 12-byte junk trailer.
4. **A second section with coordinates (recsize 32):** header `32`, `64` (2 records); in each record store x,y as
   small u32 and w,h as `640`/`480` to exercise geometry extraction.
5. Optionally append arbitrary "tail" bytes to confirm the reader stops cleanly at the first malformed section
   header and does not read past `fileSize`.

Assertions the fixture should drive: magic accepted; `fontCount==2`; both face labels read (one NUL-terminated,
one truncated-at-8); section 0 yields two refs (one `dlg_` widget name, one `picts\` bitmap path) with post-NUL
junk ignored; section 1 yields the 640×480 coordinates; a corrupted header (`nbytes % recsize != 0`, or
`recsize==0`, or running past EOF) is rejected / ends the walk without a crash or over-read. Also feed a
non-`[SAGE40]` buffer and assert rejection.

### Open questions (S-M3-01)
1. Meaning of the font-record `tag` @0x00 (`"TT"`/`"tf"`/`1`) and the per-font `size` field @0x18 (point size vs
   glyph/table count); why the last font record's id repeats `2`.
2. The in-record layout of sections 0–2 (offset of the name field, meaning of the small integers; what section 1's
   52-B records key and what the 32-B section-2 table indexes).
3. The tail grammar: the per-screen layout-tree node format (widget type, parent/child links, hit regions, text
   and bitmap refs, font id per widget) and the string-pool structure — **the real deliverable for the UI
   engine**, deferred to **S-M3-01b** (gates T-M3-03's hit-testing / rendering fidelity, not T-M3-02's reader).
4. How a widget references a font (by the id @0x1c?) and a bitmap (by section-0 index or by `picts\` path?) — (?).
5. Whether the 640×480 coordinates are absolute screen rects or parent-relative — needs the tail grammar + L3
   screen-by-screen comparison vs Proton (T-M3-04).
6. Small sample (3 files, one install): counts/field values are lower bounds; re-confirm on a full L2 pass.

### Tail layout tree (S-M3-01b)

Status: 2026-10-30. Same method and files as S-M3-01 (LEGAL §4 observation / byte-structure measurement with
python3 `struct`; **no decompilation or disassembly** — LEGAL §6 Q1 still open). Inputs: `War3.RES`
(sha256 `34d3b4fe…`), `War3Ed.RES` (`0157449b…`), `mpwar3.res` (`00556301…`). This resolves S-M3-01's deferred
tail and feeds **T-M3-03** (`src/ui/` widget engine + hit-testing). **Facts only** — no original bytes, no UI
display text (strings are counted/categorised, never reproduced), only structural tokens (`[SAGE40]`, `picts\`,
`dlg_`). Interpretations not provable by structure alone are marked **(?)**; the dumped-pointer caveat from
S-M3-01 applies throughout (every value in the `0x004…`/`0x5f…`/`0x6c…`/`0xbf…`/`0x3220…` range is a live host
pointer or float-bits of host memory and **must be ignored**).

#### Headline: the tail is *not* opaque — the section framing continues
The single most important correction to S-M3-01: the `(recsize:u32)(nbytes:u32)(records)(12-B trailer)` section
framing **does not stop after section 4**. S-M3-01 reported the walk "stopping" there only because its reader
applied a `recsize ≤ 4096` sanity cap; **remove the cap and the identical framing continues to end-of-tail**. After
the five fixed record-array sections comes a **chain of further framed sections**, almost all **single-record**
(`recsize == nbytes`, so `nrec == 1`) — each one a dumped container blob holding one screen/dialog's layout.
Measured whole-tail walk (recsize cap removed, invariants `recsize>0 ∧ nbytes%recsize==0 ∧ hdr+8+nbytes+12 ≤ EOF`):

| file | # framed sections (incl. 0–4) | first blob (section 5) at | chain ends at | then … |
|---|---|---|---|---|
| War3.RES | 55 | 0x5eb0 | `(0,0)` sentinel @ **0x1cfe8** | string pool [0x1cff0 .. 0x3c6c4] ≈ 128 KB (**52 %** of file) |
| mpwar3.res | 55 | 0x5c28 | `(0,0)` sentinel @ **0x1c784** | string pool [0x1c78c .. 0x38f88] ≈ 117 KB (**50 %** of file) |
| War3Ed.RES | 45 | 0x5204 | runs to ≈EOF @ 0x1ccec (no clean `(0,0)`) | ≈636 B trailer only (**~0 %**) |

> **[Superseded in part by S-M3-02b §1]:** The `(0, 0)` pair at `0x1cfe8` (`Sec 55 / Blob 50` in `War3.RES`, and
> `Sec 123 / Blob 118` at `0x38f40`) is an **empty 0-widget screen section** (`recsize = 0, nbytes = 0`), not a
> chain terminator. Continuing past `(0, 0)` headers (and allowing 0 trailer bytes after the final section at EOF)
> walks **`Sec 56..141`** across `0x1cff0..0x3c6c4` to exact EOF in `War3.RES` (**142 sections total**; **134
> sections** `Sec 0..133` in `mpwar3.res`; **46 sections** `Sec 0..45` in `War3Ed.RES`). Region `[B]` is therefore
> `Sec 56..141` (with inline widget strings), not a separate string pool. See S-M3-02b §1.

So the tail = **[A] a blob chain** (the per-screen layout containers) **+ [B] a trailing string pool**. The chain is
**real, not coincidental** alignment: (a) in `War3.RES` and `mpwar3.res` the walk converges on an exact `(0,0)`
dword pair after 55 sections (probability ≈ 0 by chance); (b) the per-blob `recsize` sequence is **near-identical
between the two main files** — 45 of 55 section sizes are **bit-for-bit equal** and 48 of 55 within 64 B — because
they describe the **same UI screens** with only per-file content differences. `War3Ed.RES` (the editor) has a
different, shorter chain and a negligible trailing pool.

#### Finding screen / dialog roots
- **Section 0** (recsize 60) is the **root/resource index**: 18 `dlg_…` dialog/screen identifier names + 31
  `picts\…` bitmap paths per main file (S-M3-01). These `dlg_` identifiers **do not recur verbatim** anywhere in
  the blob chain or the string pool (set intersection = 0). Therefore the layout blobs are **addressed
  positionally — by their index in the framed chain — not by name (?)**; a reader enumerates screens by walking the
  chain, and maps a screen to its section-0 name/`picts\` art by order/index, not by string match.
- **Section 3** (recsize 20, 6–9 records) is the **screen-canvas table**: it concentrates the `0x280`/`0x1e0`
  (640/480) dwords (10 of them in War3's 6 records) — i.e. the full-screen bounds each layout tree is laid out
  inside. Section 4 (recsize 32) is the per-widget geometry companion (S-M3-01).
- One framed blob ≈ **one screen or dialog** (?). Blob count (~50 single-record blobs) is the right order of
  magnitude for the game's screens + dialogs; exact 1-blob-to-1-screen correspondence is **(?)** (some blobs may be
  shared sub-panels or non-layout containers).

#### Node record (the 44-byte base node)
Small blobs decode cleanly. The 264-byte blob at **chain index 8** in *both* main files is exactly **6 × 44-byte
records** and is almost pure small integers (no pointer junk), exposing the node layout. Columns (u32, little-endian)
for the `type==19` records, with War3 / mpwar3 values side by side:

| col | off | field (?) | War3 | mpwar3 | notes |
|---|---|---|---|---|---|
| 0 | +0 | **node type / class code** | 19 | 19 | numeric widget class (vocab below) |
| 1 | +4 | **node id / ordinal** | 1,2,4 | 1,2,4 | sequential within the blob |
| 2 | +8 | **x** | 226 | 226 | pixels, 640-space |
| 3 | +12 | **y** | 84/120/102 | 84/120/102 | pixels, 480-space |
| 4 | +16 | flag / style (?) | 1 | 1 | small |
| 5 | +20 | **w** | 144 | 144 | pixels |
| 6 | +24 | **h** | 10 | 10 | pixels |
| 7 | +28 | field (?) | 10 | 10 | small (align / spacing?) |
| 8 | +32 | **font-id (?)** | **7** | **3** | **the only column that differs between files** — a per-file resource index, consistent with a font id (War3 has 8 fonts, mpwar3 7; see S-M3-01 font dir) |
| 9 | +36 | field (?) | 1 | 1 | small |
| 10 | +40 | field (?) | 2 | 2 | small |

Records of **other classes reuse the same 44-B frame but reinterpret cols 4–10** (polymorphic): e.g. the `type==1`
record in the same blob carries `w,h` = 440×195 in cols 9–10 (a panel-sized rect), zeros elsewhere. **Nodes are
variable-length**: a node that carries inline content (a label string + the object's dumped runtime pointers) is
followed by an 88-B-ish payload that breaks the 44-B grid (observed as rows of ASCII text + `0x3220…` pointer
bytes). So the stream is **“a 44-byte base record, optionally followed by a variable inline payload”**, *not* a
fixed array — there is **no single global node stride** (confirmed: a vtable-anchor stride search found only 3
aligned hits in the big 8720-B blob; the region is dominated by inline strings). A reader must parse node-by-node
using the class code to decide whether/what payload follows (exact payload framing **(?)** — the length is not a
cleanly isolated field).

#### Node type-code vocabulary (numeric classes)
Heuristic node scan over the whole blob chain (accept a 44-B record iff `1 ≤ col0 ≤ 64 ∧ x<640 ∧ y<480 ∧
0<w≤640 ∧ 0<h≤480 ∧ flag<16`), code → count:

| file | observed class codes (most frequent first) |
|---|---|
| War3.RES | 19(333) 1(208) 17(111) 18(81) 21(61) 10(48) 5(45) 4(43) 3(35) 23(22) 6(14) 2(7) |
| mpwar3.res | 19(308) 1(201) 17(110) 18(79) 27(71) 21(60) 10(55) 5(49) 4(41) 3(37) 23(21) 6(14) |
| War3Ed.RES | 1(256) 19(231) 18(111) 21(88) 4(55) 6(46) 17(40) 5(37) 27(36) 10(22) 23(14) 3(6) |

The class alphabet is **stable across files** — roughly `{1,2,3,4,5,6,10,17,18,19,21,23,27}`. Codes **19** and **1**
dominate (likely the commonest controls — label/button and container/panel, **order (?)**); the **editor** file
shows a different mix (more `1`, fewer `19`; `27` more common), as expected for editor-only widgets. The **meaning
of each code is (?)** — they are reported as numeric classes for T-M3-03 to switch on; map code→widget behaviour by
L3 screen comparison vs Proton (T-M3-04), not from these bytes.

#### Geometry: units, space, absolute-vs-relative
- Coordinates are **u32** (not u16): a 640×480 rect scan over the blob chain finds **9102 u32** candidate rects vs
  **1 u16** in War3 (9070 vs 8 in mpwar3) — overwhelming. w,h and x,y are plain pixel u32s (e.g. 226,84,144,10).
- Candidate rects satisfy the **absolute** 640×480 envelope (`x+w ≤ 640 ∧ y+h ≤ 480`) at scale — consistent with
  **rects authored as absolute screen coordinates** in the fixed 640×480 space (S-M3-01 coordinate space; D-008/
  D-010), *not* parent-relative. This **leans absolute** but is **(?)**: an absolute-fitting rect set cannot fully
  exclude parent-relative children whose parents start near the origin. **Partially answers S-M3-01 OQ5**
  (absolute); final confirmation still needs the T-M3-04 screen-by-screen compare.
- **Hit region**: no separate hit rectangle is distinguishable from the node rect; treat the node's `(x,y,w,h)` as
  the hit region for T-M3-03 until proven otherwise **(?)**.

#### Parent / child / sibling structure
No portable **explicit** link field was isolated — any dword large enough to be a node offset/pointer sits in the
dumped-pointer range and is junk. The tree is therefore expressed **implicitly**, by one of: (a) **containment** —
one blob = one screen subtree and the node order within the blob is a pre-order/sibling walk; (b) the small cols
4–10 of container-class nodes encoding **child counts / first-child ordinals** (the `type==1` record's `col1=3`
then `1,2,1` pattern is consistent with a count + id list, **(?)**). A reader for T-M3-03 should build the tree
**from node order within a blob** and treat depth/parent as derived from container nodes, not from a stored pointer.
**Exact nesting encoding = (?)** — the chief remaining unknown.

#### Text, bitmap and font references
- **Font** → a **small per-node id** (col 8 above; the only field that tracks the file's font count). Matches
  S-M3-01 OQ4's "by the id" hypothesis — the id indexes the S-M3-01 font directory **(?)**.
- **Text** → stored **inline** in the node's variable payload (the ASCII rows that break the 44-B grid) and/or in
  the trailing **string pool** (below); a node references pool text by **offset/index (?)** — a clean pool-offset
  field was not isolated. (Counts only — no UI text reproduced.)
- **Bitmap** → by the **section-0 `picts\` entry**: `picts\…` paths occur **only in section 0** (31 in War3, 0 in
  the tail), so a node names its art by **section-0 index / path** rather than storing a path inline **(?)**.

#### String pool (region B, after the chain)
> **[Superseded by S-M3-02b §1]:** Region B (`0x1cff0..0x3c6c4` in `War3.RES`, starting with `0x07` which is the
> 12-byte container prefix `(7, 51, 0)` following empty `Sec 55`) is actually **`Sec 56..141`** (86 further
> screen/dialog blobs whose widget records carry inline strings), not a standalone string pool.

- Exists as a large trailing region **only in the main-game files** (War3 ≈128 KB / 52 %; mpwar3 ≈117 KB / 50 %);
  the **editor file has none** (its strings live inline in the blob chain). This is the bulk UI-text store.
- Structure: **NUL-terminated ASCII** runs (War3: 3309 runs ≥3 chars, **92 % immediately NUL-terminated**), mostly
  **single-NUL-separated** back-to-back (modal gap-to-next = 1 byte), **interleaved with binary** (the region does
  not start on a string boundary — first byte `0x07` — so it is *not* a pure flat pool; records/counters sit between
  runs). Recurring stride-44 and stride-80 gaps inside the pool mirror the 44-B node record, i.e. the pool also
  contains **node-like sub-records with inline text** rather than being text-only.
- String length histogram peaks at 3–8 chars (button/label-sized tokens). **No `*.ttf` / `picts\` / `edpicts\`**
  strings occur in the pool — those stay in the font dir / section 0.

#### Section 0–4 → node linkage (summary)
`section 0` = name+bitmap index (dialog roots, `picts\` art); `section 3` = 640×480 screen-canvas bounds;
`section 4` = per-widget geometry companion; `sections 1–2` = id/key tables (S-M3-01 OQ2, still (?)). Nodes link to
these **by index/order**, consistent with the dumped-container model (no cross-section pointers survive the dump).
**Partially answers S-M3-01 OQ2** for the tail side: the tail does not re-encode section-0 names, so sections 0–4
are the **lookup tables** the positionally-indexed nodes resolve against.

#### Cross-file differences (tail)
- **War3.RES ↔ mpwar3.res**: same chain shape (55 sections), 45/55 blob sizes identical — the **same screens**;
  differences are per-node content (e.g. font-id col 8 = 7 vs 3) and the pool contents (multiplayer vs single).
- **War3Ed.RES**: shorter chain (45 sections), **no clean `(0,0)` sentinel / no trailing pool** (strings inline),
  a **different widget-class mix** (more class `1`, `27`), and the **18 `d:\…` build paths appear inside the blob
  chain** (dev-machine paths; S-M3-01) — all 18 `d:\` hits are in region A, none in a pool.
- As in S-M3-01: **no endianness or field-shift variation** between files; only counts, per-node content, and the
  presence/size of the trailing pool differ. A content rebalance, not a format change.

#### Invariants a T-M3-03 reader must hold
> **[Superseded in part by S-M3-02b §1]:** Invariant 1 below stopped at `Sec 55` (`0x1cfe8`). To load all 137
> screen/dialog blobs (`Sec 5..141`), a reader must treat `(recsize == 0, nbytes == 0)` as an empty 0-widget
> section and advance past its 8-byte header + 12-byte next-section prefix (and allow the final section at EOF to
> omit the 12-byte next-section prefix); see S-M3-02b §1 and `BACKLOG.md`. Also note that `cls=17` sprite nodes are
> 24 bytes (`6 × u32`) rather than 44 bytes (S-M3-02b §1).

1. Walk the framed chain with the S-M3-01 section rule **but without a `recsize` upper cap**; stop on a `(0,0)`
   header **or** when `hdr+8+nbytes+12 > EOF`. Both are normal chain terminators, not errors.
2. Each chain section after #4 is (almost always) `nrec==1`; treat its `nbytes` payload as **one screen/dialog
   blob** to be parsed node-by-node.
3. Parse a node as a **44-byte base record**; use `col0` (class code, expect it in the observed alphabet) to
   decide whether a variable inline payload follows, and advance by 44 + payload. **Never** trust a dword in the
   pointer range as a link, length, or offset; derive tree depth from node order / container nodes.
4. Read every inline/pool string **NUL-terminated, truncated at the first `0x00`**, bytes after the NUL opaque
   (S-M3-01 rule 5). The trailing pool may be absent (editor) — that is valid.
5. Geometry is **u32 x,y,w,h in 640×480**; clamp/validate against the section-3 canvas; a clean-room writer emits
   nodes with zeroed pointer/payload fields (byte-exact reproduction impossible — S-M3-01 rule 6).

#### EBNF (normative subset; (?) parts flagged)
```
tail        = blob_chain  chain_end  string_pool? ;
blob_chain  = screen_blob* ;                         (* sections 5…k, almost all nrec==1 *)
screen_blob = u32(recsize) u32(nbytes=recsize) node_stream byte12(trailer_junk) ;
chain_end   = u32(0) u32(0)                           (* main files *)
            | <EOF reached: hdr+8+nbytes+12 > filesize> ;   (* editor file *)
node_stream = node* ;
node        = base44 payload? ;                       (* payload presence keyed by class (?) *)
base44      = u32(class) u32(id) u32(x) u32(y) u32(flag?) u32(w) u32(h)
              u32(?) u32(fontid?) u32(?) u32(?) ;      (* 44 bytes; cols 4,7,9,10 class-dependent (?) *)
payload     = <inline NUL-term label + dumped runtime pointers; framing (?)> ;
string_pool = (asciiz | record_with_inline_text | binary)* ;   (* main files only; mixed, not flat *)
asciiz      = ascii_bytes NUL ;                        (* UI text; never reproduced here *)
class       ∈ {1,2,3,4,5,6,10,17,18,19,21,23,27, …} ;  (* numeric widget classes; semantics (?) *)
```

#### Synthetic-fixture recipe (for T-M3-03 CI — no game bytes)
Extend the S-M3-01 fixture (header + font dir + five sections) with a tail, built entirely from constants so the
*engine* is exercised without any original layout bytes:
1. After section 4, append a **section-3-style canvas record** giving `640,480` bounds for screen 0.
2. Append two **screen blobs** as framed single-record sections: for each, write `recsize = nbytes = N`, then a
   `node_stream`, then 12 filler (junk) trailer bytes.
   - Blob 0 (a simple dialog): three 44-B base nodes — a **container** (class 1, rect 0,0,640,480), a **label**
     (class 19, rect 40,40,200,16, fontid 1) with a short inline payload = a NUL-terminated test string **followed
     by non-zero filler** (to prove the reader stops at NUL and skips the junk payload), and a **button** (class 19,
     rect 40,80,120,24, fontid 1). Document your own payload-length convention in the test — the engine contract is
     "advance by 44 + declared payload", independent of the original's (?) framing.
   - Blob 1: one container + one node whose rect deliberately **overflows** (`x+w > 640`) to exercise clamp-to-canvas.
3. Write the **`(0,0)` chain terminator**, then an optional small **string pool** (a few NUL-separated ASCII tokens
   starting after one filler byte, to mimic the "not-flat" pool) — and also run the test **with the pool absent**
   (editor-style) to prove both are accepted.
Assertions T-M3-03 should drive: chain walked without a recsize cap; two screen blobs found; nodes parsed with
correct `(class,x,y,w,h,fontid)`; variable payload skipped at the NUL with junk ignored; **hit-test** a click at a
point inside the button's rect hits the button and a click in the container-but-not-button area hits the container
(front-most / deepest node wins); an out-of-canvas rect is clamped; pool-absent file still parses; a malformed
blob header (`nbytes % recsize != 0` or running past EOF) ends the walk without over-read.

#### Answers to S-M3-01 open questions (tail side)
- **OQ2 (tail portion):** sections 0–4 are the lookup tables; the tail does **not** re-encode their names — nodes
  index them positionally. The in-record offsets of sections 1–2 themselves remain (?).
- **OQ3:** the tail grammar is the **framed blob-chain + string pool** above; the per-node **44-B base record** and
  **numeric class vocabulary** are measured; exact per-class field semantics, parent/child encoding, and pool-offset
  referencing remain (?).
- **OQ4:** **font = small per-node id** (col 8, the only field that tracks font count) → indexes the font dir (?);
  **bitmap = by section-0 `picts\` entry** (paths live only in section 0) (?).
- **OQ5:** coordinates are **u32 in 640×480** and fit the **absolute** envelope → **leaning absolute screen rects**;
  final confirmation needs T-M3-04 screen compare. (OQ5 downgraded from open to **likely-absolute (?)**.)

#### Remaining (?) for T-M3-03 / later passes
1. Exact **per-class field map** for cols 4–10 and the **variable payload framing** (how a node's inline length is
   encoded) — the chief unknown; resolve by L3 compare vs Proton (T-M3-04), not more byte-staring.
2. **Parent/child/sibling** encoding (containment-order vs an in-node child-count/first-child field).
3. **Node → string-pool** reference mechanism (offset vs ordinal); why the pool interleaves binary.
4. **Blob ↔ screen** correspondence (1:1 vs shared sub-panels) and why `War3Ed.RES` lacks the `(0,0)` sentinel.
5. Small sample (3 files, one install) — counts are lower bounds; re-confirm on a full L2 pass (shared with
   S-M3-01 OQ6).

## Research priorities after the RES spec

1. SAGE `.RES` layout (drives all screens) – LEGAL §6 Q1 is still open, so **no decompilation** of the SAGE
   loader; black-box play + structure observation only (hex, record sizes, magics, string inventory via
   `rea search`), document fields as facts.
2. MAP/TERRAIN/TERRCOL/SCENARIO.DAT → render a scenario map in the static viewer (M1 exit criterion).
3. SAV format (needed for save compatibility; optional – native saves could be own format).
4. W3C decompression (only if we want to import packs without war3cmpn).

## Warlords III Code Patch fix spec (S-M5-W3CP)
Clean-room spec for **T-M5-05** (`src/game/fixes/`). The Code Patch (W3CP, v1.q10.3, by trixy) is two DLLs that patch
the original exe in memory, so nothing of it can run in realmrun; every fix is **reimplemented from this prose**.
Permission (incl. disassembly of the patch): `docs/legal/trixy-W3CP-permission-2026-10-30.md`.
Sources (archive inputs gitignored, sha256 in `gamedata/rea/S-M5-W3CP-input-hashes.sha256.txt`, archive sha256 in
`manifests/mod-archives.sha256.txt`):
- **[R]** the patch's own `README.txt`, `version.md` (changelog 1.q8–1.q10) and `technical.md` (vanilla notes);
- **[M]** the public ModDB page https://www.moddb.com/mods/warlords-iii-code-patch (read 2026-10-30);
- **[C]** comments of the shipped `wl3-code-patch.cfg` and the `wl3-code-patch-no-tweaks.cfg` ("min") preset;
- **[B]** structure-only reading of the patch bundle `wl3-code-patch.bin` (spec-side, `rea analyze` + a small parser):
  group names, number of patch sites per group, and the **changed constants**. No addresses, bytes, code or
  pseudocode are transcribed; interpretations from [B] are marked (?) until trixy or observation confirms them.

Bundle structure [B]: a header, a check that the target exe is the Darklords Rising 1.02 build, then one record per
cfg group listing its patch sites (53 byte-patch sites plus hook sites; a group is skipped when its cfg line is
commented out) and one unnamed always-on group (loader infrastructure (?)).
Class: **fix** = vanilla bug, **ux** = display only, **bal** = balance tweak. W3CP's shipped cfg enables every group
except `production-time`; the "min" preset keeps only fix/ux groups plus `ai-skills`.

**realmrun defaults (D-011):** `codepatch_fixes=on` (master, advanced off-switch); per group an advanced key
`codepatch.<group>` (group = W3CP name without `wl3-`), defaults = **W3CP shipped cfg** (all on except
`production-time`). Open for Ziji (?): shipped cfg vs "min" as our default. `codepatch_fixes=off` must give vanilla
behaviour exactly (L3 parity runs against the Proton handheld install, which has **no** W3CP, always use `off`).
Version 1.q9 note [R]: W3CP never patches save files; realmrun applies changed *creation* values (hero hits,
garrisons) only when the object is created, like W3CP.

| # | W3CP group | class | sites [B] | vanilla behaviour | W3CP behaviour | src |
|---|---|---|---|---|---|---|
| F-01 | `diplomacy-bugs` | fix | 10 | several disposition terms are computed in the wrong direction (see "Disposition update" below); a side's dispositions only update when that side's own update runs, so values lag | terms applied in the right direction; any update recomputes the full side×side table | R, C |
| F-02 | `diplomacy-bugs` (bribery bias) | bal | (in F-01) | bribery changes the *briber's* disposition (no-op for a human player, disposition is AI-only) | additionally every **1000 gp** bribed cumulatively by P to S raises S's **permanent bias** toward P by 1; counted on the bribed side's turn; inherent enemies need ≈40 000 gp | R, C |
| F-03 | `diplomacy-mod` | ux | 1 | Diplomatic Report mood text from ire bands (below); "Trust" shown for ire < 5 | sides that would accept **peace shown blue**, **alliance green**; "Trust" only at ire 0 (computer sides offer/accept alliances only at ire 0 [R]) | R, C, B |
| F-04 | `acid-lightning-bugs` | fix | 4 | an army hit by Acid Rain does not strike back with its own Lightning; an attacker's Lightning ignores the defender's (Lightning) Warding | both behave as the manual describes: acid-hit army still retaliates; Warding blocks attacker Lightning (manual wording → S-M5-01 (?)) | R, C, B |
| F-05 | `spell-weighing-bug` | fix | 1 | AI spell valuation gives a weight to unused effect slots of spells with fewer than the maximum effects | empty effect slots weigh 0 | R, C |
| F-06 | `spells` | bal+fix | 7 | spells amplify (×2 / ×3) at caster level **6 / 9**; active-effect amplification is erratic (exact misbehaviour (?)) | amplify at **3 / 8**; summoning and hits-increase spells amplify only once, at 8 (cfg comment says "no amplification for summoning" – conflict (?)); amplification of already-active effects on level-up made consistent | R, C, B |
| F-07 | `ai-skills` | bal | 3 | AI weights Move and Group Warding level-up skills very high; deterministic-looking spell choice | those weights nerfed; randomness added to skill and spell choice. [B]: a multiplicative random factor (≈40–80 %) appears replaced by an additive offset (≈ −11…+21) (?) | R, C, B |
| F-08 | `print-conquered-city` | ux | 1 | Victory view after conquering does not state the city level | Victory view also shows the conquered city's level | R, C |
| F-09 | `low-space-bug` | fix | 1 | false "low disk space" warning on large disks | warning suppressed. **realmrun: n/a** (no such check exists; document, no code) | R, C |
| F-10 | `version` | ux | 1 | main-menu version "1.0" | "1.q10". **realmrun: n/a** (own version + credit, `docs/CREDITS.md`) | C, B |
| F-11 | `hp` | bal | 7 | maximum hits **4**; hero base hits per class 1/2/3 | maximum hits **7** everywhere the cap applies (combat, items, level-ups, display); heroes whose class base is 1/2/3 get **3/5/7** (new heroes only) | R, C, B |
| F-12 | `neutrals` | bal | 1 | with the *Strong Neutrals* game option, a neutral city's garrison is filled by random producible creatures until summed base strength reaches **2/4/6** for city level 1/2/3 (0 for none) | targets **3/6/10**; without the option unchanged | R, B |
| F-13 | `city` | bal | 4 | city income independent of level (?) | income × **0.5 / 1 / 1.5** for level 1/2/3 (rounding (?)); armies produced in a level-2 city **+4 move**; level-3 city **+4 move, +1 hits** | R, C |
| F-14 | `upkeep` | bal | 2 | army upkeep per army (garrisoned ⅓) | total upkeep **+1/16 of its base value per city owned** (i.e. × (1 + cities/16) (?), rounding (?)) | R, C |
| F-15 | `quest-penalty` | bal | 4 | cancelling a quest blocks new quests for **2/3/4 turns** (by quest difficulty (?)) | blocked only for the **cancel turn** (AI never had a cancel penalty [R]); and only **one quest *taken* per turn** (per side or per hero (?)); completing is not limited (complete an old one, take and complete a new one the same turn) – refusal message "no more quests today" | R, C, B |
| F-16 | `quest-communism` | bal | 2 | a quest belongs to one hero; that hero's death fails it | quest is bound to whichever hero is **currently active**: any hero of the side advances/completes it; quest-hero death does not fail it | R, C |
| F-17 | `quests` | bal | 4 | gold quest easy 1d400+200, medium 1d600+600; hunt quest medium 1d10+10, hard 1d20+20 | gold **1d100+100 / 1d200+300** `[P]` *(supersedes the earlier S-M5-W3CP `1d300+200` taken from `version.md` `[R]`, which differs from the patch bytes; `technical.md` lists vanilla values only; see §"W3CP details resolved from the patch (S-M5-W3CP-b)" row `F-17` and `docs/BACKLOG.md` `12j-fix`)*; hunt **1d5+5 / 1d6+11** | R, C, B, P |
| F-18 | `sites-income` | bal | 2 | special-site income small (per-site step +2 (?)); stables +2 move | gold sites "an order of magnitude" more: ports **10**, troves **20**, fields **30**, mines **50** gp/turn (site-name mapping from [M]/cfg (?)); stables **+4** move | R, M, C, B |
| F-19 | `map-view` | bal | 2 | sage "reveal part of the map" reveals a small area | reveals a large area, same as `RuinSageMapSize VeryHigh` (Frontier.rul already sets VeryHigh → for the Frontier preset F-19 may be a no-op (?)) | R, C |
| F-20 | `production-time` | bal | 2 | minimum production time **1** turn; mercenary/ally quest rewards valued by a 3×5 production-point table: easy 3,4,5,6,7; medium 8,10,12,14,16; hard 12,14,16,20,24 (row = quest difficulty, column (?)) | **default OFF in W3CP.** min **2** turns (after bonuses), production +1 turn [R 1.q10] (?: only one changed site found); table easy **2,3,4,5,6**, medium **6,7,8,10,12**, hard unchanged | R, C, B |

Ire bands of the Diplomatic Report (vanilla, [B] + screen (?)): disposition `< 5, <10, <15, <20, <30, <40, <60, <90, ≥90`
→ 9 mood texts from best ("Trust") to worst; F-03 makes the first band `< 1`. Peace/alliance eligibility rule (?).

### Disposition update (vanilla, [R] technical.md, paraphrased)
Disposition **d(S→M)** ∈ 0…100 is S's ire toward M (0 = no ire). Recomputed per update (start value (?)) as a sum,
then clamped to 0…100:
- +1 per visible foreign city linked to one of M's cities (city-relation semantics (?)), credited to its owner;
  +4 to the owner of each visible city whose preferred side is dead;
- S at war with M **+10**; allied **−100**; S offered M an alliance **−5**; per ally A of M: **−5** if S is also
  allied with A, **+5** if S is at war with A;
- treachery: +10 per treachery against M, and per treachery against a third side T: +10 if M is allied with T,
  +5 at peace, +1 at war;
- bribery: **−**(bribe amount / 50) (or **−**(bribe amount / 13) under a condition (?); `[R]` specifies subtraction from ire — clarifies the earlier unsigned phrasing);
- razing: +5 per razed city if allied, +20 otherwise; heroes: +5 per hero the other side has more;
  armies: +5 per 5 armies more; permanent bias added;
- city preferences: +5 if a city prefers another side, +5 for a city preferring M owned by someone else, +2 for a
  city whose preferred owner is M's ally (owner ≠ preferred not checked (?)).
**Bug (F-01):** vanilla applies the treachery, bribery, razing, hero-count, army-count and permanent-bias terms
from the wrong side's point of view (e.g. the traitor's ire toward its victims changes instead of everybody's ire
toward the traitor; M's own bias is used instead of S's). W3CP applies each from the side that suffered it.
Exact per-term direction resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → **Q1** `[P][R]`; L1 tests assert each term separately on synthetic states.

### Other vanilla facts from technical.md [R]
- **Quest generation** (paraphrase): quest type and target are picked with distance and target-strength limits by
  difficulty; this is the base for F-15…F-17 (details → S-M5-01, (?) until written).
- **Model/view split**: battle and move outcomes are decided before the view animates them (sounds can play
  before the animation) – realmrun keeps model results independent of rendering (ARCHITECTURE `game/`).

### Former open questions (resolved in S-M5-W3CP-b)
1. **Q1 (F-01 / F-02 disposition terms & bribery):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q1 (all six term directions vanilla vs W3CP, cumulative `floor(bribe / 1000)` permanent-bias delta, and full 8×8 table loop `[P]`; vanilla `/50` vs `/13` condition and pre-modifier base ire remain `(?)` in unpatched exe).
2. **Q2 (F-03 Diplomatic Report colours):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q2 (keyed solely by the listed side's signed 8-bit permanent bias toward the viewing side: `> 0` ire-band colour, `== 0` blue peace-eligible, `< 0` green alliance-eligible `[P]`).
3. **Q3 (F-06 active-effect & summoning amplification):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q3 (vanilla mixed 0-based thresholds `5/8` with 1-based `6/9` in the level-up rescaling loop; W3CP rescales by `floor(val * M(new) / M(old))`, amplifies hits-increase spells once at level 8, and never amplifies summoning spells `[P]`).
4. **Q4 (F-07 AI skill/spell weighting & randomness):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q4 (Move multipliers `15/10/5` at `<15/<19/≥19` → `7/4/2` at `<20/<30/≥30`, Warding `6/5/3` → flat `5`, caster spell weight `20` → `10`, and multiplicative `trunc(w * (1d40 + 80) / 100)` → additive `max(0, w + (1d21 - 11))` in `[-10, +10]` `[P]`).
5. **Q5 (F-13 / F-14 rounding):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q5 (both use unsigned integer bit-shift floor division: city income `floor((base_income * city_level) / 2)` via `>> 1`, and per-side upkeep `base_upkeep + floor((base_upkeep * cities_owned) / 16)` via `>> 4` `[P]`).
6. **Q6 (F-15 quest limit & cancel penalty):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q6 (the 1-quest-per-turn cooldown is per side in an 8-side array, set to `1` when quest offers are generated; vanilla cancel penalties `2/3/4` turns across the 3 quest difficulty tiers are all replaced by `1` `[P]`).
7. **Q7 (F-18 site incomes & F-20 production time / reward tables):** resolved in §"W3CP details resolved from the patch (S-M5-W3CP-b)" → Q7 (`.SIT` file hook maps identifier strings `goldmine→50`, `field→30`, `trove→20`, `stable→4` while code patches raise Port gold `2→10`; `.ARM` file hook adds `+1` build turn to every unit template on load separately from the `1→2` turn minimum clamp, and the 3×5 reward table indexes the 5 `.rul` relative tiers `VeryLow..VeryHigh` across 3 reward pools `[P]`).


## Scenario map DAT spec (S-M4-01)

Status: **measured, reader-ready for the container/placement layer, terrain-tinted tile rendering, and
the movement/city/side field layers that feed T-M4-04 (movement/fog) and T-M4-05 (cities/production/turn
loop); map-cell class/graphic/area/structure/road bytes and the TERRCOL/CITY/AREA/WORLD layouts resolved
(§"Cell and table semantics (S-M4-01c)"), TERRAIN movement layer / MAP +4/+5/+7 theme bytes / CITY
economy+production / SIDES per-side content / MISC parameter block resolved (§"Movement, city and side
fields (S-M4-01d)"); residual numeric encodings noted (?)**. 2026-10-30, extended 2026-10-31. Role:
clean-room spec; engine: Claude (Opus 4.8).
Method: LEGAL.md §4 observation/structure measurement of DATA files only — own Python `struct`
tooling; aggregate size/offset/range scans, no decompilation or disassembly of any executable.

Corpus: the owner's own Warlords III: Darklords Rising / *Frontier* install, `SCENARIO/` with
**112 scenario directories**, each holding `MAP.DAT, TERRAIN.DAT, TERRCOL.DAT, CITY.DAT,
SCENARIO.DAT, RUIN.DAT, SITE.DAT, ITEM.DAT, AREA.DAT, SIDES.DAT, MISC.DAT, WORLD.DAT,
STRAT_L.BMP, STRAT_S.BMP` (+ per-scenario `*.INI` and `HeroNm*.Dat`, covered elsewhere). Measured
a 12-scenario representative sample spanning all six observed map sizes plus whole-corpus size and
invariant scans over all 112. SHA-256 list of the inspected files (168 entries):
`gamedata/rea/S-M4-01-input-hashes.sha256.txt` (gitignored, local-only). Audit + reproduce script:
`docs/research/S-M4-01-input-audit.md`. (The earlier Codex run reported zero inputs because it scanned
`gamedata/install/`; the scenario data lives under the Frontier install's `SCENARIO/`.)

No original terrain/city/ruin/site/area/side names, scenario text, palette entries or payload bytes
are reproduced here — only structure (offsets, sizes, counts, endianness, value ranges). Every `(?)`
marks an interpretation not yet proven by measurement.

### Conventions common to the scenario files

Little-endian throughout. Record tables begin with a `u16` element count at offset 0 immediately
followed by fixed-stride records (same one-record family and NUL-terminated/uninitialised-tail string
convention as §"M1 record spec (S-M1-02)"). Name slots are a fixed 16 bytes at record offset 0,
NUL-terminated, remaining bytes uninitialised (observed name length ≤ 15). File names are
case-insensitive (resolve via the VFS index, §"Case-insensitivity").

### MAP.DAT — tile grid ✅ (layout) / 🟡 (per-cell semantics)

18-byte header = nine `u16`:

| off | field | meaning |
|---|---|---|
| +0 | `width` W | map width in tiles (observed 32, 40, 60, 80, 100, 128) |
| +2 | `height` H | map height in tiles (observed 40, 50, 75, 100, 125, 160) |
| +4 | `rowStride` | row stride in **tiles** = next power of two ≥ W (observed 32/64/128) |
| +6 | `log2(rowStride)` | exponent of +4 (observed 5/6/7) |
| +8 | `rowStride*H` | padded tile count |
| +10 | 250 | constant = STRAT_L.BMP height (minimap rows) |
| +12 | 200 | constant = STRAT_L.BMP width (minimap columns) |
| +14 | 0 | reserved |
| +16 | 0 | reserved |

Payload = `rowStride * H * 10` bytes = an array of **10-byte cells**, row-major, x fastest, one row
= `rowStride` cells. Only the first W cells of each row are in-map; the padding cells `x∈[W, rowStride)`
are zero-filled (measured: all-zero in the padding region). File size is therefore exactly
`18 + rowStride*H*10` with no trailing bytes.

Per-cell 10 bytes, in-map value ranges across the whole corpus, with the meanings established in
§"Cell and table semantics (S-M4-01c)" below (items still `(?)` are unproven):

| off | corpus range | meaning |
|---|---|---|
| +0 | 0..245 | tile **graphic / appearance** index ✅ (large per-scenario domain, varies tile-to-tile) |
| +1 | 0..98 | terrain **class / type** ✅ (small per-scenario domain, contiguous regions; exact row-index into TERRAIN/TERRCOL `(?)`) |
| +2 | 0..254 | **area index** into AREA.DAT ✅ (only the 256-record AREA form; else ≡0) |
| +3 | 0..68 | **structure / overlay type** ✅ (2 = ruin, 3 = city, 4 = site, 0 = none; +64 high-bit variants) |
| +4 | 0..244 | per-scenario-**constant** map-global byte (map/tileset/theme or uniform init?) (?) |
| +5 | 0..242 | per-scenario-**constant** map-global byte (uniform across every in-map cell) (?) |
| +6 | 0..252 | terrain-derived secondary field (class +1 determines it ~0.66) (?) |
| +7 | 0..108 | per-scenario-**constant** map-global byte (?) |
| +8 | 0..255 | opaque per-tile byte (not determined by class/graphic) (?) |
| +9 | 0..15 | **road / path network** nibble ✅ (sparse, connected chains) |

The terrain-class column **is now established**: +1 is the terrain class (small, spatially contiguous
per-scenario domain) and +0 the finer graphic variant (large, tile-to-tile domain) — see
§"Cell and table semantics (S-M4-01c)". Preserve all ten bytes verbatim; the remaining `(?)` bytes
(+4..+8) must still be treated as opaque, and observed minima/maxima are not format-wide limits.

### TERRAIN.DAT — terrain table 🟡

Fixed **508 bytes** in all 112 scenarios, content per-scenario. Header: `u16 count`@0 = the scenario's
**terrain-type count** (observed 10/14/15/22, mean 16; 112/112) and `u16`@2 = a format tag (= 2 in
109/112). The body is the terrain-type definition table: a set of **name-bearing records** each with a
short NUL-terminated ASCII type tag plus movement/graphic numeric fields (so the record stride is not a
single fixed value — a name-slot layout, not a flat matrix; the earlier 14×36 / 36×14 guess is
withdrawn). The type count roughly tracks both the number of distinct MAP +1 classes and the number of
populated TERRCOL records, but the exact per-record field layout and the +1↔row mapping stay `(?)`.
§"Movement, city and side fields (S-M4-01d)" resolves the file's role as a **terrain-SET definition**
(type name tags + `"NxN"` tile-graphic blocks + road overlays + three rough-terrain move-bonus category
labels + a fixed-offset movement-type sub-table with passability-shaped `0xFF` masks); the numeric
per-move-type cost cells stay `(?)`.

### TERRCOL.DAT — terrain colour table ✅ (layout) / 🟡 (keying)

Fixed **1942 bytes** in all 112 scenarios; per-scenario content. It is a **little-endian `u16` array**:
**8-byte header + 23 records × 84 bytes (42 `u16`) + 2-byte trailer** (`8 + 23*84 + 2 == 1942`). Each
populated record's leading **7 `u16` are palette indices** — a shade ramp for that terrain type —
followed by a short count/flag tail; the rest of the 84-byte slot is zero. **8..17 records are populated
per scenario** (mean 14.4 ≈ the TERRAIN type count). The ramp entries are always ≤ 255 (**0/18032**
exceed 255), i.e. a **direct palette index, not an RGB triple**; most ramps are non-decreasing (~0.64),
the remainder (water/coast-like types) use a non-ramp colour set with a few packed-byte-pair values.
Keyed by **record slot = terrain type** (?); the slot↔MAP +1 and slot↔TERRAIN row mappings stay `(?)`.
(Corrects the earlier byte-level "≈66-byte stride" estimate → 84-byte record stride.)

### CITY.DAT — city placements ✅ (container) / 🟡 (fields)

`u16 count` @0, then `count` × **208-byte** records. Size invariant `size == 2 + count*208` holds
112/112; observed counts 7..80 cities. Fields: `name[16]`@0 (NUL-terminated); **tile coordinate
`u16 x`@162, `u16 y`@164** (proven: in-bounds `x<W, y<H` for all 4730 cities over all 112 scenarios,
unique per scenario, x reaches ~0.92·W). **Owner/side** byte @169: 0 = neutral (~73 % of cities), a
nonzero value is a side id whose active-slot membership checks out for ~94 % of cities (consistent with
the earlier 104/112); the exact base/neutral encoding is a residual `(?)`. **City size/level tier**
byte @166: values 1/2/3 present for ~99.6 % of cities (0 rare) — a production/size class. §"Movement,
city and side fields (S-M4-01d)" resolves more fields: defence @160 (base 100), gold/income @167
(rises with level), graphic style @168 (0..3, indexes the 4 MISC city-style tags), and **up to four
produced army-type name tags @170..~205** (the city production list; neutral cities carry them). Mana
tier (@159 = 0/1/5), capital marker and @128..159 cells remain opaque (?).

### SCENARIO.DAT — scenario metadata 🟡

375 or 376 bytes; per-scenario content (112 distinct). Holds scenario metadata and embedded
NUL-terminated string fields (title/author-like regions near offsets 44–59) (?). It does **not**
echo map W/H nor city/ruin/site counts as `u16` anywhere (checked every offset): the authoritative
map dimensions are MAP.DAT’s header, and table lengths come from each table’s own count field.

### RUIN.DAT — ruin placements ✅ (container) / 🟡 (fields)

`u16 count` @0, then `count` × **192-byte** records. `size == 2 + count*192` holds 112/112; counts
2..~47. `name[16]`@0; **coordinate `u16 x`@148, `u16 y`@150** (proven in-bounds + unique over all
2381 ruins). Remaining bytes = guard/reward/flags, opaque (?).

### SITE.DAT — site placements ✅ (container) / 🟡 (fields)

`u16 count` @0, then `count` × **154-byte** records. `size == 2 + count*154` holds 112/112; an empty
table is exactly 2 bytes (count 0) — one such scenario observed. `name[16]`@0; **coordinate
`u16 x`@148, `u16 y`@150** (proven in-bounds + unique over all 2515 sites). Remaining bytes opaque (?).

### ITEM.DAT — scenario item table 🟡

Fixed **362 bytes** in all 112 scenarios; per-scenario content (79 distinct). Note this per-scenario
`ITEM.DAT` is distinct from the 216/218-byte global `ITM` item-definition records of §S-M1-02.
Structure (header/record split) unresolved (?); treat as an opaque fixed-size scenario item block.

### AREA.DAT — named regions 🟡 (optional)

**Optional** (absent in 9/112 scenarios). When present: an array of **34-byte records**, count =
`size / 34` (every corpus size is divisible by 34; observed 7..256 records); there is **no leading
count field** — the file is exactly `count*34` bytes. Each record is dominated by a name slot
(`name[≤34]`@0). Record 0 is a constant default-region signature in most scenarios (an ASCII region
label) (?). Two forms occur: a **short named list** (7..73 records, 64 scenarios) and a **256-record
table** (39 scenarios). **Tile→area binding is proven for the 256-record form only**: MAP cell byte +2
is the per-tile area index into it — `max(+2) < area-record-count` in 103/103 scenarios, and +2 is
nonzero (i.e. actually indexes areas) in 35 scenarios, **all** of which carry a 256-record AREA.DAT;
with the short-list form or no AREA.DAT, +2 ≡ 0 (no per-tile area index).

### SIDES.DAT — sides/players ✅ (container) / 🟡 (fields)

> **[Superseded by S-M3-02c §5]:** `SIDES.DAT` (`4068 B`) is actually **9 fixed 452-byte records with no 4-byte
> header (`9 × 452 == 4068`)** — Slots `0..7` are the 8 player sides and Slot `8` is the 9th record for
> `Neutrals`. Under the true `9 × 452` alignment, every field is at a fixed in-record offset (`u8@0` active flag in
> `{0, 1}`, `char[32]@1` name, `char[128]@33` description, `char[9]@161` colour tag, `4 × char[9]@170..205` hero
> tags, `u16@206` army count, `u16@210` in `{0..3}` `(?)`, `i16@216` in `{-1, 0, 1, 2}` `(?)`, `char[32]@228`
> leader title, `20 × char[9]@260..439` unit tags), and across the 112 shipped scenarios **`2..8` player slots**
> (`Slots 0..7`) have `u8@0 == 1` (**575 active player slots** total, plus Slot `8` active in `112/112`). The
> `4 + 8 × 508` slicing below shifted each slot `s` by `4 + 56·s` bytes into string data, producing the legacy
> `3..7` (`596` slots) count and masking the fixed offsets. See S-M3-02c §5 and `BACKLOG.md`.

Fixed **4068 bytes** = 4-byte header + **8 side records × 508 bytes** (`4 + 8*508 == 4068`).
Per-scenario content (112 distinct). A side slot whose first byte is nonzero is "active"; the active
count (= playable sides) is 3..7 across the corpus (6 most common, confirmed). The 508-byte record is
**dominated by several NUL-terminated text/name fields plus numeric fields**; a corpus-wide column scan
finds **no fixed offset holding a clean 0..7 side-colour ordinal**. §"Movement, city and side fields
(S-M4-01d)" resolves the record content: each active side = **name + description + shield/colour NAME
tag + army-set tags + hero-type tags** (the eight standard colour-name tags each appear in 93..112/112,
confirming colour is a named reference, not a numeric ordinal). The variable-length per-field offsets and
the human/computer control-level enum remain `(?)`.

### MISC.DAT — scenario parameters 🟡

Fixed **348 bytes** in all 112 scenarios; per-scenario content (105 distinct). §"Movement, city and side
fields (S-M4-01d)" resolves this as the **Miscellaneous-Data block**: packed name tags + numeric fields
holding the scenario's **ruin-type and site-type slots** (≤ 8 each), the **4 city-style name tags** (what
CITY @168 indexes), a **ruin-monster name + strength table**, and a **world-name reference** — not a
turn/victory rules block (no clean rules field map found here or in SCENARIO.DAT). Exact slot offsets and
the monster strength-field stride remain `(?)`.

### WORLD.DAT — world tag 🟡 (optional)

**Optional** (absent in 11/112). Two sizes only: **9 bytes** (85 scenarios) or **44 bytes** (16). It is
a **NUL-terminated world/campaign name string**: the 9-byte form is name (≤ 8 chars) + NUL; the 44-byte
form is the name + NUL followed by a second copy of the name and a few numeric bytes. A world/campaign
identifier (the name text is not reproduced here).

### STRAT_L.BMP / STRAT_S.BMP — pre-rendered minimaps ✅

Windows BMP, 8 bpp BI_RGB, bottom-up, 256×RGBQUAD **embedded** palette (not WAR3.PAL), per §S-M1-02.
STRAT_L is **200×250**, STRAT_S **100×125** (exact 2:1). Both fill their whole frame regardless of map
size; the map is a uniform scale of the minimap because every map is 4:5 (W/H = 0.8 for all 112), so
`scale = 200/W = 250/H` and tile (x,y) ↦ minimap pixel `(⌊x·200/W⌋, ⌊y·250/H⌋)`. These are
**pre-rendered thumbnails**, not a lossless per-cell terrain lookup: per-tile colour purity against
any single MAP cell byte is low (the thumbnail blends detail and overlays markers). The viewer can
display STRAT_L/S directly as the minimap (via SDL_LoadBMP / §S-M1-02 BMP reader); it must not try to
reconstruct terrain classes from them.

### Cross-scenario invariants a reader must validate

All verified 112/112 unless noted:
1. **MAP.DAT**: `rowStride == nextPow2(W)`, `header[6] == log2(rowStride)`, `header[8] == rowStride*H`,
   `header[10]==250`, `header[12]==200`, `header[14]==header[16]==0`, and
   `fileSize == 18 + rowStride*H*10` exactly. Reject on any mismatch; never assume `W*H` payload.
   W/H ratio is 4:5 for every shipped map (useful sanity check, not a hard format limit (?)).
2. **Record tables** CITY/RUIN/SITE: `fileSize == 2 + count*stride` with stride 208/192/154; an empty
   SITE table is exactly 2 bytes. Reject truncated/over-long files; bound count by remaining length.
3. **Placement coordinates**: `x < W` and `y < H` (both `u16`), coords at CITY+162/+164, RUIN+148/+150,
   SITE+148/+150. Cities are unique per tile; validate against MAP.DAT dimensions before overlaying.
4. **Fixed-size tables** TERRAIN(508)/TERRCOL(1942)/ITEM(362)/MISC(348)/SIDES(4068) and the two BMPs
   (51078/13578) have identical sizes in every scenario; reject on size mismatch. SIDES = `4 + 8*508` *(superseded
   by S-M3-02c §5: `9 * 452 == 4068`, no 4-byte header)*.
5. **Optional files**: AREA.DAT (`count*34`, no count header) and WORLD.DAT (9 or 44 B) may be absent;
   a reader must treat absence as "no areas / no world tag", not an error, and must distinguish absent
   from empty.
6. Preserve unknown cell bytes and opaque record fields verbatim; observed minima/maxima are **not**
   format-wide validity limits. The class/graphic/area/structure/road cell bytes and the
   TERRCOL/CITY-owner/AREA/WORLD layouts are resolved in §"Cell and table semantics (S-M4-01c)" — a
   renderer may tint tiles by +1 via TERRCOL and overlay structures by +3 / roads by +9; MISC/ITEM/
   SCENARIO and full SIDES-field semantics remain `(?)`. A renderer must still bound every table index
   (e.g. +2 < AREA record count, TERRCOL slot < 23) before dereferencing.

### Synthetic-fixture recipe (tests; no copied bytes)

All fixtures are generated at test time from these measured rules — never copy game bytes, names or
colours. A reader/viewer test set:

- **MAP.DAT**: pick an asymmetric small map, e.g. W=5, H=6 → `rowStride = nextPow2(5) = 8`,
  `log2=3`, header = `{5,6,8,3,8*6=48,250,200,0,0}`, payload `8*6*10 = 480` bytes. Fill in-map cells
  (x<5) with distinct arbitrary byte patterns per column and leave padding cells (x∈[5,8)) zero. Expect
  the reader to report W=5,H=6, rowStride 8, 30 in-map tiles, and to round-trip every in-map cell.
- **CITY/RUIN/SITE.DAT**: write `u16 count`, then count × {208/192/154}-byte records: arbitrary 16-byte
  NUL-terminated names, coordinates placed at opposite legal corners (e.g. (0,0) and (W-1,H-1)) at the
  measured offsets, other bytes arbitrary. Expect exact count, in-bounds unique coordinates, and
  `size == 2 + count*stride`. Include an empty SITE table (2 bytes).
- **SIDES.DAT**: `4 + 8*508`; mark N side slots active (nonzero first byte). Expect N active sides. *(Superseded by
  S-M3-02c §5: `9 * 452 == 4068`; see `BACKLOG.md` for the follow-up update to `src/core/scenario.{c,h}`.)*
- **AREA.DAT**: `count*34` bytes, no count header; expect count = size/34; also test the file absent.
- **WORLD.DAT**: 9-byte and 44-byte variants, and absent.
- **Negative cases**: truncated MAP header/payload; `fileSize != 18+rowStride*H*10`; `rowStride` not a
  power of two or < W; a record count that overruns the file; a city coordinate ≥ W or ≥ H; an AREA
  size not divisible by 34; a STRAT BMP with wrong dimensions. Each must be rejected with a diagnostic,
  not silently accepted.

Passing these fixtures validates the **container + placement** reader (T-M4-02) and a minimap/overlay
viewer (T-M4-03, using STRAT_L/S + city/ruin/site markers). §"Cell and table semantics (S-M4-01c)"
below resolves the terrain-class / graphic / area / structure / road cell bytes and the
TERRCOL/CITY/AREA/WORLD layouts needed for **terrain-tinted tile rendering** (T-M4-03) and adds the
matching fixtures; MISC-parameter, full SIDES-field and garrison/army-list semantics (T-M4-04/05)
remain on the open items below.

### Open (?) items

Resolved by §"Cell and table semantics (S-M4-01c)" below (with evidence counts): former item 1 (class
= +0 graphic / +1 class; +2 area index, +3 structure type, +9 road, +4/+5/+7 map-constant), item 3
(TERRCOL layout = `u16` palette-index records, 84-byte stride), item 4 (CITY owner @169 + size @166),
AREA↔tile binding and WORLD meaning. Further resolved by §"Movement, city and side fields (S-M4-01d)"
below (with evidence counts): TERRAIN.DAT role (terrain-SET definition = type/graphic/road/move-bonus/
movement-type table, not a flat matrix); MAP +4/+5/+7 (= map-level terrain-set/theme selector, **fog
ruled out** — fog/explored is runtime per-side state, not in MAP.DAT); CITY economy/production (defence
@160, gold @167, graphic style @168, up to four produced army-type tags @170+); SIDES per-side content
(name + description + colour-NAME tag + army-set + hero-type tags; colour is a named reference, not a
0..7 ordinal); MISC.DAT role (Miscellaneous-Data block: ruin/site/city-style slots + ruin-monster
name+strength table + world name). Still open:

1. The numeric TERRAIN per-type × per-move-type movement-cost/passability encoding (the `0xFF`-run masks
   are passability-shaped `(?)`) and the exact MAP +1 ↔ TERRAIN-row / TERRCOL-slot index mapping.
2. MAP cell byte +8 (opaque per-tile) and +6 (terrain-derived, ≈ 0.66); the secondary map flag +7.
3. The per-tile road nibble +9 internal encoding (style vs direction — it is **not** a simple N/E/S/W
   bitmask; agreement with the neighbour-connectivity bitmask hypothesis was chance-level ~0.50).
4. CITY mana-production tier (@159 = 0/1/5 enum), the capital marker (no clean per-city boolean — likely
   bit-packed or side-recorded), the @128..159 numeric cells; RUIN/SITE record payload.
5. SIDES per-field offsets and the human/computer control-level enum (variable-length text slots); any
   turn/victory/rules field map (not found as a clean layout in MISC.DAT or SCENARIO.DAT); MISC slot
   offsets/strides and the monster strength-field stride.
6. AREA.DAT per-record fields beyond the name; the short-list AREA form's role (not tile-indexed).

### Cell and table semantics (S-M4-01c)

2026-10-31. Role: clean-room spec; engine: Claude (Opus 4.8). Method: LEGAL.md §4 observation/structure
measurement of DATA files only — own Python `struct` tooling (per-cell value histograms, spatial
autocorrelation, cross-file index-bound and set-membership checks, STRAT_L minimap cross-correlation);
no decompilation or disassembly. Corpus: all 112 scenarios under the owner Frontier install `SCENARIO/`;
input hash list (1100 entries) `gamedata/rea/S-M4-01c-input-hashes.sha256.txt` (gitignored, local-only).
No original terrain/city/area/side/world names, scenario text or payload bytes are reproduced — only
offsets, counts, ranges and formulas. Signals are cross-checked; `(?)` marks what is still unproven.

**MAP cell byte meanings.** Three independent signals (per-scenario distinct-value count, 4-neighbour
spatial smoothness, and STRAT_L tile-colour correlation), measured over all 112 scenarios, agree:

- **+0 = tile graphic / appearance index.** Large per-scenario domain (16..96 distinct, mean 59; corpus
  ≤ 245) and **low** spatial smoothness (neighbour-equality ≈ 0.31 → changes tile-to-tile). Highest
  byte→minimap-colour purity of the ten bytes. The fine appearance/variant selector.
- **+1 = terrain class / type.** Small per-scenario domain (4..34 distinct, mean 14 ≈ the TERRAIN
  type count) and **moderate–high** smoothness (≈ 0.78 → contiguous terrain regions). +1 is not a dense
  0..N row index (corpus max 98 > type count), so it is a terrain-type **code** with its own numbering;
  the code→TERRAIN-row / TERRCOL-slot mapping is `(?)`.
- **+2 = area index into AREA.DAT** (256-record form only): `max(+2) < area-record-count` in 103/103
  scenarios that have AREA.DAT; nonzero in 35 scenarios, all with a 256-record AREA.DAT; else ≡ 0.
- **+3 = structure / overlay type.** At the proven placement coordinates +3 is **3 at cities, 2 at
  ruins, 4 at sites** (dominant value for each over all 4730 cities / 2381 ruins / 2515 sites; nonzero
  ~7.6× more often on structure tiles than the map baseline). 0 = plain; +64 (66/67/68) = rare variant.
- **+9 = road / path network.** A nibble (0..15), sparse (~4 % of in-map tiles nonzero), with 0.84 of
  nonzero tiles adjoining another nonzero +9 tile → connected chains; concentrated along cities/ruins,
  ≈ 0 at sites. It is **not** a cardinal-direction bitmask (bit↔neighbour agreement ≈ 0.50, chance).
- **+4, +5, +7 = per-scenario-constant map-global bytes.** Uniform across every in-map cell (+5 is
  single-valued in 112/112, +4 and +7 in 106/112) and drawn from only 8 / 8 / 22 distinct corpus-wide
  values — a replicated map-level field (tileset/theme selector or uniform fog/visibility init?) `(?)`.
- **+6** partly tracks the terrain class (+1 determines +6 in ≈ 0.66) — a terrain-derived secondary
  field `(?)`; **+8** is opaque (not determined by +0 or +1) `(?)`.

**Table layouts.** TERRCOL.DAT = `u16` LE palette-index table, `8-byte header + 23 × 84-byte records +
2-byte trailer`; 7 leading palette indices per populated record (all ≤ 255, 0/18032 over → index not
RGB), 8..17 records populated per scenario. TERRAIN.DAT = `u16 count`@0 (10..22) + name-bearing
type records. CITY owner @169 (0 = neutral) / size @166 (1..3). AREA 256-record form is the tile-indexed
one. WORLD.DAT = NUL-terminated world name. (All detailed above in the per-file subsections.)

**Synthetic-fixture additions (T-M4-03 terrain-tinted render).** Generated at test time from the rules
above — never copy game bytes, names or palette entries. Extend the W=5,H=6 MAP fixture:

- **Terrain-class / graphic layer:** fill +1 with a few arbitrary class codes in contiguous rectangular
  blocks (e.g. three regions) and +0 with a per-tile-varying graphic index within each block; expect
  the renderer to tint by +1 (via TERRCOL) and vary the tile glyph by +0.
- **TERRCOL fixture:** `8-byte header + 23 × 84-byte u16 records + 2-byte trailer` (= 1942 B); populate
  N (≤ 17) records whose first 7 `u16` are arbitrary ascending indices in 0..255 and leave the rest
  zero; expect the reader to report N populated records, 7 palette indices each, and reject a record
  whose ramp entry exceeds 255 if the reader enforces the palette-index bound.
- **TERRAIN fixture:** 508 B with `u16 count`@0 = N and `u16`@2 = 2; expect the reader to report N.
- **Structure / area / road layers:** set +3 = 3/2/4 on the city/ruin/site tiles written by the
  CITY/RUIN/SITE fixtures, +2 to small in-range area indices (with a matching 256-record AREA.DAT, and a
  separate case where AREA is the short-list form and every +2 = 0), and +9 to a short connected chain
  of nonzero nibbles between two cities. Negative cases: +2 ≥ AREA record count; +9 as an isolated
  single nonzero tile (allowed, but flagged as a non-chain); a TERRCOL slot count > 23.

### Movement, city and side fields (S-M4-01d)

2026-10-31. Role: clean-room spec; engine: Claude (Opus 4.8). Method: LEGAL.md §4 observation/structure
measurement of DATA files only — own Python `struct` tooling (per-offset value histograms, per-field
constancy/uniformity scans, cross-file correlation, NUL-terminated-token extraction), with the owner's
shipped Scenario-Editor instructions text used only as a meaning source (paraphrased; no quotation).
No decompilation or disassembly. Corpus: all 112 scenarios under the owner Frontier install `SCENARIO/`
(TERRAIN/MAP/CITY/SIDES/MISC across all 112; 4730 city records); input hash list (gitignored, local-only)
`gamedata/rea/S-M4-01d-input-hashes.sha256.txt`. **No original terrain / city / army / side / monster /
world names, scenario text, byte dumps or palette entries are reproduced — only offsets, counts, ranges
and formulas.** Every `(?)` marks an interpretation still unproven by measurement.

This subsection resolves the T-M4-04 (movement/fog) and T-M4-05 (cities/production/turn-loop) blockers
left open above: the TERRAIN movement layer, the MAP map-constant bytes +4/+5/+7 (fog question), the
CITY production/economy fields, the SIDES per-side fields, and the MISC parameter block. The owner's
editor text names the editable fields these files back — per city: up to four produced army types, a
city graphic style, a level, and gold and mana production; per side: a name, a shield/colour, an army
set, hero types, and a human/computer control level; a Miscellaneous-Data screen holding the ruin/site
monster names and strengths, the world, and the scenario's ruin/site/city type slots (≤ 8 ruin, ≤ 8
site, 4 city styles). The measurements below pin those fields to the files.

**TERRAIN.DAT is a terrain-SET definition, not a per-unit movement-cost matrix** (resolves open item 1
in part; confirms the withdrawn flat-matrix guess). Across 112/112: `u16 count`@0 = terrain-type count
(10..22) and `u16`@2 = format tag (= 2 in 109/112, as before). Content, all at per-scenario-consistent
positions:
- a **terrain-type name-tag table** beginning at offset 6 (short NUL-terminated ASCII type tags, one per
  type; successive tags ≈ 9-byte-spaced in the leading region), interleaved with small numeric fields;
- **graphic tile-block references** (short `"NxN"`-style tags, e.g. 3×3 blend blocks; 3–4 per file);
- optional **road-overlay references** (a road-tag pair present in 63/112; absent in sets with no road
  art);
- **three rough-terrain move-bonus category label strings** (a `"<terrain> Move Bonus"` form), present
  exactly 3× in 101/112 — the terrain categories a hero's rough-terrain Move-Bonus applies to;
- a **fixed-offset movement-type sub-table** near the file tail: capability tokens at identical offsets
  in 112/112 (a swim/water token, a naval token at offset 434, a flying/wings token at offset 443), each
  followed by small numeric fields, then runs of `0xFF` bytes consistent with per-move-type terrain
  **passability bitmasks** `(?)`. The tail (offsets 448..507) is per-scenario data, not padding: 28 of
  those 60 offsets take ≥ 2 distinct corpus values.

So TERRAIN.DAT defines, per terrain set, the type names, their tile-graphic blocks, which terrains grant
a move bonus, and the special movement types (foot/swim, naval, flying) with passability-like masks. It
is consistent with the editor exposing only a **terrain-set choice** (no per-scenario movement-cost
editing): the numeric per-type × per-move-type **cost cells are not pinned to fixed offsets** and stay
`(?)` — a mover (T-M4-04) should treat terrain movement cost/passability as a property **keyed by
terrain type** (MAP +1) via this table, with the exact cost encoding still to be confirmed, rather than
as an editable scenario field. The +1↔row mapping noted in S-M4-01c remains `(?)`.

**MAP cell bytes +4/+5/+7 are a map-level theme/tileset selector, NOT per-cell fog/visibility/explored**
(resolves open item 2's fog question). Re-measured over every in-map cell of all 112 scenarios: +5 is a
single map-global value in 112/112, +4 and +7 in 106/112 (the 6 exceptions carry a small local
variation, not per-cell state). +4 and +5 **co-vary**: only **9 distinct (+4,+5) pairs** occur corpus
-wide and the **top 6 pairs cover 102/112 scenarios** — matching the editor's six named terrain sets,
with 3 rare variant pairs (4 scenarios). +7 is a secondary map-global flag (= 0 in 76/112). A value that
is uniform across every cell of the shipped map **cannot encode per-cell fog, visibility or explored
state** — those are per-player *runtime* quantities and are not stored in the scenario MAP.DAT at all
(they belong to save state, initialised per side by the engine). Therefore **T-M4-04 must synthesise the
fog/explored layer at runtime, not read it from MAP.DAT.** +4/+5 = terrain-set/theme selector (a renderer
may key its tileset on the (+4,+5) pair); +7 = secondary map flag `(?)`; +6 (terrain-derived, S-M4-01c)
and +8 (opaque per-tile) remain `(?)`.

**CITY.DAT economy/production/graphic fields** (resolves open item 4 in part; owner @169 and size @166
were already known). In every 208-byte record (measured over all 4730 cities):
- **defence** @160: baseline **100** in 4691/4730 (99.2 %); the rare lower values (50..99) are weaker
  cities — a defence/strength percentage, base 100.
- **city level** @166: 0..3 (level 1 = 1291, 2 = 2100, 3 = 1320 cities; 0 rare, 19). (Confirms S-M4-01c.)
- **gold / income** @167: a single byte whose mean rises monotonically with level (≈ 19.6 / 22.1 / 28.3
  for levels 1/2/3; corpus 0..80) — the per-turn gold production.
- **city graphic style** @168: 0..3 (counts 3506 / 259 / 641 / 324) — an index into the **4 city-style
  name tags** in MISC.DAT (below). A reader must bound `@168 < 4`.
- **owner / side** @169: 0 = neutral, else a side id (as S-M4-01c).
- **produced army set** @170..~205: **up to four NUL-terminated army-type name tags** packed into the
  record tail — the up-to-four army types the city can produce (per the editor). Neutral cities carry them too (production
  tags present in 3466/3492 neutral cities), so neutral garrisons/production are scenario-defined. The
  tags are drawn from a corpus vocabulary of army-type names (the side army-set vocabulary, below).
- a **flavour/description text buffer** occupies the mid-record region (≈ offsets 16..159, NUL-terminated,
  fixed-size with uninitialised tail) — this is why the fixed numeric fields sit at offsets ≥ 160.
- @159 is a small 0/1/5 enum (candidate **mana-production** tier) `(?)`; a clean per-side **capital flag**
  was **not** found as a boolean in the city record (no offset is set for exactly one city per side), so
  the capital marker is either bit-packed or recorded on the side (see SIDES) — `(?)`. @206 (0..3) and the
  @128..159 numeric cells (graphic indices + small values) remain `(?)`.

**SIDES.DAT per-side content** (resolves open item 5 in part). *(Superseded by S-M3-02c §5: `SIDES.DAT` is
`9 × 452 = 4068 B` with fixed-offset fields inside each 452-B record and `2..8` active player slots = 575 active
player slots across `Slots 0..7`; the `4 + 8 × 508` slicing below caused the apparent variable-length drift.)* 8 side slots; active-side count 3..7 (6 in
64/112, matching S-M4-01c). Each active side record holds **variable-length NUL-terminated text** — a
side **name**, a **description**, a **shield/colour reference stored as a colour/heraldry NAME tag**, the
side's **army-set** (army-type name tags), and **hero-type** tags — matching the per-side fields the
editor exposes (name, shield, army set, hero types). The eight standard colour-name tags each appear in
93..112 of 112 scenarios (one per side slot), **confirming the colour is a named reference, not a numeric
0..7 ordinal** (consistent with S-M4-01c finding no clean colour ordinal). Because the fields are
variable-length within the 508-byte slot, the **exact per-field offsets and the human/computer control
level (one human + three computer tiers) enum remain `(?)`**; the AI level is a numeric field, not one of
the hero-type name tags. The active-bit test (first record byte nonzero ⇒ active) still holds for the
3..7 count.

**MISC.DAT is the Miscellaneous-Data block** (resolves open item 5's MISC half). Fixed 348 bytes in
112/112. It holds, as packed NUL-terminated name tags plus numeric fields: the scenario's **ruin-type and
site-type slots** (≤ 8 each), the **4 city-style name tags** (each of the four canonical tags present in
38..78 of 112 scenarios — these are what CITY @168 indexes), a **ruin-monster name + strength table** (a
monster name tag followed by strength bytes; monster tags appear in up to 102/112 scenarios), and a
**world-name reference**. The record remains partly opaque (exact slot offsets and the strength-field
stride) `(?)`, but the block's role (not a turn/victory rules block) is now established; SCENARIO.DAT
still holds the title/author metadata (S-M4-01 above), and turn/victory/rules parameters are **not** found
as a clean field map in MISC — they stay `(?)`.

**Synthetic-fixture additions (T-M4-04 movement; T-M4-05 cities/production/turn loop).** Generated at
test time from the rules above — never copy game bytes, names, strengths or palette entries; use
invented placeholder ASCII tags.

- **TERRAIN movement fixture (T-M4-04):** build a 508-byte file with `u16 count`@0 = N (10..22),
  `u16`@2 = 2, N invented short name tags from offset 6, three invented `"<x> Move Bonus"` category
  strings, and a tail movement-type sub-table with a swim token, a naval token at offset 434 and a
  flying token at offset 443, each followed by small numeric fields and a run of `0xFF` passability bytes.
  Expect the reader to report N terrain types, 3 move-bonus categories and 3 movement types, and to key
  terrain movement cost/passability by terrain type (MAP +1). Negative: `count`@0 greater than the number
  of name-tag slots present; a movement-type token not at its fixed offset.
- **Fog/explored layer (T-M4-04) — no scenario fixture.** Because fog/visibility/explored is **not** in
  MAP.DAT (the map-constant +4/+5/+7 bytes are a theme selector, not per-cell state), the fog layer is a
  runtime structure the engine initialises per side (all-hidden at scenario start, revealed by unit
  sight). The test is a runtime one: every in-map tile starts unexplored for each side and the scenario
  reader must expose **no** per-cell fog field. Assert the reader does not invent one from +4/+5/+7/+8.
- **CITY production/economy fixture (T-M4-05):** extend the S-M4-01 CITY fixture record with defence@160
  = 100 (and one weaker city < 100), level@166 ∈ {1,2,3}, gold@167 a small int, graphic-style@168 ∈
  {0,1,2,3}, owner@169 (0 = neutral and a nonzero side), and **up to four invented NUL-terminated
  army-type tags** from offset 170. Include a neutral city that still carries production tags. Expect the
  reader to parse level/gold/defence/style/owner and 0..4 production tags per city, and to reject
  `@168 ≥ 4` (no matching city style) and a fifth production tag / a tag with no NUL inside 170..205.
- **MISC fixture (T-M4-05):** 348 bytes with ≤ 8 invented ruin-type tags, ≤ 8 site-type tags, exactly 4
  city-style tags, a monster name-tag + strength-byte table, and a world-name tag. Expect the reader to
  enumerate the ruin/site/city-style slots and the monster table, and to make CITY @168 resolve into the
  4 city-style slots. Negative: more than 8 ruin or site slots; a CITY @168 with no matching style slot.
- **SIDES fixture (T-M4-05):** *(Superseded by S-M3-02c §5: `9 * 452 = 4068 B`; see `BACKLOG.md`.)* `4 + 8*508`; mark N (3..7) slots active (nonzero first record byte) and
  give each active side an invented name tag, a colour name tag (one of eight distinct placeholders), an
  army-set tag list and hero-type tags. Expect N active sides and the colour parsed as a **name
  reference**, not a 0..7 ordinal. Negative: a slot whose first byte is zero but which still contains text
  (treat as inactive); a ninth active slot.

These resolve the movement-layer, city-economy/production, side and MISC fields that blocked T-M4-04 and
T-M4-05. Residual `(?)` for those tasks: the numeric terrain movement-cost/passability encoding and the
MAP +1 ↔ TERRAIN-row mapping; the CITY mana-production tier (@159), capital marker and @128..159 cells;
the SIDES per-field offsets and the human/computer control-level enum; the MISC slot offsets/strides and
whether any turn/victory/rules parameters live in MISC or SCENARIO.DAT (none found as a clean field map).

### Residual field semantics (S-M4-01e)

2026-10-31. Role: clean-room spec; engine: Claude (Opus 4.8). Method: LEGAL.md §4 observation/structure
measurement of DATA files only — own Python `struct` tooling (per-offset value histograms,
per-field-constancy and per-scenario conditional-purity scans, 4- and 8-neighbour spatial correlation,
NUL-terminated-token offset/stride extraction, cross-file membership checks), with the owner's shipped
Scenario-Editor instructions text used only as a meaning source (paraphrased; no quotation). No
decompilation or disassembly. Corpus: all 112 scenarios under the owner Frontier install `SCENARIO/`
(MAP/TERRAIN/CITY/SIDES/MISC/SCENARIO.DAT; 4730 city records, 596 active side slots, 44379 road tiles);
input hash list (gitignored, local-only) `gamedata/rea/S-M4-01e-input-hashes.sha256.txt` (672 entries).
**No original terrain / city / army / side / monster / world names, scenario text, byte dumps, cost
tables or palette entries are reproduced — only offsets, counts, ranges, strides and the cost scale.**
This subsection resolves (or bounds) the residual `(?)` items listed at the end of S-M4-01d; items that
measurement still cannot pin are kept `(?)`.

**MAP +9 is a road type/style code, NOT connectivity/direction bits** (resolves the S-M4-01c/01d road
`(?)`). Over 44379 nonzero road tiles the nibble takes all 15 nonzero values but is dominated by three
low codes (the top three cover ≈ 75 %). It is **not** a 4-neighbour cardinal bitmask (set-bit↔neighbour-
road agreement ≈ 0.49 = chance, as S-M4-01c found) and **not** an 8-neighbour autotile index (the nibble
value is only ≈ 0.51-pure given the full 8-neighbour road mask — no better than the dominant value).
Instead it is **piecewise-constant along a road run**: adjacent road–road tiles share the full nibble in
0.678 of 35078 pairs (and the low two bits in 0.692) — far above the ≈ 0.33 expected if the three common
codes were placed independently. So +9 encodes a **road grade / style** (a small per-tile type code that
stays constant along a stretch), while the *connectivity* is carried by adjacency itself, not by bits.
Connectivity-bit and direction-bitmask readings are ruled out. (A renderer should keep treating +9 as
"road present, of style code v", not decode direction from it.)

**MAP +1 is a global terrain-class code, NOT a per-scenario TERRAIN row index** (bounds the +1↔row `(?)`).
The on-map +1 codes are drawn from a **global sparse vocabulary of 41 distinct values** corpus-wide, of
which 13 codes recur in ≥ 56/112 scenarios. Decisively, the count of distinct +1 codes on a map **exceeds
that scenario's TERRAIN type count in 47/112 scenarios** — so +1 cannot be a dense `0..N` positional index
into the per-scenario TERRAIN type list. +1 is therefore a **shared terrain-class code enum**; TERRAIN
rows are addressed by this class code, not by file order. The exact code→row table stays `(?)`: a map's
+1 codes appear as byte values somewhere in its own TERRAIN.DAT in 0.71 of cases, but with ≈ 82/256
distinct bytes present per file the chance baseline is ≈ 0.32, so this is suggestive, not proof. A mover
(T-M4-04) must look terrain properties up by the +1 **code** through a class table, never by `MAP +1` as a
row offset.

**TERRAIN movement cost is a small-integer scale; the movement-type sub-table entries are tagged
capability records** (bounds the cost-cell `(?)`). Confirming S-M4-01d, the tail movement-type tokens at
the fixed offsets are short NUL-terminated capability tags, each followed by a small fixed numeric field
group; across scenarios two of those grouped fields differ **only in bit 7** (a per-move-type capability
flag toggled on/off), the rest constant. The file tail (offsets 430..507) is **≈ 35 % `0xFF`** (the
passability-style masks: `0xFF` = the blocked/all sentinel) interleaved with a sparse set of **small
integers ≤ ≈ 9** (the remaining nonzero non-mask values). So where a terrain movement cost is stored it is
a **small-integer scale (single-digit), not a wide or fractional field**, and passability is a byte-mask
(sentinel `0xFF`). The per-type × per-move-type **cost cells are still not at fixed offsets** (the
variable-length name tags float the numeric fields), so the full cost matrix stays `(?)`; T-M4-04 should
model terrain cost as a small integer keyed by terrain class with an `0xFF`/impassable sentinel.

**MAP +6 is terrain-class-derived; +8 stays opaque** (bounds the S-M4-01c `(?)`). Within a scenario the
terrain class +1 **determines +6 in 0.92** of tiles (vs a ≈ 0.36 single-value baseline), up from the
cross-scenario 0.66 in S-M4-01c — a secondary terrain-derived attribute (shore/elevation/variant flavour;
exact meaning `(?)`). +8 remains opaque: one value covers ≈ 62 % of tiles with a long tail (96 distinct
corpus-wide) and no clean determinant survives once the dominant-group inflation is removed `(?)`.

**CITY mana tier @159 is a clean three-value field; the capital marker is not in the city record** (bounds
two `(?)`). Over 4730 cities @159 takes exactly **three values {0, 1, 5}** (0 in 3908, 1 in 405, 5 in
417), independent of level@166 — consistent with a small mana-production **tier/scale (none / low / high)**
rather than a continuous amount; the meaning stays `(?)` but the shape (three tiers, not a byte amount) is
established. A **per-city capital flag was ruled out**: scanning all 208 record offsets across 333
owned-side groups, **no offset marks exactly one city per side** (best offset 0.34, i.e. text-byte noise),
so the capital is recorded on the side or bit-packed, not as a city-record boolean `(?)`. The @128..158
region is a **structured ≈ 4-byte-stride sub-table** (populated bytes at @128/@132/@136/@140/@144/@148/
@152/@156, each nonzero in ≈ 0.74–0.82 of cities, with near-zero bytes interleaved) — small
graphic-index / coordinate-like fields; @206 is a `0..3` field (counts 2006/1016/937/771) independent of
style@168. Exact meanings of @128..158 and @206 stay `(?)`.

**SIDES control-level enum cannot be a fixed-offset field** (bounds the `(?)`). *(Superseded by S-M3-02c §5:
under the true `9 × 452 = 4068 B` record alignment, every field is at a fixed offset in the 452-B record,
including `u16@206` army count, `u16@210` in `{0, 1, 2, 3}` `(?)`, and `i16@216` in `{-1, 0, 1, 2}` `(?)`; the
508-B scan below missed them because each slot `s` was shifted by `4 + 56·s` bytes.)* Over 596 active side slots
**no byte offset in the 508-byte slot has a value domain ≤ 12** — every position floats behind the
variable-length name/description/tag text, so there is **no fixed-offset numeric field** at all, and the
human/computer control level therefore cannot be pinned by offset; it either sits after the variable text
(unpinnable here) or is a **new-game setup field** (the per-side human/AI-level choice in §"New-game
per-side setup (S-M3-02)"), not scenario-stored. The per-field offsets and the control-level enum stay
`(?)`; the active-slot count test (first byte nonzero) still gives 3..7 (6 in 64/112).

**MISC monster/type table stride is resolved: 8 entries × 18 bytes from offset 158** (resolves the MISC
stride `(?)`). The 348-byte block has two regions: a **front tag region (offset 6..≈158)** of
≈ 9-byte-stride type-name slots (the modal token-start delta is 9, in 1122 of the front gaps; the ≤ 8
ruin-type + ≤ 8 site-type + 4 city-style tags live here) and a **fixed 18-byte-stride table starting at
offset 158** of **8 entries** — the entry-terminator byte (entry+17, i.e. @175/@193/.../@301) is **zero in
112/112 for entries 0–7** (and 103/112, 40/112 for the two tail entries at @319/@337), which both fixes the
18-byte stride and bounds the table at 8 populated slots. Each entry is a short name tag at its head
followed by the entry's numeric fields; the **monster-strength byte lives inside this 18-byte frame**, but
its exact column floats with the (variable) name length, so the stride is resolved (18 B) while the exact
strength offset within the entry stays `(?)`.

**No turn/victory/rules field map exists in SCENARIO.DAT or MISC** (confirms the S-M4-01d `(?)` with
evidence). SCENARIO.DAT is 375 B (32/112) or 376 B (80/112) and is dominated by title/author text; its few
non-text offsets that vary across scenarios **partition the corpus into ≈ 5 recurrent classes** (group
sizes 54/13/7/5/1) — a template/metadata grouping, not a per-scenario parameter — and **no monotonic or
small-range turn-count or victory-trigger field** was found in SCENARIO.DAT or MISC. Turn/victory/rules
parameters are either engine defaults, `.rul`-driven (see §"Rules semantics (S-M5-01)"), or new-game
options, not a scenario-file field map. Stays `(?)` (none found).

**Synthetic-fixture additions (S-M4-01e; extend the T-M4-04 / T-M4-05 recipes above).** Generated at test
time — never copy game bytes, names, strengths, cost tables or palette entries; invented placeholder tags
and codes only.

- **Road-style layer (T-M4-04):** in the MAP fixture set +9 to a short connected chain of nonzero nibbles
  that holds **one constant style code along the run** (and a second run with a different code). Expect the
  reader to treat +9 as a per-tile road *style code* with connectivity derived from adjacency — assert it
  does **not** decode direction/connectivity from the nibble bits. Negative: a single isolated nonzero +9
  (allowed, flagged non-chain, as in the S-M4-01c recipe).
- **Terrain-class keying (T-M4-04):** give the MAP fixture +1 codes drawn from a small invented code set
  whose **distinct count exceeds the TERRAIN type count**, and have the mover resolve cost/passability by
  *looking the +1 code up in a class table* (small-integer cost, `0xFF`/impassable sentinel), **not** by
  indexing a TERRAIN row with `MAP +1`. Negative: a +1 code with no class-table entry (reject / fallback).
- **CITY mana/extra-cells fixture (T-M4-05):** extend the CITY fixture with @159 ∈ {0,1,5} (mana tier) and
  @206 ∈ {0,1,2,3}; include a scenario with several cities owned by one side and assert the reader derives
  **no** capital from any single city-record offset (capital, if modelled, comes from the side, not the
  city). The @128..158 ≈ 4-byte-stride cells stay raw/opaque in the reader.
- **MISC table-stride fixture (T-M4-05):** build the 348-byte MISC fixture with the **8-entry × 18-byte
  table at offset 158** (each entry an invented name tag + strength byte, the entry+17 byte zero as the
  frame terminator) and the ≈ 9-byte-stride front type-slot tags. Expect the reader to enumerate exactly 8
  monster/type slots at stride 18 and to stop the table at offset 158 + 8·18. Negative: a ninth 18-byte
  entry; a nonzero entry-terminator byte.
- **SIDES control-level (T-M4-05):** *(Superseded by S-M3-02c §5: see fixed 452-B record offsets `u16@210` and
  `i16@216` `(?)` and `BACKLOG.md`.)* because the control level is **not** a fixed-offset field, the SIDES
  fixture must not assert an AI-level byte at any offset; the reader parses the per-side text tags only and
  leaves the control level to the new-game setup layer (S-M3-02). Assert the reader invents no AI-level
  field from a fixed slot offset.
- **No turn/victory scenario fixture.** As with fog, there is no scenario-file turn-limit or
  victory-condition field; the reader must expose none from SCENARIO.DAT/MISC. Assert it does not
  synthesise a turn/victory field from the ≈ 5-class template bytes in SCENARIO.DAT.

**TERRAIN per-slot movement-cost cells decoded; the `0xFF` tail masks are corpus-constant (P2-TERRAIN-MASKS).**
2026-11-16. Role: clean-room spec; engine: GLM-5.3 (ZCode). Method: LEGAL.md §4 observation/structure
measurement of DATA files only — own compiled-C analyzer over the owner Frontier install copy (25/25 scenario
`TERRAIN.DAT`, 5 distinct terrain-set blobs, all 508 B; pulled via the Mac reverse tunnel, processed under
`/srv/storage/tmp` only, nothing committed). No decompilation. **No original tag text beyond the generic
type-family substrings already documented, cost tables or payload bytes are reproduced — only offsets, counts,
ranges and the cost scale.** Findings:
- **Per-slot cost table @204..247**: a FIXED 22-entry `u16`-LE small-int table at offset 204 (extent constant
  regardless of `count`), indexed by the same slot as the type-tag table. Measured values 0..9 (e.g. plains/
  floor-family 0, water-family 1, hills-family 2, forest/peaks-family 4, marsh/desert-family 6, wall-family 5,
  animated-slot 8); surface sets carry `…6` in the trailing default cells, city/cave sets `…8` + slot-21 cell 8.
  This resolves the S-M4-01e "cost matrix not at fixed offsets" `(?)` for the LAND column: the cells ARE at a
  fixed offset, slot-keyed (the S-M4-01e tail scan missed them because they sit mid-file, not in the 430..507 tail).
- **Capability tokens**: swim/water, naval (`ship`) @434 and flying (`wings`) @443 tokens at identical offsets in
  25/25 — plus the swim token ≈@424. Each gates one movement type; a blob too short/unprintable = the set lacks it.
- **The `0xFF` tail runs (448..507) carry NO per-type passability**: they are byte-identical across all 5 distinct
  terrain sets except @464 (8 surface / 9 city-cave) and @507 (1 surface / 0 city-cave) — a per-set-family flag
  pair, not a mask. The S-M4-01d/01e "passability bitmask" hypothesis is thereby DISPROVEN for these runs;
  per-family blocking (water/peaks/walls) is carried by the type-tag families + the capability tokens, and the
  engine now reads the measured @204 cost cells as the enterability proof (a cell ⇒ enterable at that cost).
- Naval layer: surface water-family slots are naval-only (land blocked) while the ship token @434 is printable —
  wired into the front-end embark flow (a stack standing on the naval layer navigates with the naval table).


cost/passability matrix (the cost *scale* and passability *sentinel* are resolved; the matrix is not at
fixed offsets); MAP +8; the meaning of CITY @159 tier levels, @128..158 cells and @206, and where the
capital is recorded (side-side, not city-record); the SIDES per-field offsets and control-level enum
(shown to be unpinnable by fixed offset — likely new-game setup); the exact strength-byte column inside the
resolved 18-byte MISC entry. No turn/victory/rules field map exists in the scenario files (confirmed).


## Campaign flow spec (S-M6-01a)

Clean-room structure/observation of the **campaign layer** of the owner Frontier install (D-012; LEGAL §4/§6
Q1 open — no decompilation). Method: whole-corpus struct measurement across every `CAMPAIGN/<dir>/` with own
python tools (per-offset histograms, 9-byte NUL-token/stride extraction, cross-file membership against the
`SCENARIO/` dirs, byte-identity diffing), plus the owner's shipped **Game Editor Instructions** text as the
*meaning* source (paraphrased — no quoted text, names or byte dumps; counts/offsets/strides/link-structure
only). Covers the campaign-flow half of S-M6-01. The **save (SAV) half stays open** — see the end of this
section. Field offsets are little-endian; names are DOS 8.3 codes (≤8 chars + NUL ⇒ a **9-byte slot stride**).

This is the flow layer only; each referenced scenario's own map/record files are the subject of
§"Scenario map DAT spec (S-M4-01)". Editor meaning cross-refs the rules layer in §"Rules semantics (S-M5-01)".

### Corpus and campaign count (evidence: 10 dirs)

`CAMPAIGN/` holds **10 campaign directories**. Each has exactly one `CAMPAIGN.DAT` (all **506 B**) and one
`WORLD.DAT` (all **44 B**), plus per-episode sidecars (below). Two groupings are observable:

- **By realm/world string** (the `WORLD.DAT` + `CAMPAIGN.DAT@0x1f0` value): two distinct values, **7 dirs**
  on realm *R1*, **3 dirs** on realm *R2*. Per the editor, a campaign's "World" field places it in one of the
  game's worlds and campaigns from different worlds appear in **separate menu lists** — so R1/R2 are two
  separate campaign lists, not a cosmetic tag.
- **By packaging:** **2** of the 10 campaigns also ship as `*.w3c` packed packages in the install root (the
  two add-on packs); the other **8** ship unpacked-only.

This reconciles with the MASTER-PLAN M6 grouping **base 5 + Frontier 3 + Huge Wars 1 + Elves Return 1 = 10**:
the 3 R2-realm dirs are the Frontier set; the 2 packed `.w3c` are the Huge-Wars and Elves-Return packs (both
R1-realm); the remaining 5 unpacked R1-realm dirs are the base set. (Counts/structure only — no original
campaign, scenario, hero or world names are reproduced here, per LEGAL §4.)

### `CAMPAIGN.DAT` — fixed 506-byte campaign record (evidence: 10/10)

A fixed-size record: a short header, then **four parallel 9-byte-stride name tables of 10 slots each**, then
the realm name. Measured layout (end offset `0x1FA` = 506):

| offset | size | field | evidence |
|---|---|---|---|
| `0x00` | 9 B | campaign **code** string (8.3, NUL-term); matches the dir name case-insensitively | 10/10 |
| `0x09` | — | campaign **title** string (NUL-term) inside a fixed header region; bytes after the NUL are uninitialised writer memory | 10/10 |
| `0x2c` | 2 B | **episode count** `u16` (`0x2d` high byte = 0 in 10/10); values seen **4–10** | 10/10 |
| `0x2e` | 10×9 B | **Table A — scenario-map codes** (play order); first *count* slots populated | 10/10 |
| `0x88` | 90 B | inter-table region — byte-identical across unrelated same-realm campaigns except 1–2 dwords ⇒ **uninitialised editor buffer, not structured data** `(?)` | see note |
| `0xe2` | 10×9 B | **Table B — per-episode briefing/intro picture base-names**; populated in **5/10** campaigns, all-zero in 5/10 | 10/10 |
| `0x13c` | 10×9 B | **Table C — per-episode start-text base-names** (editor "Start Text") | 10/10 populated |
| `0x196` | 10×9 B | **Table D — per-episode ending/win-text base-names** (editor "Ending Text"); populated in **6/10** (some partial) | 10/10 |
| `0x1f0` | 10 B | **realm/world name** string (NUL-term); two distinct values across the corpus (7× R1, 3× R2) | 10/10 |

**Episode count is exact:** the `u16` at `0x2c` equals the number of non-empty Table-A slots in **10/10**
campaigns (4, 6, 9 and 10 all observed), and equals the per-episode sidecar file counts (below).

**Table A references `SCENARIO/` dirs directly.** Every populated Table-A code resolves case-insensitively to
a `SCENARIO/<code>/` directory — **83 of 83 references across all 10 campaigns resolve** (the corpus has 112
scenario dirs total). Slot order = campaign play order. This is how a campaign names its scenario dirs: an
ordered list of 8.3 scenario codes, no path, resolved against the shared `SCENARIO/` root.

### Branching and carry-over (editor model + what is / isn't in the file)

- **Flow is linear.** The editor builds a campaign by *adding episodes in sequence*; there is one ordered
  scenario list (Table A) and **no branch-target or conditional next-scenario field** anywhere in
  `CAMPAIGN.DAT` (the only ordered structure is Table A; the inter-table bytes are uninitialised). Win ⇒
  advance to the next episode in order; lose ⇒ loss text (no advance); resign ⇒ resign text. **Branching
  next-scenario links: none found `(?)`.**
- **Carry-over is not a table in `CAMPAIGN.DAT`.** The editor states the player keeps their most powerful
  **heroes** from episode to episode — i.e. carry-over lives in the runtime/save roster, not in a campaign
  field. Per-episode **balancing** is done in `Rules<i>.ini` (side strength / AI level), and per-episode
  **completion bonuses** in `REWARD<i>.DAT`. **No explicit heroes / armies / gold carry-over record exists in
  `CAMPAIGN.DAT` `(?)`** (the apparent binary between tables is writer memory, not fields).

### Per-episode sidecar files (one indexed set per episode `i`, 0-based, `i < count`)

Counts tie out to the episode count in 10/10 (reward may be one short — the final episode often has none):

| file | size / kind | role (editor meaning, paraphrased) | count vs episodes |
|---|---|---|---|
| `OPT<i>.DAT` | **42 B** fixed | per-episode scenario **options**; contains an 8-wide `0x01` flag row (`0x09..0x10`) + 8× `u16` row (`0x1a..0x29`, all `0x0064`=100) ⇒ **per-side (8) option/percentage** rows | **= count, 10/10** |
| `Rules<i>.ini` | text | per-episode **side enhancement / level** overrides (strength bonus; level default/Knight/Lord/Warlord) — the balancing/carry-over tuning layer | **= count, 10/10** |
| `REWARD<i>.DAT` | **18 B** fixed | per-episode **completion reward** (editor: +1 strength/hits/view, +2 move, −1 production-time; a box value = how many unit types get that bonus); 9× small `u16` | **= count or count−1** |
| `stext<i>` / `LOSS<i>` / `etext<i>` / `Resign<i>` (`.TXT`) | text | start / loss / ending-win / resign **text screens** (editor Start/Loss/Ending/Resign-Text buttons) | per episode |
| `CAMPN*`, `STEXT*`, `bg/bg1/bg2`, `CAMPAIGN` (`.PCX`) | image | pre-rendered briefing pictures / text-screen images / backgrounds / campaign-select picture | per campaign |

### `WORLD.DAT` — 44-byte realm identity record (evidence: 10/10)

Holds the realm/world name **twice**: a NUL-terminated string in an ≤8-byte field at `0x00`, 4 binary bytes
at `0x08`, the same name again NUL-term at `0x0c`, then binary fields to `0x2b` `(?)`. It is a **shared realm
record, not per-campaign-unique**: several same-realm dirs carry a **byte-identical** `WORLD.DAT` (one R1
variant is shared by two base dirs; a second R1 variant is shared by five dirs incl. both `.w3c` packs; the
three R2 dirs differ per-dir). The realm name here matches `CAMPAIGN.DAT@0x1f0`.

### `*.w3c` — packed campaign package (evidence: 2 files)

The two install-root `.w3c` are **self-contained, distributable campaign packages** (editor "Pack Campaign"
⇒ one file at the exe level; "Unpack Campaign" restores it). Format:

- **Magic** = a 29-B ASCII signature (incl. NUL) at offset 0 naming the container and ending in the version `2.00`; not quoted here (LEGAL §5 string rule) — a reader identifies it by `sha256(first 29 B) = 388e61e812f6ebd0cac9a270dfb3641f64002fceb9b60e05cef662b131df3caf` (same in 2/2 files) and parses the version from its last 4 printable chars ⇒ container version **2.00**;
  followed by the campaign **code** and **title** strings.
- An **embedded file directory**: each entry is an install-relative **DOS backslash path**
  (`CAMPAIGN\<dir>\<file>`, `SCENARIO\<mapcode>\<file>`) followed by size/offset metadata, then the payload.
  Exact per-entry header field offsets `(?)`.
- Each pack bundles the **complete campaign**: the full `CAMPAIGN\<dir>\` tree (~76 paths) **and** every
  referenced `SCENARIO\<mapcode>\` map dir (~180–200 paths) — **303 embedded paths** per file. So a packed
  campaign carries its scenarios too; on install they unpack into `CAMPAIGN/` and `SCENARIO/`.
- The embedded `CAMPAIGN.DAT` equals the unpacked `CAMPAIGN/<dir>/CAMPAIGN.DAT` (identical name tables) —
  cross-validates the 506-byte layout above. The embedded scenario codes equal that campaign's Table A.

### SAV half — OPEN `(?)`

No `*.SAV` exist anywhere in the owner install (the `Netsaves/` and `Saves/` dirs are empty), so the
save-game format could not be measured here. **The SAV half of S-M6-01 stays open `(?)`: needs an
owner-made save produced via Proton (Ziji step)**, then a follow-on struct pass.

### Synthetic-fixture recipe (for T-M6-04 — never copy game bytes/names; invented 8.3 codes only)

Generate at test time:

1. **A synthetic campaign dir + `CAMPAIGN.DAT`:** 506-byte buffer; invented ≤8-char code @`0x00`; invented
   title @`0x09`; `u16` count `N` @`0x2c`; Table A @`0x2e` = `N` invented 8.3 map codes (9-byte stride)
   pointing at `N` synthetic `SCENARIO/<code>/` fixtures; Tables B/C/D @`0xe2`/`0x13c`/`0x196` = invented base
   names or zero-filled; invented realm name @`0x1f0`. Fill the `0x88..0xe1` inter-table region with a fixed
   **sentinel** and assert the reader **ignores** it (no field decoded there).
2. **Per episode `i<N`:** `OPT<i>.DAT` (42 B, invented 8-wide flag row + 8× `u16` percent row), `Rules<i>.ini`
   (invented side buffs), `REWARD<i>.DAT` (18 B, invented small bonus counts), and start/loss/ending/resign
   text stubs. **Omit `REWARD` for the last episode** to exercise the count / count−1 case.
3. **A synthetic `.w3c`:** an **invented** 29-B signature (the reader takes the expected signature hash as a parameter so tests inject their own) + a tiny embedded path directory mixing
   `CAMPAIGN\X\…` and `SCENARIO\Y\…` DOS-backslash entries.

Assertions: the reader enumerates **exactly `N`** episodes from the `u16` count; resolves each Table-A code to
a `SCENARIO` dir **case-insensitively**; **advances linearly** on win; shows loss/resign text **without
advancing**; applies `Rules`/`REWARD` per episode; and derives **no** branch target and **no**
heroes/armies/gold carry-over field from `CAMPAIGN.DAT`. The `.w3c` unpacker maps DOS-backslash paths through
the case-insensitive VFS and round-trips to the same unpacked tree. **Negatives:** count larger than
populated Table-A slots; a Table-A code with no matching `SCENARIO` dir (reject/skip); a non-zero byte in the
inter-table sentinel region must not become a field.

### Residual `(?)` after S-M6-01a

The `0x88..0xe1` inter-table bytes (shown to be writer memory, not fields); the exact internal field layout of
`OPT<i>.DAT` / `REWARD<i>.DAT` beyond the per-side-row and small-count shapes; the binary tail of `WORLD.DAT`
(`0x14..0x2b`); the exact per-entry header offsets inside the `.w3c` directory; and the **entire SAV
(save-game) format** — all open, the last gated on an owner-made Proton save.

---

## Spell file spec (S-M5-04)

*Date: 2026-11-01 · Role: spec · Engine: Gemini · Method: clean-room structure measurement and cross-check of
`SPELL/*.SPL`, `SSGData/*.SPL`, `eddata/Spell.lst`, `HERO/*.HER`, `SSGData/*.HER`, `ITEMS/*.ITM`, `Default.rul`,
`Frontier.rul`, shipped editor instructions (`Editors/`), `FRONTIER-DOCS/`, and `Manual.pdf` (`LEGAL.md` §4;
no executable decompilation or disassembly). Unproven runtime semantics marked `(?)`. Gitignored 230-entry input
hash manifest written outside the worktree at `gamedata/rea/S-M5-04-input-hashes.sha256.txt` in the supervisor
checkout.*

This section specifies the binary layout and field semantics of `.SPL` spell records, how spells are referenced
by the editor list and bound to hero classes and items, how `.SPL` fields interact with `.rul` rules keys
(§S-M5-01) and W3CP rows `F-05`/`F-06` (§S-M5-W3CP), and the synthetic-fixture recipe and L1 test checklist for
`T-M5-04` (spells) and `BACKLOG` item `12e`.

---

### 1. Corpus overview and `eddata/Spell.lst` relationship

| Corpus location (owner Frontier install) | File count | Record size | Relationship |
|---|---:|---:|---|
| `SPELL/*.SPL` | **46** | **210 B** (`0xD2`, **46/46**) | Active Frontier-rebalanced spell definitions (`15/46` byte-identical to `SSGData/*.SPL`; `31/46` rebalanced in mana cost and/or effect slots). |
| `SSGData/*.SPL` | **46** | **210 B** (`0xD2`, **46/46**) | Shipped vanilla (Darklords Rising) spell backup with the exact same 46 case-insensitive 8.3 file stems (`46/46`). |
| `eddata/Spell.lst` | **1** (`34` stems) | `310 B` (`CRLF` ASCII) | Shipped scenario-editor spell selector list: 34 non-empty uppercase 8.3 stems (`3..8` chars each) + 1 trailing empty line. **34/34** resolve case-insensitively to `SPELL/<stem>.SPL`. |

* **Why `eddata/Spell.lst` has 34 stems while `SPELL/` has 46 files (`34 + 12 = 46`):**
  The 34 stems in `eddata/Spell.lst` correspond to the base Reign of Heroes spell roster (`31` learned by base
  hero classes + `3` editor-only/unused spell files present on disk). The remaining **12** `.SPL` files in
  `SPELL/` and `SSGData/` are Darklords Rising expansion spells (which introduce expansion effect codes in the
  `42..60` range or expansion summon/buff combinations) that are bound directly in `HERO/*.HER` (`10/12` in
  Frontier `HERO/*.HER`, `12/12` in vanilla `SSGData/*.HER`) even though `eddata/Spell.lst` was not updated with
  those 12 stems.
* **Union coverage (`46/46`):** Every `.SPL` file in `SPELL/` is referenced by `SSGData/*.HER` (`43/46`) or
  `eddata/Spell.lst` (`34/46`, including the `3/46` stems not assigned to any hero class), accounting for
  **46/46** files. In Frontier `HERO/*.HER`, **41/46** distinct `.SPL` stems are bound across the 15 hero
  classes (2 additional vanilla spells were retired from Frontier hero progression trees, as documented in
  `FRONTIER-DOCS/`).

---

### 2. `.SPL` 210-byte (`0xD2`) binary record layout

All integers are little-endian (`u16` = unsigned 16-bit LE). Strings are fixed-width byte buffers terminated at
the **first `0x00` byte**; bytes after the first `0x00` are **uninitialised writer stack/heap memory** in a
subset of files and **must be ignored by readers**.

| Offset (hex) | Offset (dec) | Size | Type | Field name | Observed range / values (`SPELL/*.SPL` & `SSGData/*.SPL`) | Meaning & provenance |
|---|---:|---:|---|---|---|---|
| `0x00..0x0F` | `0..15` | `16 B` | `char[16]` | `name` | Printable ASCII (`0x20..0x7E`) before first `0x00`; length `3..15` chars; byte `0x0F == 0x00` in **46/46** | Short UI display label of the spell. Bytes after first `0x00` contain non-zero writer-memory residue in `6/46` files; zero-padded in `40/46`. |
| `0x10..0x8F` | `16..143` | `128 B` | `char[128]` | `description` | Printable ASCII before first `0x00`; length `13..75` chars in `SPELL/` (`13..102` in `SSGData/`); byte `0x8F == 0x00` in **46/46** | Short UI effect summary text shown in the spellbook/cast dialog (structure only; readers treat as opaque NUL-terminated UI string, never parsed for rules logic). Non-zero writer-memory residue after first `0x00` in `14/46` files (`32/46` zero-padded). |
| `0x90..0x91` | `144..145` | `2 B` | `u16` | `mana_cost` | `1..20` in both `SPELL/` (`1..20`) and `SSGData/` (`2..20`); high byte `0x91 == 0x00` in **46/46** | Base mana cost to cast the spell once (`100%` match against `FRONTIER-DOCS/` hero spell cost annotations for `SPELL/` and `Manual.pdf` Appendix 3 for `SSGData/`). |
| `0x92..0xA1` | `146..161` | `16 B` | `EffectSlot` | `effects[0]` | `effect_code ∈ 1..60` (**46/46** non-zero in slot 0) | Primary spell effect slot (layout in §2.1). Every shipped `.SPL` has at least one active effect in slot 0 (`46/46`). |
| `0xA2..0xB1` | `162..177` | `16 B` | `EffectSlot` | `effects[1]` | `effect_code == 0` (`18/46` in `SPELL/`) or `2..58` (`28/46` in `SPELL/`) | Second spell effect slot (`0` = unused). |
| `0xB2..0xC1` | `178..193` | `16 B` | `EffectSlot` | `effects[2]` | `effect_code == 0` (`41/46` in `SPELL/`) or `7..48` (`5/46` in `SPELL/`) | Third spell effect slot (`0` = unused). |
| `0xC2..0xD1` | `194..209` | `16 B` | `EffectSlot` | `effects[3]` | `effect_code == 0` (`42/46` in `SPELL/`) or `22..50` (`4/46` in `SPELL/`) | Fourth spell effect slot (`0` = unused). End of 210-byte record (`0xD2`). |

#### 2.1 16-byte `EffectSlot` sub-record layout (shared across `.SPL`, `.HER`, and `.ITM`)

Each of the 4 slots at `0x92 + i * 0x10` (`i ∈ 0..3`) has the exact same 16-byte structure that also appears
10 times in `HERO/*.HER` at `0x3FC..0x49B` and 2 times in `ITEMS/*.ITM` at `0xB8..0xD7` (partially resolving
§S-M1-02 open questions 2 and 3; see §4.1 and §4.2):

| Rel. offset | Size | Type | Field name | Observed range in `.SPL` (`184` slots) | Meaning |
|---|---:|---|---|---|---|
| `+0x00` | `2 B` | `u16` | `effect_code` | `0` (empty, `101/184` in `SPELL/`; `105/184` in `SSGData/`) or `1..60` (`83/184` in `SPELL/`; `79/184` in `SSGData/`); high byte `+0x01 == 0x00` in **184/184** | Ability / spell-effect enum ID from the unified ability table (`Manual.pdf` Appendix 6 + expansion codes; see §3). `0` marks an unused slot. |
| `+0x02` | `2 B` | `u16` | `param1` | `0..12` in `SPELL/` (`0..12` in `SSGData/`); always `0` when `effect_code == 0` (**101/101** in `SPELL/`, **105/105** in `SSGData/`); high byte `+0x03 == 0x00` in **184/184** | Primary numeric parameter: stat modifier magnitude (`+1..+8`), movement bonus (`+2..+8`), map reveal radius (`12`), target range in tiles (`8`), or summon minimum count (`min_count` for `effect_code == 22`). `0` for boolean/flag effects. |
| `+0x04` | `2 B` | `u16` | `param2` | `0..5` in `SPELL/` (`0..10` in `SSGData/`); high byte `+0x05 == 0x00` in **184/184** | Secondary numeric parameter. Non-zero **only** for `effect_code == 22` (Summon Army, where `param2` is `max_count`, or `0` when fixed at `param1`) and in `SSGData/` for `effect_code == 29` (Reveal Map, where `param2 == 10` is the number of ruins whose contents are revealed; `0` in `SPELL/`). For all other `effect_code` values (`!= 22, 29`), `param2 == 0` (**169/169** in `SPELL/`, **167/167** in `SSGData/`). |
| `+0x06..+0x0F` | `10 B` | `char[10]` | `ref_code` | 8.3 stem (`1..8` ASCII chars + `0x00`) when `effect_code == 22` (**14/14** in `SPELL/`, **16/16** in `SSGData/`); byte `+0x06 == 0x00` for all other codes (**170/170** in `SPELL/`, **168/168** in `SSGData/`) | Referenced asset stem (NUL-terminated at first `0x00`; 9-B 8.3 stem buffer + 1 alignment byte). In `.SPL`, populated iff `effect_code == 22`, where it names the summoned unit's `ARMY/<ref_code>.ARM` stem (resolves case-insensitively **14/14** in `SPELL/` and **16/16** in `SSGData/`). In `.HER`, populated iff `effect_code == 20`, where it names the learned `SPELL/<ref_code>.SPL` stem (**60/60** in `HERO/`, **54/54** in `SSGData/`). Bytes after the first `0x00` contain uninitialised writer memory in `14/46` `.SPL` files and must be ignored. |

#### 2.2 What is **not** stored in `.SPL` (and where those properties live)

Cross-checking `.SPL` bytes against `Manual.pdf` (pp. 60–65, Appendix 3, Appendix 6), `FRONTIER-DOCS/`, and
`HERO/*.HER` establishes four negative structural invariants:

1. **No spell-level or ability-point (AP) learning cost field in `.SPL`:**
   A `.SPL` file contains only `name`, `description`, `mana_cost`, and `effects[0..3]`. The hero level tier at
   which a spell is offered (`1..10`) and the AP cost to learn it (`1..4` AP) are stored per hero class in
   `HERO/*.HER` (§4.1). Indeed, the same `.SPL` stem is offered at different level slots and AP costs across
   different hero classes (e.g., learned at slot 3 for 1 AP by one class and slot 8 for 2 AP by another).
2. **No explicit duration, cast-phase, or target-scope header field in `.SPL`:**
   Whether a spell is an **instant one-shot** overland action (summon unit, reveal map, heal stack, create
   artefact, teleport stack, banish/shatter/dispel enemy stack within `param1` tiles) or a **sustained /
   continual** buff/debuff (whose effect persists while maintained or applies in combat), and whether a stat
   modifier applies to the **caster only** vs the **entire stack** vs **enemy armies**, is determined implicitly
   by `effect_code` (§3), not by a separate header byte in `.SPL`. Exact runtime upkeep/duration rules and
   target-selection prompts per `effect_code` in play remain `(?)` pending Wine observation.
3. **No mana-colour (white / grey / black) byte in `.SPL`:**
   Per `Manual.pdf` p. 60, mana colour is a property of **mana crystals / income sources and sides/heroes**
   (white-aligned users cannot use black crystals and vice versa; grey can use all), whereas spells consume a
   single scalar mana pool (`mana_cost` at `0x90`).
4. **No per-spell amplification table in `.SPL`:**
   Caster-level amplification (`×2` / `×3` effect scaling at high hero level) is computed by engine rules keyed
   on caster hero level and `effect_code` (§5.2), not stored per spell in `.SPL`.

---

### 3. Unified `effect_code` vocabulary (`1..60`) and cross-checked meanings

`Manual.pdf` Appendix 6 ("Abilities") documents that a single numbered ability/effect table is shared across
units (`ARMY`), heroes (`HERO`), items (`ITEMS`), sites/ruins, and spells (`SPELL`). Cross-checking all
populated slots across `SPELL/*.SPL` (`83` populated slots, `41` distinct non-zero codes; `101` empty),
`SSGData/*.SPL` (`79` populated slots, `40` distinct non-zero codes; `105` empty), `HERO/*.HER` (`150` populated
slots, `0` empty), and `ITEMS/*.ITM` (`160` populated slots and `40` empty slots across the `100` uppercase
`.ITM` files in the 230-entry input manifest) against `Manual.pdf` Appendix 3 & Appendix 6,
`Editors/Game Editor Instructions.txt`, `FRONTIER-DOCS/`, and `Default.rul`/`Frontier.rul` yields the table below.

> **Numbering shift note at `code >= 28`:** The printed list in `Manual.pdf` Appendix 6 (Reign of Heroes manual,
> items `0..38`) omits two mid-table entries relative to the Darklords Rising / Frontier binary enum, causing
> printed Appendix 6 numbers around `28..38` to be offset by `-2` relative to the binary `effect_code` values in
> `.SPL`/`.HER`/`.ITM`, and does not list the Darklords Rising expansion codes `39..60`. The table below keys
> on the **binary `effect_code`** stored at `+0x00` in the files and marks any residual runtime formula details
> as `(?)`.

| `effect_code` | Count in `SPELL/` (`SSGData/`) | Count in `HER` / `ITM` | `param1` in `.SPL` | `param2` in `.SPL` | `ref_code` in `.SPL` | Cross-checked effect category and meaning |
|---:|---:|---:|---|---|---|---|
| `0` | `101` (`105`) | `0` / `40` | `0` | `0` | `""` | Empty / unused effect slot. Must weigh `0` in AI spell valuation (`W3CP F-05`). |
| `1` | `2` (`2`) | `15` / `17` | `1` | `0` | `""` | Command / leadership bonus (`+param1` leadership). |
| `2` | `3` (`3`) | `6` / `4` | `1` | `0` | `""` | Chaos / morale modifier (`+param1`). |
| `3` | `5` (`5`) | `6` / `14` | `1` | `0` | `""` | Fortify / battle-morale combat modifier (`+param1`). |
| `4` | `2` (`2`) | `4` / `9` | `1` | `0` | `""` | Fear / enemy combat penalty (`-param1` or `+param1` fear tier). |
| `5` | `2` (`1`) | `4` / `6` | `1` | `0` | `""` | Valor / anti-fear or inspiration modifier (`+param1`). |
| `6` | `3` (`3`) | `3` / `9` | `1` | `0` | `""` | Siege / wall defence modifier (`+param1` fortification/wall bonus). |
| `7` | `2` (`2`) | `15` / `2` | `4, 8` | `0` | `""` | Personal movement bonus (`+param1` movement points to caster/bearer). |
| `8` | `3` (`3`) | `3` / `14` | `1, 2` | `0` | `""` | Personal strength bonus (`+param1` strength to caster/bearer). |
| `9` | `1` (`0`) | `1` / `2` | `0` | `0` | `""` | Personal/stack terrain movement penalty immunity (all-terrain / pathfinder flag). |
| `11` | `1` (`1`) | `1` / `8` | `3` | `0` | `""` | Income / gold per turn bonus (`+param1` or `param1 ×` gold factor `(?)`). |
| `12` | `2` (`2`) | `3` / `4` | `2` | `0` | `""` | Engineering / city construction discount (`param1`; interacts with `[BUILDING]` costs in `.rul`, §S-M5-01). |
| `13` | `2` (`2`) | `2` / `6` | `0` | `0` | `""` | Personal flight flag (`0` param; grants Flight movement mode to caster/bearer). |
| `14` | `2` (`2`) | `4` / `4` | `1, 2` | `0` | `""` | Personal hits bonus (`+param1` hits to caster/bearer; subject to the engine/display maximum-hits cap — a code constant not in `.rul`, raised by W3CP `F-11`, §S-M5-01 / §S-M5-W3CP; W3CP `F-06` restricts amplification to once at caster level 8). |
| `15` | `0` (`0`) | `3` / `2` | — | — | — | Hero/item non-spell passive skill (`param1 == 0`; stealth/ambush or terrain flag `(?)`). |
| `16` | `1` (`1`) | `1` / `3` | `0` | `0` | `""` | Invisibility flag (`0` param; conceals stack/unit on overland map). |
| `17` | `5` (`6`) | `0` / `6` | `2, 4, 5, 6` | `0` | `""` | Group movement bonus (`+param1` movement points to entire stack). |
| `18` | `2` (`2`) | `0` / `5` | `1` | `0` | `""` | Group hits bonus (`+param1` hits to stack units; subject to the W3CP `F-11` maximum-hits code cap; W3CP `F-06` restricts amplification to once at caster level 8). |
| `20` | `0` (`0`) | `60` / `0` | — | — | `.SPL` stem | **Learn Spell** (used only in `.HER` slots; `ref_code` names `<stem>.SPL`; see §4.1). |
| `22` | `14` (`16`) | `0` / `0` | `1..2` (`0..6` SSG) | `0..5` (`0..10` SSG) | `.ARM` stem | **Summon Army** (instant): summons `param1..param2` (or fixed `param1` when `param2 == 0` or `param1 == param2`) units of `ARMY/<ref_code>.ARM`. W3CP `F-06` restricts summon amplification to once at caster level 8 (`[R]`/`[B]`; `[C]` cfg comment conflict `(?)`). |
| `23` | `2` (`2`) | `1` / `3` | `1, 4` (`1, 2` SSG) | `0` | `""` | Personal attack/movement or scouting bonus (`+param1`; paired with personal buffs and map reveal). |
| `24` | `0` (`0`) | `0` / `2` | — | — | — | Item-only group bonus (`+param1`). |
| `25` | `1` (`1`) | `0` / `0` | `0` | `0` | `""` | Bless / cure stack status or holy blessing flag (`param1 == 0` `(?)`). |
| `26` | `2` (`2`) | `0` / `1` | `3, 5` | `0` | `""` | Enemy strength penalty (`-param1` strength to enemy armies in combat). |
| `27` | `1` (`1`) | `0` / `0` | `5` | `0` | `""` | Enemy movement penalty (`-param1` movement to target enemy stack). |
| `28` | `1` (`1`) | `1` / `6` | `3` (`2` SSG) | `0` | `""` | Combat dice / attack modifier (`+param1`). |
| `29` | `1` (`1`) | `0` / `0` | `12` | `0` (`10` SSG) | `""` | **Reveal Map** (instant): reveals fog of war in a `param1`-tile radius around caster and reveals contents of `param2` ruins (`param2 == 10` in vanilla `SSGData/`, `0` in Frontier `SPELL/`). |
| `30` | `1` (`0`) | `2` / `4` | `1` | `0` | `""` | Personal combat / armour or resistance modifier (`+param1`; added to Frontier single-unit combat spell). |
| `31` | `1` (`1`) | `0` / `2` | `1` | `0` | `""` | Group flight / stack movement mode modifier (`param1 == 1`). |
| `32` | `1` (`1`) | `0` / `3` | `1` | `0` | `""` | Personal combat strike bonus (`+param1`). |
| `33` | `1` (`1`) | `0` / `2` | `5` | `0` | `""` | Enemy combat/defence debuff (`-param1`; paired in multi-slot hex spell). |
| `35` | `1` (`1`) | `0` / `0` | `0` | `0` | `""` | **Teleport** (instant, `param1 == 0`): teleports caster's stack to a friendly city or target tile `(?)`. |
| `36` | `1` (`1`) | `0` / `0` | `0` (`2` SSG) | `0` | `""` | **Create Artefact / Item** (instant): generates a random item (`param1` = item tier/quality selector: `2` in `SSGData/`, `0` in `SPELL/` `(?)`). |
| `38..39` | `0` (`1` for `39`) | `0` / `4` | `2` (SSG `39`) | `0` | `""` | Vanilla combat/missile modifier (`39` replaced by `43` in Frontier `SPELL/`). |
| `40` | `1` (`1`) | `0` / `0` | `5` | `0` | `""` | Enemy stack debuff component (`-param1`; 3rd slot of 4-slot hex spell). |
| `41` | `0` (`0`) | `0` / `1` | — | — | — | Item-only passive/combat bonus (`param1 == 1` `(?)`). |
| `42` | `2` (`1`) | `0` / `1` | `1` | `0` | `""` | Group disease / poison / chaos combat special attack (`param1 == 1`; interacts with `[COMBAT] BaseDiseaseChance` / `BasePoisonChance` in `.rul`, §5.1 `(?)`). |
| `43` | `2` (`1`) | `0` / `1` | `1` | `0` | `""` | Group lightning / missile / shock combat special attack (`param1 == 1`; interacts with `[COMBAT] BaseLightningChance` in `.rul` and W3CP `F-04`, §5.1 `(?)`). |
| `44..46` | `0` (`0`) | `6` / `7` | — | — | — | Hero/item non-spell combat/resistance flags (`param1 == 0`). |
| `47..51` | `3` (`4`) | `2` / `1` | `0` | `0` | `""` | Critical-strike / Slay / special combat effect (`param1 == 0`; mapping to `[COMBAT] BaseAssassinationChance` / `BaseCurseChance` / `BaseParalyzationChance` in `.rul` vs internal code constants is `(?)`). Vanilla `SSGData/` uses `47, 48, 49, 50` across all 4 slots of a single spell; Frontier `SPELL/` consolidates that spell to `47` (personal) + `51` (group). |
| `52` | `2` (`0`) | `2` / `2` | `1` | `0` | `""` | Frontier-added group fortification/regeneration/ward bonus (`+param1`; added as 2nd slot to two Frontier buff spells). |
| `53` | `1` (`0`) | `1` / `3` | `1` | `0` | `""` | Undead / raise-dead / necromancy combat ability (`+param1`; replaces direct skeleton summon in Frontier reanimation spell). |
| `54` | `1` (`1`) | `0` / `0` | `1` | `0` | `""` | **Life Drain / Heal** (`param1 == 1`): drains enemy life / heals friendly stack (instant/combat behavior `(?)`). |
| `55` | `0` (`0`) | `3` / `2` | — | — | — | Hero/item non-spell passive bonus (`param1 ∈ {1, 2}`). |
| `56` | `1` (`1`) | `0` / `0` | `1` | `0` | `""` | **Mana Drain** (`param1 == 1`): steals/drains mana from an enemy spellcaster `(?)`. |
| `57` | `0` (`0`) | `1` / `0` | — | — | — | Hero-only non-spell ability (`param1 == 0`). |
| `58` | `2` (`1`) | `0` / `0` | `8` (`0` in 2nd slot) | `0` | `""` | **Banish Summoned Units** (instant): destroys summoned units in an enemy stack within `param1` tiles (`param1 == 8` when standalone; `param1 == 0` when paired as slot 1 of Frontier's combined Dispel+Banish spell). |
| `59` | `1` (`1`) | `0` / `0` | `8` | `0` | `""` | **Shatter Item** (instant): destroys an item carried by an enemy hero within `param1 == 8` tiles. |
| `60` | `1` (`1`) | `0` / `0` | `0` (`8` SSG) | `0` | `""` | **Dispel Active Spells** (instant): cancels active spells on an enemy stack within `param1` tiles (`8` in `SSGData/`; `0` in `SPELL/` where it is paired with `effect_code == 58`). |

---

### 4. How spells are bound to heroes/classes (`HERO/*.HER`) and items (`ITEMS/*.ITM`)

#### 4.1 Hero class progression and spell binding in `HERO/*.HER` (partially resolves §S-M1-02 open question 3; supersedes `src/core/hero.h` placeholder comments)

Every `.HER` file in `HERO/*.HER` (`15` files) and `SSGData/*.HER` (`15` files) is `1380 B` (`0x564`). Measuring
`0x10F..0x4AF` across all 30 files resolves the `0x10F..0x3AE` title table and `0x3AF..0x4AF` per-level progression
and spell-binding tables of §S-M1-02 open question 3 (while `@0x20` duplicate class name, `0xDB..0x10E`, `u16@0x3D2`
exact runtime role, and `0x4B0..0x563` remain `(?)`), and supersedes the `REALMRUN_HERO_MAX_LEVEL 8` / placeholder
threshold comments in `src/core/hero.h`:

| Offset (hex) | Offset (dec) | Size | Type | Field name | Observed values (`15/15` `HERO/*.HER`) | Meaning |
|---|---:|---:|---|---|---|---|
| `0x10F..0x24E` | `271..590` | `320 B` | `char[10][32]` | `male_titles[0..9]` | 10 NUL-terminated ASCII rank titles | Male hero level 1..10 class titles. |
| `0x24F..0x26E` | `591..622` | `32 B` | `u8[32]` | `title_pad_0` | All `0x00` (**15/15**) | Unused 11th title slot / zero separator. |
| `0x26F..0x3AE` | `623..942` | `320 B` | `char[10][32]` | `female_titles[0..9]` | 10 NUL-terminated ASCII rank titles | Female hero level 1..10 class titles. |
| `0x3AF..0x3D1` | `943..977` | `35 B` | `u8[35]` | `title_pad_1` | All `0x00` (**15/15**) | Zero padding after female rank titles. |
| `0x3D2..0x3D3` | `978..979` | `2 B` | `u16` | `starting_ap` | `3` (`3` classes), `4` (`5` classes), or `5` (`7` caster classes) | Initial ability-point (AP) or caster-tier rating at hero creation (`3` martial, `4` hybrid, `5` pure spellcaster; exact formula in play `(?)`). |
| `0x3D4..0x3E7` | `980..999` | `20 B` | `u16[10]` | `xp_thresholds[0..9]` | `8` ascending non-zero thresholds (`12..300` in `HERO/`) + two trailing `0`s (`[8]==0, [9]==0` in **15/15**) | Cumulative XP thresholds for hero level-ups (matched against `FRONTIER-DOCS/` XP progression notes). |
| `0x3E8..0x3FB` | `1000..1019` | `20 B` | `u16[10]` | `ap_grants[0..9]` | `1..6` in `[0..8]`, `[9] == 0` (**15/15**): `(1,1,2,2,3,3,4,5,6,0)` when `starting_ap==5`; `(1,2,2,2,3,3,5,5,6,0)` when `4`; `(1,2,2,3,3,3,5,6,6,0)` when `3` | Ability points (AP) awarded at each level-up (`[0..8]` for levels 2..10). |
| `0x3FC..0x49B` | `1020..1179` | `160 B` | `EffectSlot[10]` | `class_skills[0..9]` | 10 × 16-byte `EffectSlot` records (`effect_code != 0` in **150/150** slots) | The 10 learnable class abilities/spells (tiers 1..10). A slot grants a **spell** iff `effect_code == 20` (`Learn Spell`), with `param1 == 0`, `param2 == 0`, and `ref_code` at `+0x06` holding the case-insensitive `.SPL` stem (`100%` match against `FRONTIER-DOCS/Frontier-Hero-Rework-Chart.jpg`). |
| `0x49C..0x4AF` | `1180..1199` | `20 B` | `u16[10]` | `skill_ap_costs[0..9]` | `1..4` AP (**150/150** slots in `1..4`; ascending/non-decreasing per class in **15/15**) | Ability-point (AP) cost to purchase the corresponding `class_skills[i]` slot (`1..4` AP). |

* **Hero spell-slot evidence counts:**
  * In Frontier `HERO/*.HER` (`15` classes, `150` slots): **12/15** classes have `1..8` spell slots (`effect_code == 20`); **3/15** pure martial classes have `0` spell slots and `10` non-spell skill slots. Total `effect_code == 20` slots: **60/150**, referencing **41** distinct `.SPL` stems; **60/60** resolve case-insensitively to `SPELL/<ref_code>.SPL`.
  * In vanilla `SSGData/*.HER` (`15` classes, `150` slots): **54/150** slots have `effect_code == 20`, referencing **43** distinct `.SPL` stems; **54/54** resolve case-insensitively to `SSGData/<ref_code>.SPL` and `SPELL/<ref_code>.SPL`.

#### 4.2 Item ability slots in `ITEMS/*.ITM` (partially resolves §S-M1-02 open question 2; supersedes `src/core/item.h` placeholder comment)

Every `.ITM` file in the 230-entry input manifest (`100` uppercase `ITEMS/*.ITM` files: `84` × `216 B` + `16` × `218 B`;
note that `ITEMS/` also has `2` lowercase `.itm` files — `1` × `216 B` and `1` × `218 B`, `4/4` populated slots with
codes `1, 8, 23, 39` — for a full case-insensitive directory total of `102` files: `85` × `216 B` + `17` × `218 B`,
`164/204` populated, `40/204` empty) contains **2 × 16-byte `EffectSlot` records** at `0xB8..0xC7` (`slot 0`) and
`0xC8..0xD7` (`slot 1`), immediately following the item combat/stat header and preceding the optional 2-byte
`0xD8..0xD9` tail in 218-byte files:

* Across all `200` item slots in the `100` `ITEMS/*.ITM` files, **160/200** are populated (`effect_code ∈ 1..55`:
  `100/100` in `slot 0` and `60/100` in `slot 1`) and **40/200** are empty (`effect_code == 0`, all in `slot 1`).
  In particular, `slot 1` (`0xC8..0xD7`) is non-zero in **`44/84`** of the `216-B` files as well as **`16/16`** of the
  `218-B` files — superseding the 3-sample S-M1-02 statement that `0xC8`/`0xCA` were set only in 218-B files, and
  superseding the `src/core/item.h` comment that no `.ITM` field was proven to carry a bonus (while the 216-vs-218 B
  `0xD8..0xD9` tail and `0xB0..0xB3` in §S-M1-02 OQ 2 remain `(?)`).
* **0/200** item slots use `effect_code == 20` (`Learn Spell`) or `effect_code == 22` (`Summon Army`), and
  **200/200** have `param2 == 0` and an empty `ref_code` (`byte +0x06 == 0x00`).
* Items therefore grant passive/combat/movement abilities directly from the shared `effect_code` enum (`1..55`,
  such as flight `13`, invisibility `16`, leadership `1`, strength `8`, group movement `17`, group hits `18`)
  rather than binding `.SPL` files.

---

### 5. Cross-check against `.rul` rules keys (§S-M5-01) and W3CP `F-05` / `F-06` (§S-M5-W3CP)

#### 5.1 `.rul` keys that interact with spells (§S-M5-01)

Per `LEGAL.md` §3 and §S-M5-01, no literal `.rul` balance values are reproduced here:

1. **`[SEARCHING] RuinManaNormal` and `RuinManaAGrade` (`NdM+K` dice shapes; 2 of the 5 Frontier-vs-Default `.rul` deltas):**
   Dice formulas rolling how much mana a crystal/ruin yields when searched (re-shaped in `Frontier.rul` to a
   smaller die with a larger flat add for higher mean and lower variance, §S-M5-01), feeding the side/hero mana
   pool from which `.SPL` `mana_cost` (`u16@0x90`) is spent.
2. **`[COMBAT] FinalBonusLimit`, `MoraleFearLimit`, `LeadershipChaosLimit`, and `FortifySiegeLimit` (`[min,max]` range clamps):**
   Inclusive clamps around `0` (with `FinalBonusLimit`'s negative floor raised in `Frontier.rul`, §S-M5-01) that
   bound combat modifiers contributed by spell/hero/item `effect_code` values (`1..6`, etc.). Note that the
   maximum-hits cap (raised by W3CP `F-11`, §S-M5-W3CP) is a **code/display constant not present in `.rul`**
   (§S-M5-01; `.rul` has only the 8 sections `HEROES, ALLIES, QUESTS, BUILDING, ARMYSETS, COMBAT, SEARCHING,
   MERCENARIES` and 72 keys — there is no `[GENERAL]` section or `MaxUnitHits`/`MaxUnitStrength` key in `.rul`).
3. **`[COMBAT] BaseDiseaseChance`, `BasePoisonChance`, `BaseParalyzationChance`, `BaseCurseChance`,
   `BaseAssassinationChance`, `BaseLightningChance`, and `BaseAcidChance` (plus `BaseMedalChance`):**
   Integer percentage trigger chances in `.rul` (§S-M5-01) for special combat effects; `BaseLightningChance` and
   `BaseAcidChance` additionally interact with W3CP `F-04` (`acid-lightning-bugs`, §S-M5-W3CP). Which spell
   `effect_code` values in `42..53` read which `Base*Chance` key vs internal engine constants is `(?)`.
4. **`[BUILDING] BuildCity`, `BuildSite`, `BuildLevel2`, and `BuildLevel3`:**
   Integer gold build/upgrade costs (§S-M5-01), modified when a hero/stack has an active engineering effect
   (`effect_code == 12`, `param1 == 2`; exact discount formula `(?)`).

#### 5.2 W3CP `F-05` (`spell-weighing-bug`) and `F-06` (`spells`) structural mapping

| W3CP row | Binary `.SPL` / `.HER` anchor | Vanilla behavior | W3CP (`F-05` / `F-06`) behavior & open `(?)` |
|---|---|---|---|
| **`F-05` (`spell-weighing-bug`)** | `effects[0..3]` at `0x92..0xD1` in `.SPL` (`42/46` spells in `SPELL/` have `1..3` empty slots where `effect_code == 0`) | Vanilla AI spell valuation iterates all 4 `EffectSlot` records and assigns non-zero weight to empty slots (`effect_code == 0`), skewing AI spell selection toward spells with more unused slots. | Assigns weight `0` whenever `effect_code == 0`, evaluating only populated slots (`effect_code != 0`). |
| **`F-06` (`spells`) — amplification thresholds** | Caster hero level (`1..10`, progressed via `HERO/*.HER` `xp_thresholds`) × spell `effect_code` / `param1` | Spell effects amplify at caster hero levels **6** (`×2`) and **9** (`×3`). | Lowers general spell amplification thresholds to caster hero levels **3** (`×2`) and **8** (`×3`). |
| **`F-06` (`spells`) — summon & hits cap** | `effect_code == 22` (Summon Army) and `effect_code ∈ {14, 18}` (Personal/Group Hits bonus) | Amplify at both level thresholds alongside other spells. | Per `[R]`/`[B]`, summoning (`effect_code == 22`) and hits-increase (`effect_code ∈ {14, 18}`) amplify **only once, at caster level 8**; however, the `[C]` `wl3-code-patch.cfg` comment states `"no amplification for summoning"` — conflict `(?)` noted in §S-M5-W3CP `F-06` (`wl3-code-patch.bin` is a binary patch-site bundle with no string table). Impl should keep the per-code threshold table data-driven. |
| **`F-06` (`spells`) — level-up active spell update** | Active sustained spell effects on a hero when the hero levels up | Active-effect amplification on level-up is erratic (exact vanilla misbehaviour `(?)` — trixy Q3 in §S-M5-W3CP; cannot be determined from static `.SPL`/`.HER`/`.ITM` data). | Makes amplification of already-active effects on level-up consistent (exact vanilla-vs-W3CP recomputation rule `(?)` pending trixy Q3 / Wine observation). |

---

### 6. Corpus-wide invariants (with evidence counts)

1. **Fixed record size:** `len(bytes) == 210` (`0xD2`) for **46/46** `SPELL/*.SPL` and **46/46** `SSGData/*.SPL` (`92/92` total).
2. **NUL-terminated header strings:** `name` (`0x00..0x0F`) has at least one `0x00` byte (and byte `0x0F == 0x00`) in **46/46** files (`3..15` printable ASCII chars before first `0x00`). `description` (`0x10..0x8F`) has at least one `0x00` byte (and byte `0x8F == 0x00`) in **46/46** files (`13..102` printable ASCII chars before first `0x00`).
3. **Uninitialised tail bytes after first `0x00`:** `14/46` `.SPL` files contain non-zero writer-memory residue after the first `0x00` in `name`, `description`, and/or `ref_code`. Readers must stop at the first `0x00` in every string field (`0x00..0x0F`, `0x10..0x8F`, and each slot's `+0x06..+0x0F`).
4. **Valid mana cost:** `mana_cost` (`u16@0x90`) is in `1..20` (`high byte 0x91 == 0`) in **92/92** files (`SPELL/` + `SSGData/`).
5. **Contiguous effect slots from slot 0:** In **92/92** `.SPL` files, `effects[0].effect_code != 0`, and non-zero effect slots are packed contiguously from `effects[0]` with no non-zero slot ever following an `effect_code == 0` slot (`92/92`). Slot occupancy in `SPELL/*.SPL`: 1 slot in `18/46`, 2 slots in `23/46`, 3 slots in `1/46`, 4 slots in `4/46` (`83/184` populated, `101/184` empty; in `SSGData/*.SPL`: 1 slot in `27/46`, 2 slots in `12/46`, 3 slots in `0/46`, 4 slots in `7/46`, `79/184` populated, `105/184` empty).
6. **Empty-slot zero invariant:** Whenever `effect_code == 0`, `param1 == 0`, `param2 == 0`, and `ref_code[0] == 0x00` in **101/101** empty `SPELL/` slots and **105/105** empty `SSGData/` slots (**206/206**).
7. **`param2` usage invariant:** Across all `184` `SPELL/` slots (`184` `SSGData/` slots), `param2 != 0` occurs **only** when `effect_code == 22` (`13/14` summon slots in `SPELL/`, `14/16` in `SSGData/`) or `effect_code == 29` (`1/1` reveal-map slot in `SSGData/`). For all other `effect_code` values, `param2 == 0` (**169/169** in `SPELL/`, **167/167** in `SSGData/`).
8. **`ref_code` usage & referential integrity:**
   * In `.SPL`, `ref_code[0] != 0x00` iff `effect_code == 22` (**14/14** in `SPELL/`, **16/16** in `SSGData/`); every such `ref_code` (`3..8` chars) resolves case-insensitively to an existing `ARMY/<ref_code>.ARM` (**30/30**).
   * In `.HER`, `ref_code[0] != 0x00` iff `effect_code == 20` (**60/60** in `HERO/`, **54/54** in `SSGData/`); every such `ref_code` (`3..8` chars) resolves case-insensitively to an existing `SPELL/<ref_code>.SPL` (**114/114**).
   * In `eddata/Spell.lst`, **34/34** stems resolve case-insensitively to `SPELL/<stem>.SPL`.

---

### 7. Synthetic-fixture recipe and L1 test checklist (for `T-M5-04` and `BACKLOG` 12e / `F-06`)

Never copy bytes, spell names, descriptions, or stems from the owner install. Construct synthetic 210-byte
`.SPL` buffers and synthetic `.HER` skill slots in test memory using invented identifiers (`SPL_TST1`,
`SPL_SUM1`, `UNT_GOAT`, etc.):

#### 7.1 Synthetic-fixture recipe

1. **Synthetic 210-byte `.SPL` builder (`make_synthetic_spl`):**
   * Pack `name` at `0x00..0x0F`: write an invented ASCII label (e.g. `"Test Buff\x00"`) followed by deliberate
     non-zero sentinel garbage bytes (e.g. `0xDE, 0xAD, 0xBE, 0xEF`) at `0x0A..0x0E` and `0x00` at `0x0F` to
     verify first-NUL termination.
   * Pack `description` at `0x10..0x8F`: write an invented ASCII string (e.g. `"Synthetic effect text\x00"`)
     followed by non-zero sentinel bytes in `0x30..0x8E` and `0x00` at `0x8F`.
   * Pack `mana_cost` (`u16` LE) at `0x90..0x91` (e.g. `5`).
   * Pack 4 × 16-byte `EffectSlot` records at `0x92 + i * 0x10` (`i ∈ 0..3`):
     * **Fixture A (multi-slot buff + empty slots):** Slot 0 = `(effect_code=17, param1=4, param2=0, ref_code=b"\x00" + b"\xCC"*9)` (group movement `+4` with sentinel garbage after the leading NUL in `ref_code`); Slot 1 = `(effect_code=18, param1=1, param2=0, ref_code=b"\x00"*10)` (group hits `+1`); Slots 2 & 3 = `(0, 0, 0, b"\x00" + b"\xFE"*9)`.
     * **Fixture B (summon spell):** Slot 0 = `(effect_code=22, param1=1, param2=3, ref_code=b"UNT_GOAT\x00\xAA")` referencing a synthetic `ARMY/unt_goat.arm` fixture; Slots 1..3 = empty (`effect_code=0`).
     * **Fixture C (instant map-reveal / ranged dispel):** Slot 0 = `(effect_code=29, param1=12, param2=4, ref_code=b"\x00"*10)`.
2. **Synthetic `eddata/Spell.lst` + `.HER` binding fixture:**
   * A CRLF text buffer listing `SPL_TST1\r\nSPL_SUM1\r\n` and a synthetic `.HER` progression block (`0x3D2..0x4AF`) where slot 0 has `effect_code=1, param1=1` (`cost=1` AP) and slot 3 has `effect_code=20, param1=0, param2=0, ref_code="spl_tst1"` (`cost=2` AP).

#### 7.2 L1 test checklist (`T-M5-04` spells + `12e` W3CP `F-05`/`F-06`)

* [ ] **Exact size & header validation:** Reader accepts any 210-byte `.SPL` buffer, rejects buffers `< 210` or `> 210` bytes with a structured format error, and decodes `mana_cost` (`u16@0x90`) and `effects[0..3]` (`0x92..0xD1`).
* [ ] **First-NUL string truncation:** `name` (`0x00..0x0F`), `description` (`0x10..0x8F`), and each slot's `ref_code` (`+0x06..+0x0F`) truncate strictly at the first `0x00` byte, ignoring non-zero writer-memory sentinel bytes after `0x00`.
* [ ] **Case-insensitive stem resolution:** `eddata/Spell.lst` entries and `.HER` `effect_code == 20` `ref_code` stems resolve case-insensitively to `SPELL/<stem>.SPL`; `.SPL` `effect_code == 22` `ref_code` stems resolve case-insensitively to `ARMY/<stem>.ARM`.
* [ ] **Hero spell learning (`effect_code == 20`):** A hero class learns a spell from `class_skills[i]` iff `effect_code == 20` and the hero spends `skill_ap_costs[i]` AP from `ap_grants`; non-20 slots in `class_skills[i]` apply passive/combat hero skills directly.
* [ ] **Mana deduction & colour gate:** Casting a spell deducts `mana_cost` from the caster's available mana and rejects the cast when available mana `< mana_cost`.
* [ ] **Effect dispatch (`T-M5-04`):**
  * `effect_code == 22` summons `param1..param2` (or fixed `param1` when `param2 == 0` or `param1 == param2`) units of `<ref_code>.ARM`.
  * Personal (`7, 8, 13, 14, 23, 30, 32`) vs group (`17, 18, 31, 42, 43, 51, 52`) vs enemy debuff (`2, 4, 26, 27, 33, 40`) modifiers apply to the respective target scope and respect `[COMBAT] *Limit` range clamps from `.rul` and the W3CP `F-11` maximum-hits code cap (`codepatch_units.h`).
  * Instant utility codes (`29` reveal map radius `param1` + `param2` ruins, `35` teleport, `36` create item, `58` banish, `59` shatter, `60` dispel) execute as one-shot actions.
* [ ] **W3CP `F-05` (`spell-weighing-bug`) AI valuation:** Empty slots (`effect_code == 0`) contribute `0` weight to AI spell scoring; a 1-slot spell and a 4-slot spell with identical active effects score identically.
* [ ] **W3CP `F-06` (`spells`) caster-level amplification (`12e`):**
  * Under vanilla rules mode, spell magnitudes amplify at caster levels **6** (`×2`) and **9** (`×3`).
  * Under W3CP `F-06` rules mode, general spell magnitudes amplify at caster levels **3** (`×2`) and **8** (`×3`), while summoning (`effect_code == 22`) and hits-increase (`effect_code ∈ {14, 18}`) amplify **only once at caster level 8** (`[R]`/`[B]`; `[C]` cfg comment conflict `(?)`), and active sustained effects on a hero are recomputed consistently when the hero levels up across a threshold (exact vanilla erratic misbehaviour `(?)`, trixy Q3).

---

### 8. Open `(?)` follow-up items (require black-box Wine play observation)

1. **Exact runtime duration and mana-upkeep rules per `effect_code` `(?)`:** `.SPL` stores no duration or upkeep field. Which sustained buffs last for one turn, until dispelled, or for a single battle, and whether any sustained spell drains per-turn mana upkeep in play, must be confirmed via Wine play observation.
2. **Exact amplified formula per `effect_code` at `×2` / `×3` thresholds `(?)`:** Whether `×2`/`×3` caster-level amplification multiplies `param1` (and `param2` for summons) linearly, adds `+param1` per tier, or leaves boolean flag effects (`param1 == 0`, e.g. flight `13`, invisibility `16`, critical strike `47`) unscaled, and the resolution of the W3CP `F-06` conflict `(?)` between `[R]`/`[B]` ("summoning and hits-increase spells amplify only once, at 8") and the `[C]` `wl3-code-patch.cfg` comment ("no amplification for summoning") as well as the exact vanilla erratic active-effect amplification on level-up (trixy Q3 in §S-M5-W3CP), require black-box play verification / trixy Q3.
3. **Target selection rules when `param1 == 0` on ranged instant spells `(?)`:** In `SPELL/`, combined Dispel (`effect_code == 60, param1 == 0` + `effect_code == 58, param1 == 0`) sets `param1 = 0` whereas standalone Banish/Shatter/vanilla Dispel set `param1 = 8` (tile range). Whether `param1 == 0` on codes `58..60` means "default 8-tile range" or "unlimited/adjacent range" in `Darklord.exe` needs Wine observation.
4. **Hero `u16@0x3D2` (`starting_ap` = `3, 4, 5`) exact runtime role `(?)`:** `u16@0x3D2` in `HERO/*.HER` partitions classes into martial (`3`), hybrid (`4`), and pure caster (`5`) and inversely correlates with the sum of `ap_grants[0..8]` (`31, 29, 27` so `starting_ap + sum(ap_grants) == 34, 33, 32`). Confirm in Wine hero creation/level-up whether `u16@0x3D2` is the level-1 starting AP pool or a caster-class tier enum.
5. **Exact combat arithmetic for secondary codes (`2..6, 11, 25, 28, 30, 32, 33, 36, 40, 52..56`) `(?)`:** While their general categories (morale, siege, gold income, bless, attack dice, item creation, drain life/mana, reanimate) are established by the manual and Frontier chart, their exact dice/percentage formulas in combat resolution need Wine play observation (`T-M5-03`/`T-M5-04`).


## W3CP details resolved from the patch (S-M5-W3CP-b)

Status: 2026-11-01. Role: spec (`Role: spec`, engine: Gemini).
Credit: **"Warlords III Code Patch by trixy"**.
Authorisation: `docs/legal/trixy-W3CP-permission-2026-10-30.md` (explicit written permission from the patch
author for any use of W3CP, including disassembly and decompilation).
Method: clean-room specification derived by disassembling **only** the patch's own files (`wl3-code-patch.bin`,
`wl3-code-patch.asi`, `blind-patcher.dll`) together with its documentation (`README.txt`, `technical.md`,
`version.md`) and configuration files (`wl3-code-patch.cfg`, `wl3-code-patch-no-tweaks.cfg`). Neither
`Darklord.exe` nor `d3d9.dll` was disassembled or decompiled (LEGAL.md §6 Q1). Vanilla behaviour is inferred
strictly from the original-byte slices carried inside `wl3-code-patch.bin` `stor`/`hook` records, the hook
callbacks in `wl3-code-patch.asi`, and the patch author's documentation; any vanilla detail outside those patched
slices remains `(?)`.
Input hash list (gitignored, 8 files): `gamedata/rea/S-M5-W3CP-b-input-hashes.sha256.txt`
(sha256 `a68eaadfd349a847164ec0a3d4e0d0ae8501cbef7152c5923235bc8a6688f895`).
Source tags: **`[P]`** = patch disassembly (`wl3-code-patch.bin`, `wl3-code-patch.asi`, `blind-patcher.dll`),
**`[R]`** = `README.txt` / `technical.md` / `version.md`, **`[C]`** = `.cfg` files.

### Patch bundle & hook architecture (`[P]`, high confidence)
- **`blind-patcher.dll` hook context:** When a `hook` record in `wl3-code-patch.bin` triggers, the trampoline
  saves the CPU flags and general-purpose registers onto the stack and passes a pointer to a 10-dword context
  structure (the 8 general-purpose registers, processor flags, and return instruction pointer) to the named
  callback in `wl3-code-patch.asi` `[P]`. Modifying the saved registers, stack pointer, flags, or return target in
  this context redirects or alters execution upon return `[P]`.
- **`wl3-code-patch.asi` startup & file-read hooks:** At startup, the ASI plugin initializes logging, reads
  `wl3-code-patch.cfg`, registers 6 named hook callbacks (two for Acid Rain retaliation/loop continuation, one for
  Lightning Warding, one for AI null-effect weighting, one for conquered-city tier display, and one for file-read
  interception), and applies `wl3-code-patch.bin` `[P]`. The 20th (unnamed `""`) group in `wl3-code-patch.bin` is
  always active and installs the file-read hook on the game's file-reading wrapper `[P]`. The ASI plugin queries
  whether each of three tweak groups is enabled and, when active, registers in-memory post-read record patchers
  keyed by 4-character file extension (`[P]`):
  1. `wl3-production-time` → `.ARM` (`252`-byte unit records) `[P]`.
  2. `wl3-hp` → `.HER` (`1380`-byte hero class records) `[P]`.
  3. `wl3-sites-income` → `.SIT` (`46`-byte site records, read one record at a time) `[P]`.
- **`SAGETEXT.TEX` in-memory text patching:** After registering the file hooks, the ASI plugin ensures
  `SAGETEXT.TEX` is loaded in memory and overwrites specific indexed UI strings in-place (enforcing
  `new_len <= old_len`) when `wl3-sites-income` or `wl3-quest-penalty` is active `[P]`.

---

### Resolved open questions Q1–Q7

#### Q1 — Disposition terms (F-01 / F-02): per-term direction (vanilla vs W3CP), bribery-to-bias, full-table loop, and `/50` vs `/13` (`[P][R]`, high confidence)
- **Scale & notation:** Disposition is stored as an integer **ire** score per ordered pair of sides `(observer, subject)`, where **lower ire = friendlier** (`0` is minimum ire / maximum friendliness; `≥ 90` is maximum hostility, see Q2) `[P][R]`. Let `subject` be the outer-loop side (`me` in `technical.md`) and `observer` be the inner-loop side (`side` in `technical.md`) whose ire toward `subject` (`ire[observer][subject]`) is being computed `[P][R]`.
- **Per-side event matrix layout:** Per-side diplomatic history tables (treachery, bribery, city razing) use a per-side record stride of `589` words (`1178` bytes) per actor side, with an 8-word per-target-side array inside each side's record (`table[actor][target]`) `[P]`. Permanent bias uses a separate 8×8 table of 16-bit words (`stride = 28` words = `56` bytes per row side, `2` bytes per column side: `bias_word[observer][subject]`) `[P]`.
- **Exact per-term direction (vanilla bug vs W3CP fix) when computing `ire[observer][subject]` (`[P][R]`, high confidence):**
  *(Note: the patch bytes in `wl3-diplomacy-bugs` only rewrite the matrix row/column index registers, the hero/army local-variable slot, the permanent-bias lookup, the F-02 bribery-to-bias helper, and the 0..7 outer loop `[P]`; the per-term weights below come from `technical.md` `[R]` and match §"Disposition update" above and `src/core/diplomacy.c`.)*
  1. **Direct treachery (`+10 * count` ire `[R]`):**
     - *Vanilla:* Indexed `treachery[observer][subject]` — if `observer` betrayed `subject`, `observer`'s ire toward `subject` worsened (`+10` per treachery) `[P][R]`.
     - *W3CP:* Swaps row and column to `treachery[subject][observer]` — if `subject` betrayed `observer`, `observer`'s ire toward `subject` worsens (`+10` per treachery) `[P][R]`.
  2. **Third-party treachery (`+10` allied / `+5` peace / `+1` war per treachery `[R]`):**
     - *Vanilla:* For each third side `other` (`other != subject` and `other != observer`), indexed `treachery[observer][other]` — if `observer` betrayed `other`, `observer`'s ire toward `subject` worsened `[P][R]`.
     - *W3CP:* Swaps the actor row to `subject` (`treachery[subject][other]`, guarding `other != observer`) — if `subject` betrayed a third party `other`, `observer`'s ire toward `subject` worsens by `+10` if `observer` is allied with `other`, `+5` if at peace, or `+1` if at war (`+weight * treachery[subject][other]`) `[P][R]`.
  3. **Bribery immediate disposition term (`-floor(bribe / 50)` normal or `-floor(bribe / 13)` greedy `[R]`):**
     - *Vanilla:* Indexed `bribe[observer][subject]` — gold `observer` paid to `subject` reduced `observer`'s ire toward `subject` `[P][R]`.
     - *W3CP:* Swaps row and column to `bribe[subject][observer]` — gold `subject` paid to `observer` reduces `observer`'s ire toward `subject` (`-floor(bribe[subject][observer] / 50)` or `/ 13`) `[P][R]`.
  4. **City razing (`+5` allied / `+20` non-allied ire per razed city `[R]`):**
     - *Vanilla:* Indexed `razed[observer][subject]` — cities belonging to `subject` that `observer` razed worsened `observer`'s ire toward `subject` (`+5` per city if allied, `+20` otherwise) `[P][R]`.
     - *W3CP:* Swaps row and column to `razed[subject][observer]` — cities belonging to `observer` that `subject` razed worsen `observer`'s ire toward `subject` (`+5` per city if allied, `+20` otherwise) `[P][R]`.
  5. **Stronger heroes (`+5` ire per extra hero `[R]`) and stronger armies (`+5` ire per full 5 extra armies, i.e. `+5 * floor((armies[subject] - armies[observer]) / 5)` `[R]`):**
     - *Vanilla:* Loaded the outer-loop side index (`subject`) instead of the inner-loop side index (`observer`) at the comparison operand (`heroes[subject] > heroes[subject]` and `armies[subject] > armies[subject]`), comparing `subject` against itself `[P][R]`.
     - *W3CP:* Loads the inner-loop side index (`observer`) from its local variable slot so `observer`'s ire toward `subject` adds `+5 * (heroes[subject] - heroes[observer])` when `heroes[subject] > heroes[observer]` and `+5 * floor((armies[subject] - armies[observer]) / 5)` when `armies[subject] > armies[observer]` `[P][R]`.
  6. **Permanent bias (`+bias` ire `[P][R]`):**
     - *Vanilla:* Read the 16-bit word `bias_word[subject][observer]` (`subject`'s permanent bias toward `observer`) `[P][R]`.
     - *W3CP:* Loops `observer = 7` down to `0` (stepping row offset by `-56` bytes from `448`) and sign-extends the **low byte** (`i8`) of `bias_word[observer][subject]` (`observer`'s permanent bias toward `subject`) `[P][R]`.
- **Bribery-to-permanent-bias update (F-02, `[P][R]`, high confidence):**
  - Before advancing the outer loop, W3CP calls an injected helper for the side `subject` that initiated the diplomacy update `[P]`.
  - For each `observer` from `7` down to `0`:
    1. Reads cumulative gold `bribe_gold = u16(bribe[subject][observer])` and computes `new_steps = floor(bribe_gold / 1000)` using unsigned integer division by `1000` `[P]`.
    2. Reads `u16_val = bias_word[observer][subject]`. The **low signed byte** (`cur_bias = i8(u16_val & 0xFF)`) is `observer`'s current permanent bias toward `subject` `[P]`. The **high signed byte** (`hi = i8(u16_val >> 8)`) stores the previously applied bribery step count, encoded as `old_steps = (hi < 0) ? ~hi : hi` (bitwise NOT when negative, so that a fresh `-1` negative bias word decodes to `old_steps = ~(-1) = 0` without separate initialization) `[P]`.
    3. Computes the delta `delta = old_steps - new_steps` and updates `new_bias = cur_bias + delta` (so each new `1000` gold of cumulative bribery subtracts `1` from `cur_bias`, improving permanent bias by 1 point) `[P]`.
    4. Re-encodes the high byte as `encoded_hi = (new_bias < 0) ? ~new_steps : new_steps`, packs `(encoded_hi << 8) | (new_bias & 0xFF)`, and writes the 16-bit word back to `bias_word[observer][subject]` `[P]`.
- **Full 8×8 disposition table recomputation (`[P][R]`, high confidence):**
  - Vanilla only updated dispositions for the single side passed into the function and contained dead/debug logging code at the end of the function `[P]`.
  - W3CP initializes the outer-loop side counter to `0` at function entry and, at function exit, jumps into the space freed by removing the debug logging code to increment the outer-loop side counter from `0` to `7` (`while (++side < 8)`), recomputing all 8 rows of the 8×8 disposition table on every call `[P]`.
- **What remains `(?)` in Q1:**
  - The condition that selects `floor(bribe / 50)` vs `floor(bribe / 13)` in the immediate bribery term, and the pre-modifier starting ire value before summing terms, reside in unpatched `Darklord.exe` instructions outside Site 4's 11-byte matrix-index patch `[P]`. Per the clean-room rule (no `Darklord.exe` disassembly), both remain `(?)` from the patch alone (to be fixed by L3 black-box observation if needed).

#### Q2 — Coloured Diplomatic Report eligibility rules (F-03, `wl3-diplomacy-mod`) (`[P][R]`, high confidence)
- **Inputs:**
  1. `ire`: the listed side's 16-bit signed ire toward the viewing player `[P]`.
  2. `perm_bias`: the listed side's **signed 8-bit permanent bias** toward the viewing player (`i8(bias_word[listed_side][viewer_side] & 0xFF)`) — the exact same permanent-bias byte updated by F-02 (`floor(bribe / 1000)`) and read by F-01 `[P]`.
- **Step 1 — Ire band index (`0..8`) and default text colour (`0x4c..0x44`):**
  - Vanilla compared `ire` against `< 5, < 10, < 15, < 20, < 30, < 40, < 60, < 90, >= 90` `[P]`.
  - W3CP changes **only the first threshold** from `5` to `1` (`ire < 1`, i.e. `ire <= 0`), leaving the other seven thresholds unchanged `[P][R]`:
    - Band `0` (`ire < 1` in W3CP; `ire < 5` in vanilla): band `0`, default colour `0x4c` (`76`) `[P]`.
    - Band `1` (`1 <= ire < 10` in W3CP; `5 <= ire < 10` in vanilla): band `1`, default colour `0x4b` (`75`) `[P]`.
    - Band `2` (`10 <= ire < 15`): band `2`, default colour `0x4a` (`74`) `[P]`.
    - Band `3` (`15 <= ire < 20`): band `3`, default colour `0x49` (`73`) `[P]`.
    - Band `4` (`20 <= ire < 30`): band `4`, default colour `0x48` (`72`) `[P]`.
    - Band `5` (`30 <= ire < 40`): band `5`, default colour `0x47` (`71`) `[P]`.
    - Band `6` (`40 <= ire < 60`): band `6`, default colour `0x46` (`70`) `[P]`.
    - Band `7` (`60 <= ire < 90`): band `7`, default colour `0x45` (`69`) `[P]`.
    - Band `8` (`ire >= 90`): band `8`, default colour `0x44` (`68`) `[P]`.
- **Step 2 — Peace / alliance colour override (`[P]`, high confidence):**
  - After writing the band index (`0..8`) and default ire colour (`0x4c - band`), W3CP tests `perm_bias = i8(bias_word[listed_side][viewer_side] & 0xFF)` `[P]`:
    - If `perm_bias > 0`: **no override** — keeps the red/orange/yellow ire-band colour (`0x44..0x4c`) `[P]`.
    - If `perm_bias == 0`: overwrites the row colour with **`0x2b` (`43`, blue)** — **peace-eligible** `[P][R]`.
    - If `perm_bias < 0`: overwrites the row colour with **`0x3b` (`59`, green)** — **alliance-eligible** `[P][R]`.
- **What remains `(?)` in Q2:** None for the F-03 report rule itself (`100%` resolved `[P]`). How the AI's actual peace/alliance acceptance roll combines `perm_bias <= 0` with `ire` during diplomatic negotiations is in unpatched `Darklord.exe` (`(?)`).

#### Q3 — Spell amplification on level-up and casting: active effects, summoning, and hits-increase spells (F-06, `wl3-spells`) (`[P][R][C]`, high confidence)
- **Hero level representation:** Internally, hero level in the spell amplification routines is **0-based (`0..9`)**, corresponding to displayed 1-based hero levels **`1..10`** (`0` = level 1, `2` = level 3, `5` = level 6, `7` = level 8, `8` = level 9) `[P]`.
- **What vanilla active-effect amplification on level-up did wrong (`[P]`, high confidence):**
  1. **0-based vs 1-based level off-by-one inside the rescaling loop:** At the outer gate before the loop, vanilla compared the 0-based old level (`old_lvl`) and new level (`new_lvl`) against `5` and `8` (displayed levels 6 and 9) `[P]`. Inside the 4-slot active-effect loop, however, vanilla compared the **same** 0-based values against **`6` and `9`** (`old_lvl < 9`, `old_lvl < 6`, `new_lvl >= 9`) `[P]`!
     - Consequently, when a hero levelled from level 5 (`old_lvl = 4`) to level 6 (`new_lvl = 5`), `old_lvl < 6` held and the effect doubled from `1×` to `2×` `[P]`.
     - If that hero later levelled from level 6 (`old_lvl = 5`) across the second threshold to level 9 (`new_lvl = 8`), `old_lvl < 6` **still** held (because `5 < 6`), so vanilla treated the already-doubled `2×` value as unamplified (`1×`) instead of halving it first, and `new_lvl >= 9` (`8 >= 9`) failed! Conversely, levelling from level 7 (`old_lvl = 6`) to level 9 (`new_lvl = 8`) halved the value and added it (`2× → 3×`), while levelling to level 10 (`new_lvl = 9`) with `old_lvl = 5` added the `2×` value **twice** (`2× → 6×`) `[P]`!
  2. **No per-effect exception for single-amplification effects:** Vanilla's active-effect loop rescaled all 4 active-effect slots identically without checking the effect type ID `[P]`.
- **W3CP active-effect rescaling formula on level-up (`[P]`, high confidence):**
  - Outer gate triggers whenever `(old_lvl < 2 && new_lvl >= 2)` or `(old_lvl < 7 && new_lvl >= 7)` (0-based `2` and `7` = displayed levels **3** and **8**) `[P]`.
  - Defines helper `M(lvl, effect_type)` returning the amplification multiplier `∈ {1, 2, 3}` for 0-based `lvl`:
    - Start with `M = 1` `[P]`.
    - If `effect_type != 18` (`0x12`) and `effect_type != 54` (`0x36`) **and** `lvl >= 2` (displayed level `>= 3`): `M += 1` `[P]`.
    - If `lvl >= 7` (displayed level `>= 8`): `M += 1` `[P]`.
  - For each of the 4 active-effect slots (`slot = 0..3`) and both 16-bit effect magnitude words in the slot:
    - `new_val = floor((old_val * M(new_lvl, effect_type)) / M(old_lvl, effect_type))` (unsigned 32-bit multiply followed by unsigned integer floor division) `[P]`.
- **Summoning spells vs Hits-increase spells (`[P][R][C]`, high confidence — resolves `.cfg` vs `version.md` discrepancy):**
  - **Summoning spells:** **Never amplify at any hero level (`multiplier = 1` always)** `[P][R]`. In the spell-casting routine, W3CP replaces the hero's level multiplier (`1..3`) with constant `1` in the dice-roll call and eliminates the fixed-count multiplication branch `[P]`. Thus `version.md` (*"Summoning spells are no longer amplified with hero level"*) matches the binary; the `.cfg` comment (*"Summoning spells and spells increasing hits are only amplified once at level 8"*) lumped the two together imprecisely `[P][R][C]`.
  - **Hits-increase spells (effect types `18` and `54`):** **Amplify once, at displayed hero level 8 (0-based `lvl >= 7`)**, giving multiplier `1×` at levels 1–7 and `2×` at levels 8–10 (both when cast — skipping the first `+1` multiplier increment — and when rescaled as an active effect on level-up via the `effect_type == 18 || effect_type == 54` check in `M`) `[P][R]`.
  - **All other amplifiable spells:** **Amplify twice, at displayed hero levels 3 and 8 (0-based `lvl >= 2` and `lvl >= 7`)**, giving multiplier `1×` at levels 1–2, `2×` at levels 3–7, and `3×` at levels 8–10 `[P][R]`.
- **What remains `(?)` in Q3:** None (`100%` resolved `[P]`).

#### Q4 — AI hero skill/spell weighting and randomness formula (F-07, `wl3-ai-skills` + F-05, `wl3-spell-weighing-bug`) (`[P][R]`, high confidence)
- **Dice helper convention (`[P]`):** Across `wl3-quests` and `wl3-ai-skills`, the game's dice function takes `(N, M, K)` and returns `NdM + K` (sum of `N` uniform `1..M` rolls plus signed offset `K`, range `[N + K, N*M + K]`) `[P]`.
- **Skill & spell weight multipliers changed by `wl3-ai-skills` (`[P]`, high confidence):**
  Let `base_weight` be the signed 16-bit base weight of the candidate upgrade (`i16` at offset `+2` of the skill descriptor):
  1. **Movement upgrade skill (keyed by hero's current movement `move`):**
     - *Vanilla:*
       - `move < 15`: `weight = base_weight * 15`
       - `15 <= move < 19`: `weight = base_weight * 10`
       - `move >= 19`: `weight = base_weight * 5` `[P]`.
     - *W3CP:*
       - `move < 20`: `weight = base_weight * 7`
       - `20 <= move < 30`: `weight = base_weight * 4`
       - `move >= 30`: `weight = base_weight * 2` `[P]`.
  2. **Warding / Group Warding upgrade skill (keyed by hero's packed upgrade bits `& 0x1e00`):**
     - *Vanilla:*
       - `(bits & 0x1e00) < 0x0a00`: `weight = base_weight * 6`
       - `0x0a00 <= (bits & 0x1e00) < 0x0e00`: `weight = base_weight * 5`
       - `(bits & 0x1e00) >= 0x0e00`: `weight = base_weight * 3` `[P]`.
     - *W3CP:* Unconditionally `weight = base_weight * 5` (independent of current warding tier) `[P]`.
  3. **Spell / caster upgrade weight multiplier:**
     - *Vanilla:* Multiplied by `20` `[P]`.
     - *W3CP:* Multiplied by `10` `[P]`.
- **Randomness formula at the end of AI skill/spell evaluation (`[P]`, high confidence):**
  - *Vanilla:* Rolled `roll = 1d40 + 80` (`N = 1, M = 40, K = 80`, uniform integer in **`81..120`**, i.e. `81%..120%` — corrects the earlier S-M5-W3CP `"40–80 %"` estimate which misread `M = 40, K = 80` as a range), computed `final_weight = trunc((weight * roll) / 100)` via signed integer division by `100`, and clamped `final_weight <= 0` to `1` `[P]`.
  - *W3CP:* Rolls `offset = 1d21 - 11` (`N = 1, M = 21, K = -11`, uniform integer in **`-10..+10`**), adds it to `weight`, and clamps negative results to `0`:
    `final_weight = max(0, weight + (1d21 - 11))` `[P]`.
- **Null-effect weight fix (F-05, `wl3-spell-weighing-bug` / `make_null_effect_weigh_0`, `[P]`, high confidence):**
  - Hooked at the entry of the AI effect-scoring function (which scores individual effects on spells and items) `[P]`.
  - Checks the 16-bit effect type ID at offset `+0` of the effect struct pointer (`2nd` stack argument): if `effect_type == 0`, the hook immediately returns `0` to the caller, preventing empty effect slots on single-effect spells or items from adding a non-zero default weight `[P][R]`.
- **What remains `(?)` in Q4:** None (`100%` resolved `[P]`).

#### Q5 — Rounding of city-level income (F-13) and `1/16`-per-city army upkeep (F-14) (`[P]`, high confidence)
- **F-13 (`wl3-city`) city income formula & rounding (`[P]`, high confidence):**
  - Both the city-info UI display and the per-turn treasury collection compute city gold income from the city's unsigned 8-bit `base_income` (offset `+0xa7` in the 222-byte city record) and unsigned 8-bit `city_level` (offset `+0xa4`: `0` = Ruin, `1` = Citadel, `2` = Castle, `3` = Fortress) using **unsigned integer multiplication followed by a 1-bit right shift (`>> 1`, exact floor division by 2)** `[P]`:
    - **Per-turn income added to owning side's treasury:**
      - If `city_owner >= 8` (neutral/unowned) or `city_level == 0` (ruin): `income = 0` (skipped) `[P]`.
      - For `city_level ∈ {1, 2, 3}`: `income = (base_income * city_level) >> 1 = floor((base_income * city_level) / 2)` `[P]`.
      - Explicitly: odd `base_income` at level 1 (`×0.5`) or level 3 (`×1.5`) **truncates/floors down** by `0.5` gold (e.g. `15 → 7` at level 1, `15 → 22` at level 3) `[P]`.
    - **City UI display when `city_level == 0` (ruin):** If `city_level == 0`, the UI display increments the level multiplier twice to `2` before `(base_income * mult) >> 1`, displaying `base_income` (`×1`) for an unrazed/previewed base value `[P]`.
- **F-14 (`wl3-upkeep`) army upkeep formula, order of operations & rounding (`[P]`, high confidence):**
  - **Order of operations:** Upkeep scaling is applied **once per side to the side's summed total army upkeep**, *after* the per-army loop has summed the individual upkeep of all armies owned by each side into the 8-element `u16 base_upkeep[0..7]` array `[P]`.
  - **Formula & rounding:** For each side `s ∈ 0..7` owning `cities_owned = u16(cities[s])` cities:
    `total_upkeep[s] = base_upkeep[s] + ((base_upkeep[s] * cities_owned) >> 4) = base_upkeep[s] + floor((base_upkeep[s] * cities_owned) / 16)` `[P]`.
  - Uses unsigned 32-bit multiplication followed by a 4-bit logical right shift (`>> 4`), so any fractional remainder `< 16` is **floored/truncated toward zero** `[P]`.
  - **Secondary change in `wl3-upkeep`:** To free 33 bytes inside the army upkeep loop for the 8-side city-scaling loop, W3CP compacts the dead-army coordinate check (`x < 0 || y < 0`) and removes vanilla's per-unit minimum-upkeep floor clamp (`if (unit_flags & 0x08) upkeep = max(upkeep, 4)`) `[P]`.
- **What remains `(?)` in Q5:** None (`100%` resolved `[P]`).

#### Q6 — Quest limit per side vs per hero and cancel penalty basis (F-15, `wl3-quest-penalty` + F-16, `wl3-quest-communism`) (`[P][R]`, high confidence)
- **Per side, NOT per hero (`[P]`, high confidence):**
  - Quest cooldown is tracked in an **8-entry `u16` array indexed by side (`0..7`)**, using the active side index global `[P]`.
  - In W3CP, at the end of the quest-offer generation loop (which rolls up to 3 quest choices for the player to pick from), if the number of generated quests is `> 0`, W3CP immediately writes `quest_cooldown[active_side] = 1` `[P]`.
  - Because this cooldown is per side and is set as soon as quest offers are generated (`> 0`), a side can only request/take **one quest per turn across the entire side** (switching to a second hero on the same turn still sees `quest_cooldown[active_side] == 1` and displays the `SAGETEXT.TEX` `(40, 1)` daily quest-limit message updated by the ASI) `[P]`.
- **Vanilla cancel penalty basis (`2 / 3 / 4` turns → `1 / 1 / 1` turn) (`[P]`, high confidence):**
  - Vanilla has three adjacent branches (spaced 12 bytes apart) that write `u16` immediate values `2`, `3`, and `4` into `quest_cooldown[active_side]` when a quest is cancelled, corresponding to the 3 difficulty tiers, and displays the penalty strings from `SAGETEXT.TEX` section `41` subindices `4..9` `[P]`.
  - W3CP overwrites all three `u16` immediates (`2, 3, 4`) with `1, 1, 1`, and the ASI updates `SAGETEXT.TEX` `(41, 4..9)` in memory to report a 1-turn penalty `[P]`.
- **Quest ownership sharing (F-16, `wl3-quest-communism`, `[P]`, high confidence):**
  - Each active quest record stores its assigned hero index (`u16`) at offset `+2` `[P]`.
  - At the quest completion/target check, vanilla compared the arriving hero index against `quest.hero_id` (`+2`) and only completed on equality. W3CP instead overwrites `quest.hero_id` (`+2`) with the arriving hero index and proceeds unconditionally to completion `[P]`.
  - At hero death handling, where vanilla set the side's quest state byte to `2` (failed) if the quest-owning hero died, W3CP jumps to the same reassignment instruction (`quest.hero_id = surviving_hero_id`) whenever another surviving hero of that side exists `[P]`.
- **What remains `(?)` in Q6:** Whether the 3 cancel-penalty branches (`2/3/4` turns) in vanilla switch on the *quest's* difficulty tier (Easy/Average/Hard) or the *AI/player* difficulty setting is outside the 2-byte immediate patches (moot under W3CP where all three are `1`) `[P]`.

#### Q7 — Site incomes & mapping (F-18, `wl3-sites-income`) and production-time / 3×5 reward table (F-20, `wl3-production-time`) (`[P][R][C]`, high confidence)
- **F-18 (`wl3-sites-income`) site record layout and mapping (`[P]`, high confidence):**
  - **`.SIT` record layout (46 bytes = `0x2e` bytes per record):**
    - The game reads `.SIT` files one `46`-byte record at a time `[P]`.
    - Offset `+0x10` (`16`): NUL-terminated ASCII site type/identifier string `[P]`.
    - Offset `+0x1c` (`28`): signed 16-bit (`i16`) site income / stat modifier value `[P]`.
  - **W3CP `.SIT` file-read interceptor (`wl3-code-patch.asi`):**
    - On every `46`-byte read from a `.SIT` file, W3CP looks up the NUL-terminated string at offset `+0x10` in a 4-entry FNV-1a hash map and, if matched, overwrites the `i16` value at offset `+0x1c` in memory `[P]`:
      - `"goldmine"` → **`50`** (gold/turn) `[P][R]`.
      - `"field"` → **`30`** (gold/turn) `[P][R]`.
      - `"trove"` → **`20`** (gold/turn) `[P][R]`.
      - `"stable"` → **`4`** (`+4` movement points bonus) `[P][R]`.
    - Any `.SIT` record whose `+0x10` identifier is not one of those four keys keeps its unmodified `i16` value at `+0x1c` from disk `[P]`.
  - **Port gold income (`+2` → `+10` gold/turn, `[P]`):**
    - Ports are **not** `.SIT` records; their gold contribution is hardcoded in two places in `Darklord.exe` (the income summary UI and the per-turn side treasury collection loop) `[P]`.
    - In both places, vanilla adds immediate `2` (`+2` gold/turn per owned port) and W3CP patches the immediate to `10` (`+10` gold/turn per owned port) `[P]`.
    - When `wl3-sites-income` is active, the ASI also updates `SAGETEXT.TEX` entry `(381, 0)` in memory to show the `+10` gold Port bonus `[P]`.
  - **Vanilla site incomes:** Vanilla Port income is proven by the patch's old-bytes to be **`+2` gold/turn** `[P]`. Vanilla incomes/bonuses for `"goldmine"`, `"field"`, `"trove"`, and `"stable"` are not hardcoded in `Darklord.exe` — they are simply the unpatched `i16` values stored at offset `+0x1c` of each `46`-byte record in the user's `.SIT` files on disk `[P]`.
- **F-20 (`wl3-production-time`, default OFF) `+1` production turn vs `2`-turn minimum (`[P][R]`, high confidence):**
  - They are **two separate, additive mechanisms** `[P]`:
    1. **`.ARM` file-read interceptor (`+1` base build turn on load):** When `wl3-production-time` is enabled, `wl3-code-patch.asi` intercepts every `252`-byte (`0xfc`-byte) `.ARM` unit file read and increments the unsigned byte at offset **`+0x9d`** by **`+1`** `[P]`. (This also proves `.ARM` byte `@0x9d` is the unit's base production time in turns `[P]`.)
    2. **Minimum production-time clamp in code (`1` → `2` turns):** Separately, `wl3-code-patch.bin` patches the city production-time floor check in code from `max(turns, 1)` to `max(turns, 2)`, so temple or trait reductions (such as the `Disciplined` `-1` production-turn trait) can never reduce a unit's build time below `2` turns `[P][R]`.
- **F-20 (`wl3-production-time`) 3×5 reward production-point budget table (`[P][R]`, high confidence):**
  - Random army rewards (starting armies, allies, mercenaries) select units by consulting a 3-row table indexed by the **5 relative-tier settings (`VeryLow`, `Low`, `Average`, `High`, `VeryHigh`)** across the **3 reward categories** (`README.txt`: *"starting army, mercs and allies tables"*) `[P][R]`.
  - **Exact binary layout (`48` bytes = 3 rows × 8 `u16` words per row, 16-byte row stride):**
    Each row has **5 active `u16` columns** (columns `0..4`, indexing the 5 `.rul` relative tiers `VeryLow=0, Low=1, Average=2, High=3, VeryHigh=4`) followed by **3 zero `u16` padding words** (`0, 0, 0`) to align each row to 16 bytes (`8 × u16`) `[P]`:
    - **Row 0:** Vanilla `3, 4, 5, 6, 7, 0, 0, 0` → W3CP `2, 3, 4, 5, 6, 0, 0, 0` `[P]`.
    - **Row 1:** Vanilla `8, 10, 12, 14, 16, 0, 0, 0` → W3CP `6, 7, 8, 10, 12, 0, 0, 0` `[P]`.
    - **Row 2:** Vanilla `12, 14, 16, 20, 24, 0, 0, 0` → W3CP `12, 14, 16, 20, 24, 0, 0, 0` (unchanged) `[P]`.
- **What remains `(?)` in Q7:** Which of the 3 rows (`Row 0`, `Row 1`, `Row 2`) maps to which of the 3 reward categories (*starting armies*, *allies*, *mercenaries*) and the exact formula in unpatched `Darklord.exe` that consumes a row's `u16` value remain `(?)` (outside the 48-byte data patch) `[P]`.

---

### Bonus format resolutions from W3CP (`[P]`, high confidence)
Disassembling `wl3-city`, `wl3-hp`, `wl3-sites-income`, `wl3-production-time`, and `wl3-print-conquered-city`
resolves several open field labels in §"M1 record spec (S-M1-02 / S-M1-02b)" as a direct byproduct `[P]`:
1. **`.ARM` (252 B) 6 copied unit stat bytes at `@0x9a..0x9f` (`wl3-city` & `wl3-production-time`):**
   When a city produces an army, `Darklord.exe` copies the 6 bytes `@0x9a..0x9f` into the live army's 6 stat
   bytes `[0..5]` (and zeroes byte `[6]`; byte `@0x99` is **not** copied into `stat[0..5]`, so `@0x99`'s exact role is `(?)`, superseding S-M1-02b's correlation guess of `@0x99` as move points):
   - `@0x9a` → `stat[0]`: **strength** (`1..9`) `[P]`.
   - `@0x9b` → `stat[1]`: **movement points** (`13..50`; Castle/Fortress `city_level >= 2` adds `+4` to `stat[1]`) — **supersedes S-M1-02b's correlation guesses (`@0x99` as move points and `@0x9b` as hits)** `[P]`.
   - `@0x9c` → `stat[2]`: **hits (HP)** (`1..4` in vanilla; Fortress `city_level >= 3` adds `+1` to `stat[2]`, capped at `4` in vanilla and `7` in W3CP `wl3-hp`) — **supersedes S-M1-02b's `@0x9b` as hits and `@0x9c` as `?` view/sight-range candidate** (see `docs/BACKLOG.md` `12h-fix` for updating `src/core/combat.h` `REALMRUN_COMBAT_ARM_HITS_IDX`) `[P]`.
   - `@0x9d` → `stat[3]`: **base production time in turns** (`1..5` in vanilla; incremented by `+1` on `.ARM` file load by `wl3-production-time`) — **supersedes S-M1-02b's `?` cost/build tier label** `[P]`.
   - `@0x9e` → `stat[4]`: copied into `stat[4]` (`[P]`); exact meaning (upkeep / gold-per-turn candidate, range `1..16`) remains `(?)` (not modified by W3CP).
   - `@0x9f` → `stat[5]`: copied into `stat[5]` (`[P]`); exact meaning (combat/view stat candidate, range `1..6`) remains `(?)` (not modified by W3CP).
2. **`.HER` (1380 B) hero base hits at `@0xde` (`wl3-hp`):**
   Offset `@0xde` (`222`) in a `1380`-byte `.HER` file is `u8 base_hits` (`1..3` in vanilla; transformed on
   load by `wl3-hp` to `min(2 * base_hits + 1, 7)`) `[P]`.
3. **`.SIT` (46 B per record) site template fields (`wl3-sites-income`):**
   Each record in `SITES.SIT` is `46` (`0x2e`) bytes, with a NUL-terminated ASCII site type identifier at
   `+0x10` (`"goldmine"`, `"field"`, `"trove"`, `"stable"`, etc.) and a signed 16-bit (`i16`) income/bonus
   value at `+0x1c` `[P]`.
4. **In-memory City record (`222` = `0xde` bytes per city, `wl3-city` & `wl3-print-conquered-city`):**
   - `+0xa4`: `u8 city_level` (`0` = Ruin, `1` = Citadel, `2` = Castle, `3` = Fortress) `[P]`.
   - `+0xa5`: `u8 city_owner` (`0..7` for sides 1–8; `>= 8` for neutral/unowned) `[P]`.
   - `+0xa6`: `i8 cit_set_index` (indexes the loaded `.CIT` 4×20-byte tier-name table) `[P]`.
   - `+0xa7`: `u8 base_income` (city base gold per turn before level scaling) `[P]`.

---

### Per-row resolution of all `(?)` in F-01..F-20 (`[P]`, high confidence)

| ID | Group (`wl3-*`) | Resolution of all S-M5-W3CP `(?)` items from the patch (`[P]`) | Residual `(?)` |
|---|---|---|---|
| **F-01** | `diplomacy-bugs` | All 6 term directions (direct treachery `+10 * count`, 3rd-party treachery `+10/+5/+1 * count`, bribery `-floor(bribe/50)` or `/13`, razing `+5` allied / `+20` non-allied, stronger heroes `+5 * (heroes[subject] - heroes[observer])` & armies `+5 * floor((armies[subject] - armies[observer]) / 5)`, permanent bias `i8`) and full 8×8 table loop `0..7` resolved — see **Q1** `[P][R]`. | Vanilla `/50` vs `/13` bribery condition & starting ire in unpatched exe `(?)`. |
| **F-02** | `diplomacy-bugs` | Bribery-to-permanent-bias uses cumulative `u16` gold `bribe[subject][observer]` divided by `1000`; tracks already-applied steps in the high byte of `bias_word[observer][subject]` (bitwise-inverted `~steps` when low byte `< 0`) and subtracts the step delta from the low signed byte — see **Q1** `[P]`. | None. |
| **F-03** | `diplomacy-mod` | Ire band 0 threshold changed from `< 5` to `< 1`; row colour overridden by `i8(bias_word[listed][viewer] & 0xFF)`: `> 0` keeps ire colour (`0x44..0x4c`), `== 0` sets `0x2b` (blue, peace-eligible), `< 0` sets `0x3b` (green, alliance-eligible); loop back-edge adjusted by `-7` bytes to reinitialize band `0` and default colour `0x4c` on each row — see **Q2** `[P]`. | None. |
| **F-04** | `acid-lightning-bugs` | 4 hooks in `.bin`/`.asi`: (1–2) on both Acid-kill exits, advances the unit loop counter and jumps to the Lightning phase instead of exiting the special-effect loop early; (3) after the Lightning phase, checks if either the Acid-kill or Lightning-kill stack flag byte is non-zero, jumping to post-kill cleanup if so or restoring the normal post-loop load if not; (4) computes `effective_chance = attacker_lightning_chance - target_lightning_warding_count * BaseLightningChance` (reading `BaseLightningChance` from the loaded `[COMBAT]` rules struct and `target_lightning_warding_count` from the target unit's combat slot) and skips Lightning iff `roll > effective_chance` `[P]`. | None. |
| **F-05** | `spell-weighing-bug` | 1 hook at the entry of the AI effect-weighting function: if `u16` effect type ID at `+0` of the effect struct pointer (second stack argument) is `0`, immediately returns `0` to the caller — see **Q4** `[P]`. | None. |
| **F-06** | `spells` | 0-based level thresholds changed from `5, 8` (levels 6, 9) to `2, 7` (levels 3, 8); active-effect level-up rescaling fixed to `floor(old_val * M(new_lvl) / M(old_lvl))`; Hits-increase effects (`18`, `54`) amplify once at level 8 (`M ∈ {1, 2}`); Summoning spells never amplify (`M = 1` always) — see **Q3** `[P]`. | None. |
| **F-07** | `ai-skills` | Move upgrade multipliers `15/10/5` (`<15/<19/≥19`) → `7/4/2` (`<20/<30/≥30`); Warding upgrade multipliers `6/5/3` → flat `5`; caster spell weight multiplier `20 → 10`; randomness `trunc(w * (1d40 + 80) / 100)` (`81..120%`, min `1`) → `max(0, w + (1d21 - 11))` (`-10..+10` additive) — see **Q4** `[P]`. | None. |
| **F-08** | `print-conquered-city` | 1 hook: looks up the conquered city's `u8 city_level` (`1..3` at `+0xa4`) and `i8 cit_set_index` (`+0xa6`), resolves the 20-byte tier name (`Citadel`/`Castle`/`Fortress`) at `(cit_set_index * 4 + city_level) * 20` in the loaded `.CIT` table, and formats the conquered-city banner with `<TierName>(<level>)` `[P]`. *(Note: realmrun's `12g` in `src/ui/victory_view.{c,h}` intentionally uses realmrun-own neutral `"City level: N"` text without `.CIT` or `SAGETEXT.TEX` strings per LEGAL §3/§4.)* | None. |
| **F-09** | `low-space-bug` | Replaces the 32-bit signed multiplication `SectorsPerCluster * BytesPerSector * NumberOfFreeClusters` with constant `2,147,483,647` bytes (`0x7fffffff` ≈ 2 GiB) `[P]`. | None. |
| **F-10** | `version` | Overwrites the 5-byte `1.02` version string literal with the 6-byte `1.q10` patch version string `[P]`. | None. |
| **F-11** | `hp` | 3 mechanisms: (1) 6 `stor` sites raise the runtime unit/hero hits clamp from `4` to `7` (representing `7` bonus/upgrade hits or `0..7` 1-based/0-based internal cap = `8` max displayed hits); (2) the 7th `stor` site changes the hero level-up Hits-upgrade cap check in bits 5..7 from `4 << 5` (`0x80`) to `7 << 5` (`0xe0`); (3) `.HER` file-read hook in `.asi` transforms initial hero hits `u8 @ +0xde` via `min(2 * hp + 1, 7)` (`1→3, 2→5, 3→7`) `[P]`. | None. |
| **F-12** | `neutrals` | Replaces the 4-entry `u16` strong-neutrals summed base strength target table `0, 2, 4, 6` with `0, 3, 6, 10` `[P]`. | None. |
| **F-13** | `city` | City gold income `floor((base_income * city_level) / 2)` (`>> 1`, `0` if ruin `city_level == 0` in turn collection; UI preview substitutes `level = 2` when `level == 0` to show `1×` base income); army production in a city adds `+4` movement (`stat[1]`) if `city_level >= 2` and `+1` hit (`stat[2]`) if `city_level >= 3` — see **Q5** `[P]`. | None. |
| **F-14** | `upkeep` | Applied per side after summing unit upkeeps: `total_upkeep[s] = base_upkeep[s] + ((base_upkeep[s] * cities_owned[s]) >> 4)`; also removes per-unit minimum-4 upkeep clamp on flag `0x08` — see **Q5** `[P]`. | None. |
| **F-15** | `quest-penalty` | Per-side cooldown `quest_cooldown[active_side] = 1` set as soon as quest offers (`> 0`) are generated; cancel penalty constants `2, 3, 4` replaced by `1, 1, 1`; `SAGETEXT.TEX` `(40, 1)` updated to the daily quest-limit message and `(41, 4..9)` updated to report a 1-turn penalty — see **Q6** `[P]`. | None. |
| **F-16** | `quest-communism` | Overwrites `quest.hero_id` (`+2`) with the arriving/surviving hero ID on quest completion or when the previous quest-holding hero dies — see **Q6** `[P]`. | None. |
| **F-17** | `quests` | 4 `stor` sites change the `(M, K)` arguments pushed to the `NdM + K` dice roller (`N = 1` in all 4): gold quest rewards `1d400+200 → 1d100+100` (`201..600 → 101..200`) and `1d600+600 → 1d200+300` (`601..1200 → 301..500`, from the patch bytes `[P]`; the `version.md` changelog `[R]` says `1d300+200`, which the shipped bytes do not implement; realmrun follows `[P]`); hunt quest target strength `1d20+20 → 1d6+11` (`21..40 → 12..17`) and `1d10+10 → 1d5+5` (`11..20 → 6..10`) `[P][R]`. | Which of the 2 gold / 2 hunt sites maps to which quest difficulty tier (`(?)` in unpatched exe). |
| **F-18** | `sites-income` | `.SIT` file hook overwrites `i16 @ +0x1c` based on identifier `@ +0x10` (`"goldmine"→50`, `"field"→30`, `"trove"→20`, `"stable"→4`); 2 `stor` sites raise Port gold `2 → 10` in UI and turn collection; `SAGETEXT.TEX` `(381, 0)` updated to show the `+10` gold Port bonus — see **Q7** `[P]`. | None. |
| **F-19** | `map-view` | Sets the initial `u16` value of `[SEARCHING] RuinSageMapSize` in memory to `4` (`VeryHigh` on the `0..4` scale `VeryLow..VeryHigh`) and patches the `.rul` parser so it always stores `4` (`VeryHigh`) regardless of the `.rul` file's setting (confirming it is a no-op when `Frontier.rul` is loaded, since `Frontier.rul` already specifies `VeryHigh`) `[P]`. | Exact tile radius for tier `4` (`VeryHigh`) in unpatched exe `(?)`. |
| **F-20** | `production-time` | Default **off** in `.cfg`. (1) `.ARM` file hook increments `u8 build_turns @ +0x9d` by `+1` on load (unconditional `inc`, no upper clamp); (2) code `stor` raises city build-time floor clamp from `1` to `2` turns; (3) data `stor` updates rows 0 and 1 of the 3×8 `u16` (5 active tier columns `VeryLow..VeryHigh` + 3 zero padding words) reward table (`3,4,5,6,7 → 2,3,4,5,6`; `8,10,12,14,16 → 6,7,8,10,12`; row 2 `12,14,16,20,24` unchanged) — see **Q7** `[P]`. | Row-to-pool assignment & consumer formula in unpatched exe `(?)`. |
| **(20th)** | `""` (unnamed, always on) | Hooks the game's file-reading wrapper, which calls `ReadFile` and dispatches `.ARM`, `.HER`, and `.SIT` buffers to the registered in-memory record patchers when `wl3-production-time`, `wl3-hp`, or `wl3-sites-income` is active `[P]`. | None. |

---

### Implementation slices & L1 test assertions (for `docs/BACKLOG.md` items 12b–12k)

Every not-yet-done or follow-up `12x` backlog item now has a concrete, self-contained specification from `[P]`.
Below are the implementation slices matching `docs/BACKLOG.md` item 12 and the exact L1 unit-test assertions each
slice must satisfy:

1. **Slice `12b` — Diplomacy bug fixes (`F-01` + `F-02`, `wl3-diplomacy-bugs`, in `src/core/diplomacy.{c,h}` + `tests/test_diplomacy.c`):**
   - *Scope:* Wire the existing `const realmrun_codepatch *cfg` parameter to flip all 6 disposition term directions when computing `ire[observer][subject]` (using the existing `realmrun_diplo_term_*` weights from `technical.md` `[R]`, plus weighting third-party treachery by `observer`'s relation `relation[observer][other]` and subtracting the immediate bribery term), add cumulative `floor(bribe[subject][observer] / 1000)` permanent-bias reduction (`F-02`), and recompute the full 8×8 disposition table on every diplomatic update.
   - *L1 test assertions:*
     - **Gate:** `cfg == NULL`, `codepatch_fixes == off`, or `codepatch.diplomacy-bugs == off` preserves exact vanilla inverted indexing `(observer, subject)` and leaves permanent bias untouched by bribery.
     - **Direct treachery (`+10 * count`):** When side `A` betrays side `B` (`treachery[A][B] == 1`), `ire[B][A]` increases by `+10`, while `ire[A][B]` does **not** increase from `A`'s own treachery.
     - **Third-party treachery (`+10` allied / `+5` peace / `+1` war):** When side `A` betrays side `C` (`C != A, C != B`), `ire[B][A]` increases by `+10 * count` if `B` is allied with `C`, `+5 * count` if at peace, or `+1 * count` if at war, while `ire[A][B]` does **not** increase.
     - **Immediate bribery (`-floor(bribe / 50)` or `/ 13`):** When side `A` bribes side `B` by `N` gold (`bribe[A][B] = N`), `ire[B][A]` decreases by `floor(N / 50)` (or `floor(N / 13)` when the greedy condition holds), while `ire[A][B]` is unchanged.
     - **City razing (`+5` allied / `+20` non-allied):** When side `A` razes `k` cities belonging to side `B`, `ire[B][A]` increases by `5 * k` if allied or `20 * k` otherwise, while `ire[A][B]` is unchanged.
     - **Stronger heroes (`+5` per extra hero) & armies (`+5` per full 5 extra armies):** When `heroes[A] > heroes[B]`, `ire[B][A]` adds `5 * (heroes[A] - heroes[B])`; when `armies[A] > armies[B]`, `ire[B][A]` adds `5 * floor((armies[A] - armies[B]) / 5)` (e.g. `heroes[A] - heroes[B] = 2` and `armies[A] - armies[B] = 13` → `5*2 + 5*floor(13/5) = 10 + 10 = +20` ire).
     - **Permanent bias (`+perm_bias[B][A]`):** `ire[B][A]` adds the signed 8-bit `perm_bias[B][A]` (`B`'s bias toward `A`), not `perm_bias[A][B]`.
     - **Bribery-to-permanent-bias (`F-02`):** Cumulative bribes `bribe[A][B] = 999` → `perm_bias[B][A]` unchanged (`delta = 0`); `bribe[A][B] = 1000` → `perm_bias[B][A]` decreases by `1`; a subsequent bribe of `+1500` (total `2500`, `floor(2500/1000) = 2`) → `perm_bias[B][A]` decreases by only the incremental `1` (total `-2` from initial bias, idempotent across repeated recomputations without double-counting). Works correctly across positive, zero, and negative `perm_bias[B][A]` values (high byte encoded as `~steps` when low byte `< 0`).
     - **Full 8×8 recomputation:** Triggering a disposition update recomputes `ire[X][Y]` for all ordered pairs `(X, Y)` in `0..7 × 0..7` (whereas vanilla only updated the single passed-in side).

2. **Slice `12c-colours` — Diplomatic Report ire band & peace/alliance eligibility colours (`F-03`, `wl3-diplomacy-mod`, in `src/ui/diplo_report.{c,h}` + `tests/test_diplo_report.c`):**
   - *Scope:* Extend `realmrun_diplo_report_eligibility` in `src/ui/diplo_report.{c,h}` (building on the already-landed band 0 `< 1` threshold) to apply the `perm_bias[listed][viewer]` eligibility/colour override (`> 0` ire band colour, `== 0` peace-eligible blue `0x2b`, `< 0` alliance-eligible green `0x3b`).
   - *L1 test assertions:*
     - **Ire band mapping:** `ire = 0` → band `0` (base colour `0x4c`); `ire = 1` and `ire = 4` → band `1` (base colour `0x4b` under W3CP, vs band `0` under vanilla); `ire = 9, 10, 14, 15, 19, 20, 29, 30, 39, 40, 59, 60, 89, 90` map to bands `1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8` (base colours `0x4b..0x44`).
     - **Peace/alliance colour override:** Given any ire value (even `ire = 95`, band `8`):
       - If `perm_bias[listed][viewer] == 1` (`> 0`), row eligibility is `NONE` and final colour is the ire-band colour (`0x44` for band `8`).
       - If `perm_bias[listed][viewer] == 0`, row eligibility is `PEACE` and final colour is `0x2b` (blue).
       - If `perm_bias[listed][viewer] == -1` (`< 0`), row eligibility is `ALLIANCE` and final colour is `0x3b` (green).
     - **Direction & gate:** Lookup reads `perm_bias[listed_side][viewer_side]` (not `perm_bias[viewer_side][listed_side]`); when `F-03` is disabled (`NULL`, master off, or `diplomacy-mod` off), no eligibility override is applied.
     - **End-to-end with F-02:** A side starting with `perm_bias[B][A] = 1` (ire-coloured) that receives `1000` gold of bribery from `A` drops to `perm_bias[B][A] = 0` (turns blue `0x2b`); after `2000` cumulative gold it drops to `perm_bias[B][A] = -1` (turns green `0x3b`).

3. **Slice `12d-F05` — Combat Acid + Lightning & Warding (`F-04`) + AI null-effect weight (`F-05`, `wl3-spell-weighing-bug`):**
   - *Scope:* Verify existing `F-04` (`src/core/combat_effects.{c,h}`) against `[P]` and add `F-05` (`effect_type == 0 => weight 0`).
   - *L1 test assertions:*
     - **F-04:** When an army with both Acid and Lightning triggers Acid and kills an opposing unit, the pre-combat loop still advances to the Lightning phase rather than jumping straight to post-kill cleanup; target unit's Lightning Warding count `w` reduces the attacker's Lightning trigger threshold by `w * BaseLightningChance` (`effective_chance = attacker_chance - w * BaseLightningChance`), and Lightning triggers iff `roll <= effective_chance`.
     - **F-05 (`make_null_effect_weigh_0`):** With `F-05` enabled, an item or spell effect slot with `effect_type == 0` returns weight `0` immediately; with `F-05` disabled, it returns the vanilla non-zero fallback weight.

4. **Slice `12e` — Spell amplification (`F-06`, `wl3-spells`):**
   - *Scope:* Implement `M(lvl_0based, effect_type)` and active-effect level-up rescaling `floor(old_val * M(new_lvl) / M(old_lvl))` behind `REALMRUN_CODEPATCH_F06`.
   - *L1 test assertions:*
     - Multiplier helper `M(lvl_0based, effect_type)`:
       - Normal amplifiable effect (`effect_type` not in `{18, 54}` and not summoning): `M = 1` for `lvl ∈ {0, 1}` (displayed 1–2), `M = 2` for `lvl ∈ {2..6}` (displayed 3–7), `M = 3` for `lvl ∈ {7..9}` (displayed 8–10).
       - Hits-increase effect (`effect_type ∈ {18, 54}`): `M = 1` for `lvl ∈ {0..6}` (displayed 1–7), `M = 2` for `lvl ∈ {7..9}` (displayed 8–10).
       - Summoning spell: `M = 1` for all `lvl ∈ {0..9}` (displayed 1–10), both for dice-rolled and fixed summon counts.
     - Active-effect rescaling on level-up from `old_lvl` to `new_lvl`: `new_val = floor((old_val * M(new_lvl)) / M(old_lvl))` (e.g. normal effect with `old_val = 4` at level 3 (`lvl=2, M=2`) levelling to level 8 (`lvl=7, M=3`) → `floor(4 * 3 / 2) = 6`; multi-level jump from level 1 (`lvl=0, M=1`) to level 8 (`lvl=7, M=3`) → `floor(2 * 3 / 1) = 6`; Hits-increase effect `effect_type = 18` with `old_val = 1` at level 1 (`M=1`) levelling to level 3 (`M=1`) stays `1`, and at level 8 (`M=2`) becomes `2`).

5. **Slice `12f` — AI skill/spell weights & randomness (`F-07`, `wl3-ai-skills`):**
   - *Scope:* Implement Move, Warding, and caster spell upgrade weight multipliers and the additive `1d21 - 11` randomness step behind `REALMRUN_CODEPATCH_F07`.
   - *L1 test assertions:*
     - Movement upgrade weight: for `base_weight = 10`, `move = 19` → `10 * 7 = 70`; `move = 20` and `29` → `10 * 4 = 40`; `move = 30` → `10 * 2 = 20` (vs vanilla `150 / 100 / 50` at `<15 / <19 / >=19`).
     - Warding upgrade weight: for `base_weight = 10`, returns `10 * 5 = 50` at all current warding tiers (vs vanilla `60 / 50 / 30`).
     - Caster spell upgrade multiplier: uses `10` (vs vanilla `20`).
     - Randomness step: given deterministic roll `r ∈ 1..21` (`offset = r - 11 ∈ -10..+10`), `final_weight = max(0, weight + offset)` (e.g. `weight = 5, r = 1` (`offset = -10`) → `0`; `weight = 25, r = 21` (`offset = +10`) → `35`), vs vanilla `max(1, trunc(weight * (roll_1_to_40 + 80) / 100))`.

6. **Follow-up slices `12g–12k` — Verification & exact rounding/hook alignment (`F-08..F-20`):**
   - *Scope:* Align existing `12g..12k` modules with the exact `[P]` shift-rounding, `.ARM` stat-byte indices, quest dice, and file-hook rules where previously marked `(?)` or superseded.
   - *L1 test assertions:*
     - **F-08 (`12g`, `wl3-print-conquered-city`):** In `[P]`, the hook looks up `u8 city_level` (`1..3` at `+0xa4`) and `i8 cit_set_index` (`+0xa6`) to format `<TierName>(<level>)`; in realmrun (`src/ui/victory_view.{c,h}`, already `DONE`), conquering a city with `city_level = 2` appends the realmrun-own neutral `"City level: 2"` line when F-08 is enabled (and `"City level: unknown"` for `0` or `> 3`) and omits it when disabled, avoiding `.CIT` / `SAGETEXT.TEX` strings per LEGAL §3/§4.
     - **F-11 (`12h` / `12h-fix`, `wl3-hp`):** `.HER` load transforms `base_hits` at `+0xde` via `min(2 * hp + 1, 7)` (`1→3, 2→5, 3→7, 4→7`); runtime unit/hero bonus/total hits clamp is `7` instead of `4`; `src/core/combat.h` `REALMRUN_COMBAT_ARM_HITS_IDX` is updated from `2` (`@0x9b` move points) to `3` (`@0x9c` hits) per `[P]`.
     - **F-12 (`12h`, `wl3-neutrals`):** Strong-neutrals summed base strength target table is `[0, 3, 6, 10]` (vs vanilla `[0, 2, 4, 6]`).
     - **F-13 (`12i-fix`, `wl3-city`):** Per-turn city gold income for `city_level ∈ {1, 2, 3}` is `(base_income * city_level) >> 1` (replace provisional half-up helper with `>> 1`: `base_income = 15` → level 1 `7`, level 2 `15`, level 3 `22`; level 0 ruin → `0` in turn collection, `15` in UI preview); produced armies get `+4` move (`stat[1]`) at `city_level >= 2` and `+1` hit (`stat[2]`) at `city_level >= 3`.
     - **F-14 (`12i-fix`, `wl3-upkeep`):** Side `s` with summed unit upkeep `base_upkeep` and `cities_owned` cities pays `base_upkeep + ((base_upkeep * cities_owned) >> 4)` (replace provisional half-up helper with `>> 4`: `base_upkeep = 10, cities_owned = 5` → `13`; `base_upkeep = 15, cities_owned = 1` → `15`).
     - **F-15 (`12j`, `wl3-quest-penalty`):** Generating quest offers (`count > 0`) for `side` immediately sets `quest_cooldown[side] = 1`, blocking any hero of `side` from generating/taking another quest that turn; cancelling a quest of any difficulty (Easy/Average/Hard) sets `quest_cooldown[side] = 1` (vs vanilla `2/3/4`).
     - **F-16 (`12j`, `wl3-quest-communism`):** A quest taken by Hero `A` of `side` can be completed by Hero `B` of the same `side` (updating `quest.hero_id = B` at `+2`), and if Hero `A` dies while Hero `B` is alive, the quest is reassigned to `B` instead of failing.
     - **F-17 (`12j` / `12j-fix`, `wl3-quests`):** Gold quest dice are `1d100+100` (`101..200`) and `1d200+300` (`301..500`, updating `src/core/quest.c` from `version.md`'s `1d300+200` to the patch bytes' `1d200+300` `[P]`); hunt quest strength dice are `1d6+11` (`12..17`) and `1d5+5` (`6..10`).
     - **F-18 (`12i-fix`, `wl3-sites-income`):** Loading a 46-byte `.SIT` record with identifier `@ +0x10` in `{"goldmine", "field", "trove", "stable"}` overrides `i16 @ +0x1c` to `50, 30, 20, 4` respectively (leaving other `.SIT` identifiers untouched); each owned Port adds `+10` gold/turn (vs vanilla `+2`).
     - **F-19 (`12k`, `wl3-map-view`):** Forces `RuinSageMapSize` tier index to `4` (`VeryHigh` on the `0..4` scale) regardless of whether `Default.rul` (`Average`) or `Frontier.rul` (`VeryHigh`) was loaded.
     - **F-20 (`12k-fix`, `wl3-production-time`, default OFF):** When enabled: (a) loading a 252-byte `.ARM` record increments `u8 build_turns @ +0x9d` by `+1` unconditionally (no upper clamp); (b) effective city production time after modifiers is clamped to `>= 2` turns (`max(turns, 2)`); (c) the 3×8 `u16` reward table uses active columns `0..4` (`VeryLow..VeryHigh`) `[2,3,4,5,6]`, `[6,7,8,10,12]`, `[12,14,16,20,24]` (with columns `5..7` zero padding). When disabled (default): none of (a), (b), (c) apply.

## Original AI behaviour spec (S-M6-02)

Clean-room black-box specification of original computer-player behaviour across the three AI difficulty levels
from §"New-game per-side setup" (`Knight` = level 1, `Lord` = level 2, `Warlord` = level 3; `Sagetext.tex` keys
`[COMP1]`..`[COMP3]`). No executable or DLL was decompiled or disassembled (`LEGAL.md` §4; §6 Q1 OPEN). No
verbatim multi-word original strings, format strings, string tables, literal `.rul` balance values, or internal
symbol names are reproduced (`LEGAL.md` §3/§5). All statements are paraphrased facts with source evidence and
confidence (`High` = directly observed across multiple sources or Wine runs; `Medium` = single source or
small-sample Wine observation; `Low` / `(?)` = inferred, confounded in live play, or unmeasured internal
formula). Every unproven internal threshold, weight, or formula is marked `(?)`.

### Sources and methodology

1. **Rules files (`Default.rul` / `Frontier.rul`, §"Rules semantics (S-M5-01)"):** AI-consumed keys across the 8
   sections actually present in `Default.rul` and `Frontier.rul` (`[HEROES]`, `[ALLIES]`, `[QUESTS]`,
   `[BUILDING]`, `[ARMYSETS]`, `[COMBAT]`, `[SEARCHING]`, `[MERCENARIES]`; 72 keys total per §"M1 implementation
   spec (S-M1-01)"). Per §"Rules semantics (S-M5-01)", no literal `.rul` balance numbers are reproduced here, and
   city base income, army upkeep, and city-vectoring limits are code constants outside `.rul`.
2. **Shipped documentation (paraphrased):** `Manual.pdf` (setup options, computer levels, strength enhancements,
   diplomacy rules, hidden-map AI scouting rules, and AI stack/targeting notes) and
   `Editors/Game Editor Instructions.txt` (per-side AI level and strength-enhancement settings in scenarios and
   campaigns).
3. **String inventories (key names, counts, and own-words paraphrases only):** `Sagetext.tex`, `edtext.tex`, and
   `Darklord.exe` ASCII string scan (`strings`/`grep`, no disassembly) for AI turn-phase, stack-task, and
   stack-role table counts and diplomacy message keys (`LEGAL.md` §3/§5).
4. **Warlords III Code Patch (`W3CP` 1.q10.3) documentation (`README.txt`, `technical.md`, `version.md`):**
   already-summarised notes in §"Warlords III Code Patch fix spec (S-M5-W3CP)" (`F-01`..`F-03` diplomacy
   disposition/alliance rules, `F-05` AI spell effect-slot weight sum, `F-07` AI hero level-up skill/spell
   weights, `F-14` army upkeep, `F-15` AI quest cooldown immunity, `F-20` production time).
5. **Black-box Wine runs (`Darklord.exe` in the owner Frontier install under `Xvfb`):**
   - **Run 1 (all-AI 2-side 40×50 scenario, 14 cities total):** `Side 1` = `Knight` (level 1; 3 starting cities,
     `300 gp`), `Side 8` = `Warlord` (level 3; 2 starting cities, `224 gp`), 9 neutral cities; observed with map
     animations enabled through full victory at Turn 14.
   - **Runs 2–4 (controlled 3-level comparison on an 8-side scenario, 49 cities total = 27 starting owned + 22
     neutral):** `Side 2` = human pass-only observer (3 starting cities, all stacks placed on defend, ending
     turns immediately via `Ctrl+E`), while the other **7 active sides** (`Sides 1, 3, 4, 5, 6, 7, 8`, holding
     `5, 4, 5, 3, 2, 2, 3` = 24 starting cities) were set uniformly to **`Knight` (level 1)** (Pass A),
     **`Lord` (level 2)** (Pass B), or **`Warlord` (level 3)** (Pass C), with the per-side observation checkbox
     unchecked on computer sides (`Ctrl+O` side-control dialog) and full report snapshots (`Shift+C` city,
     `Shift+A` army, `Shift+G` gold, `Shift+M` mana, `Shift+S` spells, `Shift+D` diplomatic, `Shift+E` events
     history) recorded at Turn 1 and Turn 4.

Input SHA-256 manifest: `gamedata/rea/S-M6-02-input-hashes.sha256.txt` (gitignored, outside the worktree, 25
entries; SHA-256 of the manifest file: `54c0b7b7d72d979f68db3551c0d6adcc68295246f7df311da95ad3fd8e2bd899`).

### Per-level comparative summary (black-box Wine measurements)

| Dimension | `Knight` (level 1) | `Lord` (level 2) | `Warlord` (level 3) | Evidence & confidence |
|---|---|---|---|---|
| Setup icon & cycle order | Dagger / short-sword icon; follows `Human` in click cycle | Broadsword icon; follows `Knight` (level 1) in click cycle | Flail / mace icon; follows `Lord` (level 2) and precedes unused (`Off`) / `Human` | §New-game per-side setup, Wine Runs 1–4 (`High`) |
| 8-side run (7 AI sides, 24 start cities, 22 neutrals): total AI cities at Turn 4 | **33 cities** (`5, 5, 7, 4, 4, 4, 4` across Sides `1,3,4,5,6,7,8`; **+9 net neutrals** taken, 13 neutrals left) | **32 cities** (`8, 4, 5, 3, 3, 4, 5` across Sides `1,3,4,5,6,7,8`; **+8 net neutrals** taken, 14 neutrals left) | **39 cities** (`9, 6, 8, 6, 3, 3, 4` across Sides `1,3,4,5,6,7,8`; **+15 net neutrals** taken, 7 neutrals left) | Wine Runs 2–4 `Shift+C` city report at Turn 1 & Turn 4 (`High`) |
| 8-side run: early expansion & neutral-city clearing | Leaves adjacent neutrals uncaptured longer (e.g. `Side 1` stayed at 5 cities through Turn 4 with 4 neutral cities adjacent) | Primary front expands rapidly (`Side 1` grew `5 → 8` cities by Turn 4), secondary sides slower | Broadest multi-stack expansion (`Side 1` `5 → 9`, `Side 4` `5 → 8`, `Side 3` `4 → 6`, `Side 5` `3 → 6` by Turn 4) | Wine Runs 2–4 minimap + city report (`High`) |
| 8-side run: active sustained spells in play at Turn 4 | **0 spells in play** (`Side 8` held `10/10` mana, `0` upkeep) | **1 sustained spell in play** (`Side 8` cast a 3-mana/turn upkeep spell, `2/10` mana left) | **1 sustained spell in play** (`Side 8` cast a 3-mana/turn upkeep spell, `2/10` mana left; `Side 4` also took a mana crystal for `+1` income) | Wine Runs 2–4 `Shift+M` mana & `Shift+S` spells reports (`High`) |
| 8-side run: AI–AI wars & alliances by Turn 4 | **2 wars** (`3↔7`, `4↔8`), **0 alliances** | **0 wars** (all 8 sides at peace), **0 alliances** | **3 disjoint 1-on-1 wars** (`1↔4`, `3↔7`, `5↔8`), **1 AI–AI alliance** (`3` allied with `8`) | Wine Runs 2–4 `Shift+D` diplomatic report (`High`) |
| 2-side all-AI run (`Knight` vs `Warlord`, 14 cities): outcome | `Side 1` (`Knight`, 3 start cities) peaked at 5 cities on Turn 3, then lost all cities by Turn 14 | — (not in Run 1) | `Side 8` (`Warlord`, 2 start cities) grew `2 → 4 → 7 → 10 → 13` cities (razing 1 on capture), eliminating `Side 1` on Turn 14 | Wine Run 1 Turns 1–14 (`High`) |
| Exact internal per-level heuristic branch differences (search depth, task weights, combat odds threshold, economic bonus if any when strength enhancement is off) | `(?)` | `(?)` | `(?)` | Unproven without decompilation (`(?)`) |

### 1. AI levels, side setup, strength enhancements & personalities

- **Three computer difficulty levels (`High`):** Each active side on the New-Game Setup screen can be set to
  `Knight` (level 1), `Lord` (level 2), or `Warlord` (level 3) (`Sagetext.tex` keys `[COMP1]`..`[COMP3]`,
  `Manual.pdf`). Returning to the Setup screen for the same scenario preserves the previous session's per-side
  control assignments (observed in Wine Runs 2–4).
- **Editor AI level settings, strength enhancements & `SIDES.DAT` storage (`High` for editor UI / `Rules<i>.ini`,
  `Low` / `(?)` for `SIDES.DAT` binary encoding):**
  - **Editor and campaign configuration (`High`):** `Editors/Game Editor Instructions.txt` and `Manual.pdf`
    document that the Scenario Editor's side-editing screen and the Campaign Editor's episode rules screen allow
    selecting human control or one of the 3 computer difficulty levels (`Knight`, `Lord`, `Warlord`; overridable
    in stand-alone scenario setup, locked in campaigns), plus a separate **6-tier per-side strength-enhancement
    scale** (`edtext.tex` and `Editors/Game Editor Instructions.txt`, ranging from no enhancement through four
    increasing bonus tiers up to two computer-only heavy-bonus tiers that grant extra starting armies/resources).
    Campaign episodes also apply per-side `Rules<i>.ini` modifiers (§"Campaign flow spec (S-M6-01a)").
  - **`SIDES.DAT` control-level field (`Low` / `(?)`):** Per §"Movement, city and side fields (S-M4-01d)" and
    §"Residual field semantics (S-M4-01e)", whole-corpus measurement of all 112 `SIDES.DAT` files proved that
    `SIDES.DAT` has **no fixed-offset control-level enum** (every byte position in the 508-B slot floats behind
    variable-length text tags), so whether/how a scenario's default human/computer control level is encoded inside
    `SIDES.DAT` vs supplied by new-game setup (§"New-game per-side setup (S-M3-02)") or campaign `Rules<i>.ini`
    remains `(?)`. Whether `Knight`/`Lord`/`Warlord` alone modifies production cost or combat rolls when strength
    enhancement is disabled is also unproven `(?)`.
- **AI personality selection (`High`):** When the main-menu toggle for automatic AI personality selection
  (`[AICHOOSES]` in `Sagetext.tex`) is enabled, each computer side automatically selects a set of personality
  traits whose point cost does not exceed the highest personality point total spent by any human player in that
  game (`Manual.pdf`). The exact trait-picking preference table is unproven `(?)`.
- **In-game side-control dialog (`Ctrl+O`) toggles (`High`):** During play, the `Ctrl+O` side-control dialog
  exposes two skull checkboxes per side: an observation toggle (whether the camera follows and animates that
  side's moves) and a human/computer control toggle (switching a side between human and computer control
  mid-game; verified in Wine Runs 1–4).

### 2. Production choices, city upgrades, raze/rebuild & vectoring

- **Immediate Turn-1 and windfall capital spending on production and city upgrades (`High`):** Computer sides
  do not hoard starting or mid-game gold when cities need development. In Wine Pass C (`Warlord`, level 3),
  `Side 1` spent its starting `300 gp` down to `~80 gp` on Turn 1 (gold report histogram); in Pass B
  (`Lord`, level 2), `Side 1` spent its treasury down to `~25 gp` by Turn 4 while expanding to 8 cities; in Run 1,
  `Side 8` (`Warlord`, level 3) gained a ruin/quest windfall reaching `3337 gp` on Turn 6 (with `+98 gp/turn` net
  income) and spent it down to `478 gp` by Turn 9 on unlocking city unit-production slots, upgrading cities
  (city level 2 and level 3 upgrade gold costs are governed by `[BUILDING]` `BuildLevel2` and `BuildLevel3` in
  `Default.rul`/`Frontier.rul`, §"Rules semantics (S-M5-01)"; any separate per-step city defence-upgrade cost or
  modifier outside those keys is a code constant `(?)`), and hiring heroes/mercenaries.
- **Continuous army production in owned cities (`High`):** Computer sides keep owned cities producing armies
  whenever gold/upkeep permits (`Shift+A` army report bar grows every turn across Runs 1–4). With W3CP `F-20`
  off (vanilla default), minimum army production time is 1 turn (`§S-M5-W3CP F-20`). The exact scoring formula
  a computer side uses to pick among up to 4 available army-production slots in a city (`CITY.DAT` `@170..205`)
  or to decide which new unit type to buy into a slot is unproven `(?)`.
- **Army vectoring toward active fronts (`Medium`):** `Darklord.exe`'s 10-entry AI turn-phase status table
  (which includes a dedicated city-vectoring phase) and `Manual.pdf` confirm that computer sides use city
  vectoring to route newly produced units toward frontline staging cities. Per §"M1 implementation spec
  (S-M1-01)" and §"Rules semantics (S-M5-01)", `[CITIES]` does **not** exist in `Default.rul` or `Frontier.rul`;
  vectoring limits (per-city destination cap and transit delay in turns) are code constants outside `.rul` `(?)`,
  and the AI's front-city selection heuristic is unproven `(?)`.
- **Capture disposition — occupy, pillage, sack, raze, and rebuild (`High`):** On capturing a city, the game
  supports four capture dispositions (occupying, pillaging, sacking, or razing; keyed in `Sagetext.tex` and
  `Darklord.exe`). Base gold costs to build a city or special site live in `[BUILDING]` `BuildCity` and
  `BuildSite` in `Default.rul`/`Frontier.rul` (§"Rules semantics (S-M5-01)", no literal values reproduced here),
  whereas pillaged/sacked city income penalties and any separate razed-city rebuild cost rules are code constants
  outside `.rul` `(?)`. In Wine Run 1 (`Knight` vs `Warlord`, 14 cities), `Side 8` (`Warlord`, level 3) occupied
  11 captured cities and **razed 1 city** (reducing total map cities on the city report from 14 to 13). Computer
  sides also evaluate rebuilding razed cities when economical (`Manual.pdf`). The exact threshold for choosing
  raze/pillage/sack over occupy is unproven `(?)`.

### 3. Expansion, stack grades, task categories & attack targeting

- **Two-tier stack intelligence — high-grade vs regular stacks (`High`):** `Manual.pdf` states that every
  hero-led computer stack runs a promoted high-grade ("A-grade") stack routine, and selected non-hero stacks are
  also promoted to high-grade routines. Computer sides strip slow armies out of fast or high-grade stacks so the
  main strike stack retains high movement points (`Manual.pdf`).
- **Task categories and stack role tags (`High`):** String inventory of `Darklord.exe` (adjacent to the **10
  sequential AI turn-phase status strings** covering task calculation, attack coordination, stack assignment,
  leftover task issuing, defender activation, loose-army grouping, hero safety checks, hero movement, idle-unit
  disbanding, and city vectoring; verbatim strings omitted per `LEGAL.md` §3/§5) enumerates two 14-entry tables:
  - **14 stack-task entries:** covering special sites, enemy/owned cities, quests, heroes, loose ground items,
    neutral cities, ruins, stack formation/grouping, fog exploration/searching, waiting, and four waypoint/city
    routing modes.
  - **14 stack-role/capability entries:** classifying stacks by attack profile (regular, fast, very fast, flying,
    or quest attack), movement/combat capability (fast, very fast, scout, siege, flyer), and operational state
    (active, leaving, neutral-hunting, searching, or newly formed).
  The exact internal priority formula mapping these 14 task categories and 14 role tags to candidate map targets
  is unproven `(?)`.
- **Per-level expansion pace (`High`):** In the controlled 8-side scenario (24 starting AI cities, 22 neutral
  cities), over the first 3 full rounds (Turns 1–4):
  - `Warlord` (level 3) sides captured **+15 net neutral cities** (reaching 39 AI cities, 7 neutrals left;
    +5.0 neutral cities/round across the 7 AI sides).
  - `Knight` (level 1) and `Lord` (level 2) sides captured **+9** and **+8 net neutral cities** (reaching 33 and
    32 AI cities, leaving 13 and 14 neutrals; ~2.7–3.0 neutral cities/round).
  - At `Knight` (level 1), `Side 1` left 4 adjacent neutral cities untouched through Turn 4, whereas at
    `Lord` (level 2) and `Warlord` (level 3), `Side 1` expanded from 5 to 8 and 9 cities respectively over the
    same turns. Whether this comes from a per-turn task-allocation cap, stack activation probability, or combat
    conservatism at lower AI levels is unproven `(?)`.
- **Naval embarkation and water transit (`High`):** Computer stacks embark at ports/shores into boats and cross
  water channels to reach neutral/enemy targets (directly observed in Wine Pass C on Turn 1).
- **Hidden-map fog-of-war compliance (`High`):** `Manual.pdf` documents that when the hidden-map game option is enabled,
  computer sides do not see through unexplored fog of war and must dispatch scouting/search stacks before
  targeting hidden cities or stacks. Whether computer sides receive any subtle visibility relaxation at
  `Warlord` (level 3) is unproven `(?)`.
- **Victory-condition targeting (`Medium`):** `Manual.pdf` notes dedicated computer targeting routines for
  special scenario victory modes (capture-the-flag, king-of-the-hill, and fortress, §"New-game per-side setup").
  Exact scoring weights for objective tiles vs regular cities are unproven `(?)`.

### 4. Hero, item, site, ruin & quest behaviour

- **Hero hiring and retention (`High`):** Computer sides start scenarios with scenario-defined or initial heroes
  and hire additional heroes when offered, governed by the `[HEROES]` keys `InitialHeroes`, `FirstHeroChance`,
  `NextHeroChance` (and multiplayer variants `FirstHeroMultiplayerChance`, `NextHeroMultiplayerChance`),
  `FirstHeroCost`, `NextHeroCost`, `SubsequentHeroes`, `BonusHeroesIfNone`, `BonusHeroesIfNoneTurn`, and
  `MaxHeroesPerSide` in `Default.rul`/`Frontier.rul` (§"Rules semantics (S-M5-01)"). Computer sides also run a
  dedicated hero-safety check phase (`Darklord.exe` 10-entry AI turn-phase table) to avoid leaving heroes
  unescorted in danger.
- **Ground item pickup and inventory management (`High`):** Computer heroes immediately pick up loose items on
  the map (ground-item task in `Darklord.exe`; directly observed on Turn 1 of Wine Pass C) and equip/carry items
  from ruins and quests.
- **Visiting temples and special sites (`High`):** Computer stacks actively route to temples and special sites
  (site task in `Darklord.exe`) to receive army blessings (observed repeatedly in Wine Run 1) and capture mana
  crystals / gold mines (`Shift+M` in Wine Pass C showed `Side 4` increasing its mana income from `10` to `11`
  via a crystal by Turn 4).
- **Searching ruins (`High`):** Computer heroes search unexplored ruins (ruin task in `Darklord.exe`; outcomes
  governed by `[SEARCHING]` `Ruin*` keys in `Default.rul`/`Frontier.rul`, §"Rules semantics (S-M5-01)"). In Wine
  Pass C, `Shift+E` (events history report) on Turn 2 recorded a computer side enlisting special allies at a
  ruin; in Wine Run 1, `Side 8`'s hero searched multiple ruins, triggering a `3000+ gp` treasury jump on Turn 6.
- **Taking, completing, and cancelling quests (`High`):** Computer heroes take quests at temples (quest and
  quest-attack tasks in `Darklord.exe`; availability governed by `[QUESTS]` keys in `.rul`) and cancel/replace
  undesirable quests. Per §"Warlords III Code Patch fix spec (S-M5-W3CP)" (`F-15`), in vanilla
  (`codepatch_fixes=off`) **computer sides suffer no multi-turn cooldown penalty after cancelling a quest**
  (whereas human players wait 2–4 turns); W3CP `F-15` removes the multi-turn penalty for humans as well while
  restricting quest pickup to one per turn.
- **Hero level-up skill and spell selection (`High`):** Per §"Warlords III Code Patch fix spec (S-M5-W3CP)"
  (`F-07`, `technical.md`), when a computer hero levels up in vanilla, the AI selects skills and spells using a
  deterministic weight table that heavily favours movement points and a group-warding spell (resulting in a
  nearly fixed build order). W3CP `F-07` replaces those deterministic weights with wider random intervals. The
  exact numeric weight values in `Darklord.exe` for every hero skill are unproven `(?)`.

### 5. Spell learning & casting behaviour

- **AI spell evaluation across 4 effect slots (`High`):** Per §"Warlords III Code Patch fix spec (S-M5-W3CP)"
  (`F-05`, `technical.md`), each spell record has 4 effect slots, and the AI evaluates a spell's desirability by
  summing the AI weights of all 4 effect slots. In vanilla, unused effect slots on spells with fewer than 4
  effects contain uninitialised/garbage weight values that skew AI spell learning and casting; W3CP `F-05`
  zeroes the unused slots' weights.
- **Sustained overland spells and mana upkeep management (`High`):** Computer sides with spellcasting heroes cast
  sustained overland buffs and maintain them out of per-turn mana income (`Shift+M` mana report and `Shift+S`
  spells report). In Wine Run 1, `Side 8` (`Warlord`, level 3) cast and maintained a sustained spell on its main
  hero stack (sparkle overland indicator).
- **Observed per-level spellcasting difference in early turns (`High`):** On the identical 8-side scenario over
  Turns 1–4 (where `Side 8` starts with `10` mana and `3` mana/turn income):
  - At **`Knight` (level 1)** (Pass A), **0 active spells** were in play at Turn 4 (`Side 8` sat at `10/10` mana
    with `0` upkeep).
  - At **`Lord` (level 2)** (Pass B) and **`Warlord` (level 3)** (Pass C), `Side 8` cast **1 active sustained
    spell** by Turn 4 (consuming `8` mana to cast and `3` mana/turn upkeep, matching its `3` mana/turn income and
    leaving `2/10` stored mana).
  Whether `Knight` (level 1) has a hard gate, a turn delay, or a lower probability for overland spellcasting is
  unproven `(?)`.

### 6. Diplomacy behaviour (peace, alliances, war declarations, ire bands & disposition link)

- **Link to the 3 diplomatic states, 9 ire bands, and per-turn Disposition update (`High`):**
  Computer diplomacy operates over the state machine and disposition model already specified in §"Warlords III
  Code Patch fix spec (S-M5-W3CP)" (`F-01`, `F-02`, `F-03`):
  - **Symmetric pair relation:** `War`, `Peace` (starting default), or `Allied`, plus directional offer flags.
  - **Directional disposition / ire `d(S→M) ∈ [0..100]` (`0` = most favourable, `100` = maximum hostility):**
    updated once per turn via the additive term sum in §"Disposition update" (linked cities `+1`, preferred-side
    eliminated `+4`, at war `+10`, allied `-100`, alliance offered `-5`, ally-of-target `∓5`, direct treachery
    `+10`, third-party treachery `+10/+5/+1`, cumulative bribery divided by `50` or `13` under a condition `(?)`
    on ire in vanilla — where W3CP `F-02` additionally adds `+1` permanent bias per `1000 gp` cumulatively bribed
    — razing `+5` allied / `+20` else, extra heroes `+5` each, extra armies `+5` per 5, permanent bias, and
    city-preference penalties `+5/+5/+2`, clamped to `0..100`).
  - **9 ire bands (`<5, <10, <15, <20, <30, <40, <60, <90, >=90`):** rendered in the diplomatic report
    (`Shift+D`) using the 9 mood text entries `[MOOD1]`..`[MOOD9]` in `Sagetext.tex` (never reproduced verbatim
    in the repo per `LEGAL.md` §3/§5; `src/core/diplomacy.h` exposes only band indices `0..8` and
    `src/ui/diplo_report.h` uses realmrun-own labels), ordered from **band 0** (`[MOOD1]`, most favourable:
    `ire < 5` in vanilla, or `ire == 0` in W3CP `F-03`) and **band 1** (`[MOOD2]`, `ire 5..9`) through
    **bands 2..6** (`[MOOD3]`..`[MOOD7]`, `ire 10..59`) up to **bands 7..8** (`[MOOD8]`..`[MOOD9]`, high
    hostility: `ire 60..89` and `ire >= 90`).
- **Bribery mechanics (`F-01`/`F-02`) and Wine Pass C observation (`High` for `§S-M5-W3CP` mechanics; `Low` / `(?)`
  for Wine per-term direction attribution):** Per §"Warlords III Code Patch fix spec (S-M5-W3CP)" (`F-01`,
  `F-02`, and §"Disposition update") and `src/core/diplomacy.h`, in vanilla the bribery ire term divides
  cumulative gold bribed by `50` (or `13` under a condition `(?)`), but because `F-01` applies the six
  direction-bug terms from the wrong side's point of view, **vanilla bribery changes the *briber's* own
  disposition** (which is a no-op when a human player bribes a computer side, since disposition is AI-only);
  W3CP `F-01`/`F-02` corrects the direction so bribery reduces the bribed side's ire toward the briber and
  **additionally raises the bribed side's permanent bias toward the briber by `+1` per `1000 gp` cumulatively
  bribed** (counted on the bribed side's turn). In Wine Pass C (`Warlord`, level 3), `Side 3` started at `Peace`
  with the human side (`Side 2`) in ire band 0 (`[MOOD1]`, `ire < 5`). On Turn 2, the human side paid `Side 3` a
  `400 gp` bribe (`2 × 200 gp` via the diplomatic report's bribe action). On Turn 3 and Turn 4, `Side 3`'s
  reported disposition toward the human side did **not** improve (instead moving from band 0, `ire < 5`, into
  band 1, `[MOOD2]` `ire 5..9`, while `Side 3` expanded from 4 to 6 cities). This observation is consistent with
  a human player's `400 gp` bribe having no ire-reducing effect on the bribed AI in vanilla (`Medium`), whereas
  attributing the `+5` band shift specifically to bribery vs concurrent city/army/lag disposition terms in a
  live 8-side scenario is confounded and remains `Low` / `(?)` (`§S-M5-W3CP` Q1).
- **Single-enemy war preference (`High`):** `Manual.pdf` (p. 62) states that computer sides strongly prefer to
  fight **at most one war enemy at a time** and avoid opening a second war while already at war, unless
  provoked by aggression or treachery. This invariant held across **all** Wine runs:
  - In Pass C (`Warlord`, level 3, Turn 4), 6 of the 7 AI sides were at war, partitioned into **three disjoint
    1-on-1 war pairs** (`Side 1 ↔ Side 4`, `Side 3 ↔ Side 7`, `Side 5 ↔ Side 8`); no AI side had 2 wars.
  - In Pass A (`Knight`, level 1, Turn 4), 4 of the 7 AI sides were at war, partitioned into **two disjoint 1-on-1
    war pairs** (`Side 3 ↔ Side 7`, `Side 4 ↔ Side 8`); no AI side had 2 wars.
- **War declarations (`High`):** Computer sides declare war (`[DECLAREWAR1]`..`[DECLAREWAR5]` in `Sagetext.tex`)
  when ire reaches the high-hostility bands (bands 7–8, `[MOOD8]`/`[MOOD9]`, driven by
  expansion/army-count/city-preference terms or border proximity) or immediately when attacked/trespassed against
  while at peace/allied. In the 8-side Wine runs, war declarations occurred by Turn 3–4 in Pass A (2 wars) and
  Pass C (3 wars), whereas Pass B had 0 wars by Turn 4 (confirming stochastic or state-dependent war triggering
  `(?)`). The exact ire + military strength threshold formula for unprovoked war declaration is unproven `(?)`.
- **Alliance offer & acceptance rule (`ire == 0`) (`High`):** Per §"Warlords III Code Patch fix spec
  (S-M5-W3CP)" (`F-03`, `README.txt`/`version.md`), **computer sides in both vanilla and W3CP only offer or
  accept an alliance when disposition `ire == 0` exactly**, even though vanilla's UI displays band 0 (`[MOOD1]`)
  for any `ire < 5` (`0..4`; W3CP `F-03` narrows the band-0 display threshold to `ire == 0` to match the AI's
  actual `ire == 0` requirement).
  - **Empirically verified in Wine Pass C:** Offering an alliance (via the diplomatic report's offer-alliance
    action) on Turn 1 to `Side 3` (which displayed band 0 `[MOOD1]`, with `ire ∈ 1..4`) was **not accepted** on
    subsequent turns.
  - **AI–AI alliance formation observed:** In Wine Pass C (`Warlord`, level 3), `Side 3` and `Side 8` (both
    engaged in separate 1-on-1 wars: `3↔7` and `5↔8`) formed a full **AI–AI alliance** by Turn 3 (allied shield
    icon on both rows in `Shift+D`).
- **Peace offers and acceptance (`High`):** Computer sides offer peace (`[OFFERPEACE1]`..`[OFFERPEACE5]`,
  `[ACCEPTPEACE1]`..`[ACCEPTPEACE5]`, `[REJECTPEACE1]`..`[REJECTPEACE5]` in `Sagetext.tex`) when losing a war,
  when a second front opens (violating the single-enemy preference), or when ire drops into a peace-eligible
  band (`F-03` colours peace-eligible mood text blue in the diplomatic report; exact vanilla ire threshold vs
  military-ratio formula is unproven `(?)`, tracked as `S-M5-W3CP` Q2).
- **Surrender / resignation offers (`Medium`):** `Sagetext.tex` (`[RESIGNOFFER]`, `[RESIGNREFUSE]`,
  `[VICTORY]`) and `Darklord.exe` (`RESIGN.TXT`) show two end-game diplomacy hooks: a computer side that is
  overwhelmingly defeated can offer to surrender to the player (`[RESIGNOFFER]`), and a dominant computer side
  can refuse a player's attempt to resign/surrender (`[RESIGNREFUSE]`). Exact city/army ratio thresholds are
  unproven `(?)`.

### 7. Treasury & upkeep behaviour

- **Army upkeep in cities vs field (`High`):** Per W3CP `version.md` (`F-14` in §"Warlords III Code Patch fix
  spec (S-M5-W3CP)") and `Manual.pdf`, in vanilla armies stationed inside cities pay **`1/3`** of their normal
  per-turn gold upkeep (rounded down per unit class/cost `(?)`), whereas armies in the field pay full upkeep
  (W3CP `F-14` adds `+1/16` per owned city to total upkeep). Per §"Rules semantics (S-M5-01)", army upkeep and
  city base income are code constants not present in `Default.rul` or `Frontier.rul`.
- **Deficit disbanding and idle-stack cleanup (`High`):** When a side's treasury reaches `0 gp` and net income is
  negative during the start-of-turn economy tick, unpaid units are automatically disbanded (using the disband
  notification format string in `Darklord.exe`). Computer sides also run an explicit idle-unit disband phase
  during their turn (one of the 10 AI turn-phase entries in `Darklord.exe`) to disband surplus/obsolete units
  that have no assigned task and would drain treasury upkeep. Exact reserve-gold floor and idle-turn count
  before AI self-disbanding are unproven `(?)`.

### 8. Turn timing

- **AI computation vs observation animation time (`High`):** `Darklord.exe` displays a progress bar during each
  computer side's turn that steps through **10 sequential AI turn-phase status strings** (covering task
  computation, attack coordination, stack assignment, leftover tasks, defender activation, loose-army grouping,
  hero safety checks, hero movement, idle-unit disbanding, and city vectoring; verbatim labels omitted per
  `LEGAL.md` §3/§5).
  - **With per-side observation enabled (camera pans + walking animations):** In Wine Run 1 (2 AI sides on a
    40×50 map), 14 full rounds took ~90 s wall time (**~3.2 s per AI side-turn**), dominated by visible stack
    movement and site/city popups. On the 8-side map (7 AI sides) with observation enabled on all 7 computer
    sides, a single 7-AI round took **~25 s** (**~3.5 s per AI side-turn**).
  - **With per-side observation disabled (`Ctrl+O` observation skull unchecked on computer sides):** On the same
    8-side map across Passes A, B, and C, a full 7-AI round completed in **~7–8 s wall time** (**~1.0–1.1 s per
    AI side-turn**), comfortably within the `D-019` `≤ 2 s` per AI turn target.
- **Hidden-map scouting overhead (`Medium`):** `Manual.pdf` explicitly notes that computer turns take slightly
  longer when the hidden-map game option is enabled because the AI must run scouting and fog-of-war search calculations.

### 9. Parity targets for T-M6-03 (testable L3 checks vs what stays `(?)`)

Our clean-room AI in `src/core/ai.{c,h}` (`T-M6-03a`..`T-M6-03f`) was built as a provisional original-free
baseline (`D-012`) before `S-M6-02` was measured. Below are the **testable L3 behavioural parity targets** from
`S-M6-02`, explicitly noting where `S-M6-02` Wine evidence **supersedes** provisional pre-`S-M6-02` assumptions
in `T-M6-03a`..`03f` (see `docs/BACKLOG.md` item 23 and `T-M6-03f`):

1. **Level-differentiated expansion pace and level-1 war/attack capability (L3 check; supersedes provisional
   `T-M6-03a`/`03b`/`03f` `d1` rules in `src/core/ai.c`):** In the Wine runs (Runs 1–4), `Warlord` (level 3)
   captures significantly more neutral cities over Turns 1–4 (`+15` net neutrals) than `Knight` (level 1, `+9`)
   and `Lord` (level 2, `+8`), while original `Knight` (level 1) **does** declare wars (`2` wars by Turn 4 in
   Pass A) and attacks enemy targets. This **supersedes** the provisional pre-`S-M6-02` heuristics in
   `src/core/ai.c` (`T-M6-03a`/`03b`/`03f`, pointer: `docs/BACKLOG.md` item 23 & `T-M6-03f`), where `d1` never
   declares war, never targets enemy cities, and never attacks defended tiles, and where `d1` and `d2` share
   identical per-stack neutral-city pathfinding and cheapest-slot production (so `d1` vs `d2`/`d3` does not yet
   reproduce the observed neutral-expansion pace gap or `d1` war/attack behaviour).
2. **Single-enemy war preference & 1-on-1 war partitioning (L3 check):** Computer sides should declare at most
   one war per turn and avoid opening a second concurrent war when already at war (`Manual.pdf` single-enemy
   rule, verified by the disjoint 1-on-1 war pairs `1↔4`, `3↔7`, `5↔8` in Wine Pass C and `3↔7`, `4↔8` in Pass A).
   `T-M6-03f` (`src/core/ai.c`) already enforces at most 1 war declaration per AI turn; adding a "skip
   unprovoked war declaration when already at `WAR` with any active side" check in a follow-up `T-M6-03` slice
   will match the single-enemy invariant.
3. **Alliance gate at `ire == 0` exactly (L3 check; supersedes provisional `T-M6-03f` `ire < 5` gate in
   `src/core/ai.c`):** Per `§S-M5-W3CP` (`F-03`) and Wine Pass C, original computer sides offer or accept
   alliances **only when `ire == 0` in both vanilla and W3CP** (`F-03` is a UI-only `ux` fix in
   `realmrun_diplo_report_band`, `src/ui/diplo_report.h`, that narrows the Diplomatic Report's band-0 label
   threshold from `<5` to `<1` to match the AI's `ire == 0` check). This **supersedes** `T-M6-03f`'s provisional
   `ai_ire_lowest` check in `src/core/ai.c` (pointer: `docs/BACKLOG.md` `T-M6-03f`), which calls
   `realmrun_diplo_band` (`ire < 5` unconditionally, `REALMRUN_AI_ALLY_IRE_BAND_MAX = 0`) and takes no
   `realmrun_codepatch`.
4. **Peace offer when losing or low ire (L3 check):** Computer sides at war offer/accept peace when ire is in a
   low band or when city+army strength falls below the losing ratio (`T-M6-03e` `realmrun_ai_peace_policy`).
5. **Never attack `PEACE` or `ALLIED` sides without war transition, and war-transition ordering (L3 check):** In
   `src/core/ai.c` and `src/core/session.c` today (`T-M6-03d`, `T-M6-03f`, `T-M6-04a`/`04b`, pointer:
   `docs/BACKLOG.md` items 23–24), AI stacks at `d2`/`d3` only target `WAR` and neutral cities/stacks during
   `realmrun_ai_take_turn` (`T-M6-03d`), `realmrun_diplo_game_on_attack` commits treachery and the `WAR`
   transition **after** `realmrun_game_attack` succeeds (`T-M6-04a`/`04b`), and `realmrun_ai_diplo_policy`
   (which declares war on `PEACE` sides) runs **after** `realmrun_ai_take_turn` finishes all movement and combat
   for that turn (`T-M6-03f`, so a newly declared war takes effect for movement/combat on the following turn).
   Whether the original AI evaluates war declarations before moving stacks on the same turn is `(?)`.
6. **Continuous city production & Turn-1 treasury investment (L3 check):** Computer sides start production in
   all idle owned cities on Turn 1 and keep cities producing (`T-M6-03a`).
7. **Turn-time budget (L4-perf / D-019 check):** Unobserved/headless AI turns complete in `≤ 2 s` per AI turn
   (original with per-side observation off: `~1.0–1.1 s/turn` under Wine; `realmrun` single-flood `T-M6-03c` +
   diplomacy `T-E-05c`: `~4–10 ms/turn` on x86_64 box).

**What stays `(?)` (unproven internal formulas, never guessed):**
- Exact internal numerical differences between `Knight` (level 1), `Lord` (level 2), and `Warlord` (level 3)
  when strength enhancement is off (task-cap vs stack-activation probability vs combat-odds threshold `(?)`), and
  whether/where `SIDES.DAT` encodes a default control level (`§S-M4-01d`/`01e` `(?)`).
- Exact scoring weights for the 14 stack-task categories and 14 stack-role tags in `Darklord.exe` (`(?)`).
- Exact formula for high-grade ("A-grade") promotion of non-hero stacks and slow-unit stripping thresholds
  (`(?)`).
- Exact city-capture disposition decision rule (occupying vs pillaging vs sacking vs razing) and razed-city
  rebuild threshold, plus the code constants for pillaged city income and city vectoring limits (`(?)`).
- Exact heuristics for buying new city production slots, upgrading city defences, and picking vectoring
  destination cities (`(?)`).
- Exact vanilla numerical weights in the hero level-up skill/spell table (`F-07`) and per-effect spell weights
  (`F-05`), plus why `Knight` (level 1) did not cast sustained overland spells by Turn 4 (`(?)`).
- Exact vanilla peace-eligibility ire threshold (`S-M5-W3CP` Q2), per-term direction and `/50` vs `/13` condition
  for bribery in `d(S→M)` (`S-M5-W3CP` Q1), unprovoked war-declaration strength/ire formula (and whether it runs
  before or after stack movement), and surrender/resignation (`[RESIGNOFFER]`/`[RESIGNREFUSE]`) city/army ratios
  (`(?)`).
- Exact reserve-gold floor and idle-turn threshold for the AI's idle-unit disband phase (`(?)`).



## Hotseat flow (S-M4-02)

2026-11-01. Role: spec; engine: Gemini. Method: LEGAL.md §4 black-box Wine play of a 2–3 human + 1 AI hotseat
game on the owner Frontier install (`Darklord.exe` 9c1a29a1) combined with `DATA/War3.RES`, `SIDES.DAT`,
`OPTIONS.DAT`, `PREF.DAT`, `keys.w3`, and shipped documentation/manual inspection (paraphrased; no decompilation
or disassembly; no original faction, scenario, city, hero, or unit names reproduced; no verbatim multi-word UI
strings per LEGAL.md §5). Input hash list (gitignored, local-only): `gamedata/rea/S-M4-02-input-hashes.sha256.txt`
(245 entries; sha256 `cc2ae46f85422b4a8b8bccedd3b2d48d01359b471a8c245e32ec662cc16a6637`).

### 1. Entry point, player count, and side slots per scenario (`COUCH-COOP-PLAN` §11 Q1)

- **No separate hotseat menu:** hotseat is started directly from the single-player menu path (scenario selection or
  random-map generation) by assigning two or more active sides on the per-side setup screen (`SetupScr.pcx`,
  `War3.RES` `Sec 11 / Blob 6`) to `Human`. The pre-game mode dialog (`Standard` vs `Network` vs `Modem`, `War3.RES`
  `Sec 52 / Blob 47`) uses `Standard` for single-computer play (including multi-human hotseat) and `Network` /
  `Modem` for remote multiplayer play.
- **Fixed 8 player-side slots (+1 internal neutral slot) in `SIDES.DAT` (`9 × 452 = 4068 B`):**
  - Every scenario and random map uses a 4068-byte `SIDES.DAT` consisting of **9 fixed 452-byte records with no
    4-byte file header** (superseding the earlier `4 + 8 × 508 = 4068 B` hypothesis in `S-M4-01`; see S-M3-02c §5
    for the full 452-byte record layout).
  - **Slots `0..7`** are the 8 playable side records, rendered on `SetupScr.pcx` as a 2×4 grid of side panels
    (Slots `0..3` top-to-bottom in the left column, Slots `4..7` top-to-bottom in the right column).
  - **Slot `8`** (byte offset `8 × 452 = 3616`) is the 9th record for `Neutrals` (not shown in the 2×4 player
    panel grid).
- **Active vs inactive scenario slots (`SIDES.DAT` `u8@0` at record offset `+0`, i.e. file offset `s × 452`):**
  - Across all 112 shipped scenarios in `SCENARIO/*/` (109 uppercase `SIDES.DAT` + 3 mixed-case `Sides.dat`),
    `u8@0` is strictly in `{0, 1}` across all `112 × 9 = 1008` records.
  - Across the **8 playable slots (`Slots 0..7`)**, between **2 and 8** player sides have `u8@0 == 1` per scenario,
    totalling **575 active player slots** across the 112 scenarios:
    - **2** active player sides: **16** scenarios
    - **3** active player sides: **8** scenarios
    - **4** active player sides: **17** scenarios
    - **5** active player sides: **24** scenarios
    - **6** active player sides: **18** scenarios
    - **7** active player sides: **9** scenarios
    - **8** active player sides: **20** scenarios
  - **Slot `8` (`Neutrals`)** has `u8@0 == 1` in all **112 / 112** scenarios (so across all 9 records `0..8`,
    `3..9` records are active per scenario, totalling `575 + 112 = 687` active records).
  - *(Note on superseded `S-M4-01` count: the earlier `3..7` active-side count — `3` in 18, `4` in 10, `5` in 11,
    `6` in 64, `7` in 9 = 596 slots — came from testing byte `4 + s × 508 != 0` under the `4 + 8 × 508` slicing,
    which sampled interior string/data bytes at a `4 + 56·s` drift per slot.)*
  - Any player slot (`0..7`) with `u8@0 == 0` is **inactive** in that scenario: its setup panel displays an
    unused-slot status label, a darkened helmet icon, a blacked-out top orb, and no shield bitmap; clicking its
    level icon, top orb, shield area, or personality row is a no-op (scenarios lock out unused slots).
  - On a generated random map (`Randscen/Random/SIDES.DAT`), the generator writes `u8@0 == 1` for all **8** player
    slots (or the active side count configured in the random-map generator), allowing up to 8 human sides on one
    machine.

### 2. Human / AI / Off assignment (`COUCH-COOP-PLAN` §11 Q1, Q2)

- **5-state per-slot control cycler:** clicking an active slot's level icon (`PICTS/LVL_ICN.PCX`) on `SetupScr.pcx`
  cycles strictly through 5 states:
  1. `Human` (bronze Corinthian helmet icon)
  2. AI level 1 — `Knight` tier (dagger icon)
  3. AI level 2 — `Lord` tier (broadsword icon)
  4. AI level 3 — `Warlord` tier (spiked flail icon)
  5. `Off` (darkened helmet icon; disables an otherwise active scenario slot for this match)
  6. wraps back to `Human`.
  *(See S-M3-02c §5 for how the scenario file's fixed-offset fields `u16@210` and `i16@216` and the install-root
  `W3.DAT` cache relate to these initial states.)*
- **Start gating:** starting the match requires at least one active side assigned to `Human` (and at least two
  active sides not set to `Off`). Any mix of `1..8` `Human` sides and `0..7` AI (`Knight`/`Lord`/`Warlord`) or
  `Off` sides is accepted.
- **Mid-game human/AI reassignment:** `War3.RES` `Sec 109 (Blob 104)` (`Sec 4 rec 100`, `520×375` centered at
  `(60, 52)` in `640×480` screen space) defines an interrupt-game modal dialog with 3 bottom action buttons (new
  game, `Continue`, `Quit`) and 8 per-side `Human` checkboxes (`cls=5`) that toggle whether each side is human-controlled,
  alongside `Sec 118 (Blob 113)` (`Sec 4 rec 109`, `350×442`), which provides an in-game/multiplayer side-control
  dialog with two 8-row checkbox columns (`cls=5`). Exact trigger condition for opening `Sec 109` vs the resignation
  prompt (`Ctrl+G`) in single-computer vs network play stays `(?)`.

### 3. Turn hand-over screen and map visibility (`COUCH-COOP-PLAN` §11 Q1, Q8)

- **Hand-over banner before every human turn (including Turn 1):** at the start of each `Human` side's turn, the
  modal Turn Hand-Over Banner (`War3.RES` `Sec 18 / Blob 13`, `Sec 4 rec 11`, backed by `PICTS/TURN.PCX`,
  `600×374` centered at `(20, 53)` in `640×480` screen space) is pushed over the in-game screen.
- **What the banner displays (`Sec 18 / Blob 13`, 3 centered `cls=19` widgets in dialog-relative coordinates):**
  - Upper dark-green scroll ribbon: incoming side's name centered at dialog-relative `(311, 137)` (`640×480`
    screen anchor `(331, 190)`, `font_id=2`, `col[9]=1`).
  - Middle subtitle line: dialog-relative `(305, 168)` (`640×480` screen anchor `(325, 221)`, `font_id=7`,
    `col[9]=1`).
  - Lower tan scroll ribbon: turn number label (`Turn <N>`) centered at dialog-relative `(277, 240)` (`640×480`
    screen anchor `(297, 293)`, `font_id=2`, `col[9]=1`).
- **Does it hide the map?** **Partially, with unit/city sprite suppression:**
  - `TURN.PCX` (`600×374`) has ragged transparent edges that leave the outer frame, top status bar, minimap,
    right sidebar, and a narrow rim of tactical terrain visible around the `640×480` screen-space tactical
    viewport `(36, 84, 456, 356)`.
  - Before the banner appears, the camera **already jumps** to the incoming human side's capital (or active
    focus), the minimap (`(535, 4, 100, 125)` in `640×480` screen space) moves its white viewport box to that
    location, the top-left turn-order strip moves its white highlight box onto the incoming side's mini-shield,
    and the top-center crystal orb (`(246, 22, 36, 36)` in `640×480` screen space) switches to the incoming
    side's colour.
  - **Crucial privacy rule observed in Wine:** while the `TURN.PCX` banner is on screen, **all city sprites and
    army stack sprites on the tactical map are suppressed** (only bare terrain, roads, water, and trees render
    behind the ragged edges of `TURN.PCX`), and **all 8 slots of the right-hand Stack Palette are blanked**.
    City and army sprites only populate after the incoming player confirms and dismisses the banner.
- **How confirmed/dismissed:** pressing `Space`, `Return`, or left-clicking anywhere on the banner dismisses it.
  There is no password prompt in hotseat (passwords exist only in the PBEM email setup dialogs `War3.RES`
  `Sec 83–85 / Blob 78–80` when `EMail` is enabled on the setup screen).

### 4. What the next human sees on turn start (`COUCH-COOP-PLAN` §11 Q1, Q8)

- Immediately upon dismissing the Turn Hand-Over Banner:
  1. The tactical viewport (`(36, 84, 456, 356)` in `640×480` screen space) renders the incoming side's city and
     army stack sprites and per-side fog/shroud state (when hidden-map or fog-of-war rules are enabled in the
     custom options dialog).
  2. Start-of-turn modal dialogs queued for that side open in sequence over the map:
     - New-hero hire offer (`War3.RES` `Sec 23 / Blob 18`, `Sec 4 rec 16`, `620×460` centered at `(10, 10)` in
       `640×480` screen space): shows the hero portrait, starting retinue/item icons, gender toggle, editable name
       box (focused by default — pressing `Space` types a space into the name box; `Accept` is disabled if the
       name is erased to empty), and bottom `Reject` and `Accept` (`Return`) scroll buttons.
     - Per-turn income / idle-city production prompt (asks whether to assign production to an idle city, with
       `No` / `Yes` buttons; `Return` or `Space` activates `Yes` and opens the city production dialog `War3.RES`
       `Sec 29 / Blob 24`, closed via `Done`).
     - Combat summary report (`War3.RES` `Sec 103 / Blob 98`, `Sec 4 rec 94`, `620×460`) if the side was attacked
       since its last turn.
  3. Once start-of-turn modals close, the incoming human has full control of their stacks and cities. In `640×480`
     screen space, the top-right status ribbon (`x ≈ 322..480, y ≈ 10..36`) shows the active side's name and host
     wall-clock time (`HH:MM`), the treasury strip shows the active side's gold (`(528, 243, 53, 10)`) and mana
     (`(588, 242, 49, 12)`), and clicking a stack populates the 2×4 Stack Palette (`(533, 257, 102, 207)`) and
     draws its movement-point bar.
- **Ending a turn:** clicking the double-height end-turn shield button (`(611, 133, 26, 39)` in `640×480` screen
  space) or pressing `Ctrl+E` ends the active human's turn **immediately with no confirmation prompt**, even when
  stacks still have unspent movement points.

### 5. Simultaneous-turn / simultaneous-phase options in hotseat (`COUCH-COOP-PLAN` §11 Q3 — decides `T-M4-07`)

- **Observed fact:** there is **NO simultaneous-turn or simultaneous-movement option in hotseat or
  single-computer play**.
  - On the per-side setup screen (`Sec 11 / Blob 6`) and inside the custom game options dialog (`Sec 13 / Blob 8`),
    the only turn-order toggle is the random-turn-order checkbox (`Sec 13` `id=36`), which randomizes the
    **sequential** per-round turn order of active sides rather than enabling simultaneous movement.
  - Per the shipped manual and `README.TXT`, simultaneous movement (synchronized real-time movement phases)
    belongs exclusively to `Network` / DirectPlay multiplayer (configured via the network game-type dialog
    `War3.RES` `Sec 137 / Blob 132` and the network resynchronization dialog `Sec 131 / Blob 126`).
- **Decision for `T-M4-06` and `T-M4-07`:** sequential turn-bound hand-over (`T-M4-06`) is 100 % faithful to
  the original hotseat flow; **`T-M4-07` (simultaneous phases in hotseat) is NOT needed and is dropped.**

### 6. AI turns between humans (`COUCH-COOP-PLAN` §11 Q1)

- Turn order follows the top-left turn-order strip (`x ≈ 48..205, y ≈ 10..36` in `640×480` screen space), which
  displays one small `16×20` shield (`PICTS/SML_FLG.PCX`) per live active side in turn order, with a white
  rectangular frame around the currently acting side's shield.
- When a human ends their turn and the next side in sequence is an AI side (`Knight`/`Lord`/`Warlord`):
  - The white frame in the top-left turn-order strip moves to the AI side's mini-shield.
  - The end-turn shield button on the right sidebar switches to its red wait graphic and the cursor changes to the
    gauntlet wait cursor.
  - If the wait progress dialog (`War3.RES` `Sec 19 / Blob 14`, `Sec 4 rec 12`, `PICTS/WaitDlg.pcx` `288×159`
    centered at `(176, 160)` in `640×480` screen space, with up to 8 coloured progress discs) is shown during AI
    calculation or hidden movement, it closes automatically when the AI finishes; when enemy-movement viewing is
    enabled in preferences (`PREF.DAT`) and within sight, AI moves animate in the viewport.
  - As soon as the AI side finishes its turn, the top-left highlight advances to the next side; if that side is
    `Human`, the camera jumps to that human's capital and the `TURN.PCX` Turn Hand-Over Banner (`Sec 18 / Blob 13`)
    immediately appears.

### 7. Disconnect-equivalent, resignation, elimination, and end-of-game (`COUCH-COOP-PLAN` §11 Q1, Q10)

- **Disconnect-equivalent:** N/A in original single-machine mouse/keyboard hotseat (all human sides share one
  keyboard and mouse; controller hotplug/disconnect is a `realmrun` D-017/D-018 addition).
- **Resigning mid-turn (`Ctrl+G` or the in-game options popup menu):**
  1. Triggering resignation (`Ctrl+G`) during a human side's turn opens a modal confirmation dialog (`357×275`
     `dlg_smal` centered at `(141, 102)` in `640×480` screen space) with `Cancel` and `Okay` scroll buttons.
  2. Clicking `Okay` immediately eliminates the resigning human side:
     - All cities owned by that side are **razed to rubble** on the tactical map (and turn into white skull
       markers on the minimap), and its armies are removed.
     - A modal elimination message banner (`Sec 8 / Blob 3`, `445×200` `dlg_msg` centered at `(97, 140)` in
       `640×480` screen space) displaying two medium shields (`PICTS/MED_FLG.PCX`) of the eliminated side pops up
       to announce its destruction.
     - Dismissing the elimination banner (`Space` or click) removes that side's mini-shield from the top-left
       turn-order strip and advances immediately to the next live side's turn.
  - Note: `War3.RES` `Sec 108 (Blob 103)` (`Sec 4 rec 99`, `350×442` centered at `(145, 19)` in `640×480` screen
    space) defines a surrender-offer dialog (`Mercy!`, with `Accept` to accept an opponent's surrender and `Refuse`
    to fight on to elimination) for AI/opponent surrender offers `(?)`.
- **End-of-game (last human eliminated or victory achieved):**
  - When the **last remaining human side** in a hotseat + AI game resigns or is eliminated (leaving only AI),
    after that side's elimination banner is dismissed, the **Defeat** modal dialog (`Sec 56 / Blob 51`, `350×442`
    `dlg_long` centered at `(145, 19)` in `640×480` screen space) opens with the chained-prisoner illustration and
    a bottom `Done` scroll button.
  - Clicking `Done` opens a confirmation prompt (`Cancel` / `Okay`), and clicking `Okay` exits the match back to
    the **Main Menu** (`Startup.pcx`).
  - Conversely, when all rival sides are eliminated (or the selected victory threshold on `SetupScr.pcx` is met),
    the winning side sees the **Victory** modal dialog followed by the winners-ranking report (`War3.RES`
    `Sec 71 / Blob 66`, `Sec 4 rec 62`, `620×460`) and returns to the Main Menu (or advances to the next campaign
    episode in campaign mode).


## Original-look screens leftovers (S-M3-02b)

2026-11-01. Role: spec; engine: Gemini. Method: `DATA/War3.RES` full 142-section walk (`Sec 0..141` starting at
offset `0x168` per `S-M3-01`, reaching EOF `0x3c6c4` by continuing past 0-byte screen sections `Sec 55 / Blob 50`
at `0x1cfe8` and `Sec 123 / Blob 118` at `0x38f40`), `PICTS/*.PCX` and `SETS/Fantasy/*.PCX` header dimension
measurements, and black-box Wine verification on `640×480` logical coordinates. Resolves the open layout,
geometry, control-order, focus/navigation, and button-set items in `MASTER-PLAN` `S-M3-02`. In compliance with
`LEGAL.md` §3 and §5, widget trees are specified structurally (widget classes, counts, grouping, data bindings,
and anchor coordinates; the implementation reads exact per-widget rectangles from `DATA/War3.RES` at runtime) and
multi-word UI labels/tooltips are paraphrased in our own words.

### 1. `War3.RES` full 142-section walk, canvas/dialog index (`Sec 3`/`Sec 4`), and coordinate model

- **Reconciling `S-M3-01` / `S-M3-01b` with the full 142-section walk to EOF:**
  - Using the `S-M3-01` 0-based section numbering (40-byte file header at `0x00..0x27` + 320-byte font directory
    of `8 × 40 B` at `0x28..0x167`, followed by `Sec 0` at `0x168`), `DATA/War3.RES` (`247 492 B` = `0x3c6c4`)
    contains **142 framed sections (`Sec 0..141`)**:
    - `Sec 0` (`0x168`): `60 B × 165 = 9900 B` — resource/bitmap/dialog name table (`rec 0` zero; `rec 1..164`
      hold 1-based `id`, NUL-terminated `picts\…` or `dlg_…` name at `+4..+35`).
    - `Sec 1` (`0x2828`): `52 B × 56 = 2912 B` — animation/sound named-resource table (`rec 0` zero; `rec 1..55`
      populated).
    - `Sec 2` (`0x339c`): `32 B × 206 = 6592 B` — sprite/icon sub-rectangle table (`rec 0` zero; `rec 1..205`
      hold `(id, sec0_idx, x, y, w, h, rx, ry)` referenced by `cls=17` sprite nodes).
    - `Sec 3` (`0x4d70`): `20 B × 6 = 120 B` — full-screen canvas table (`rec 0` zero; `rec 1..5` are 5 records of
      `5 × u32 = (id, sec0_idx, blob_id, w=640, h=480)`).
    - `Sec 4` (`0x4dfc`): `32 B × 133 = 4256 B` — modal dialog table (`rec 0` zero; `rec 1..132` are 132 records
      of `8 × u32 = (id, sec0_idx, blob_id, w, h, x, y, flags)`).
    - `Sec 5..141` (`0x5eb0..0x3c6c4`): **137 screen/dialog layout blobs (`Blob 0..136`)**, indexed by the
      1-based `blob_id = 1..137` stored in `Sec 3` (5 canvases) and `Sec 4` (132 dialogs) via **`Sec = 4 + blob_id`**
      (`Blob = blob_id - 1`, `5 + 132 = 137`).
  - **Why `S-M3-01b` stopped at `Sec 55` (`0x1cfe8`) and why there is no separate string pool:**
    - In the SAGE container stream, each container is preceded by a 12-byte container prefix `(type:u32, id:u32,
      count:u32)` followed by `(recsize:u32, nbytes:u32, payload[nbytes])`. Because `S-M3-01` absorbed the font
      directory's 12-byte prefix into the 40-byte file header (`0x1c..0x27`), each `Sec i` has its `(recsize,
      nbytes)` at `header_off`, followed by `nbytes` of payload and the *next* section's 12-byte prefix (except
      the final section `Sec 141` at `0x3c3c0`, whose `8 + 764` bytes end at `0x3c6c4` EOF with 0 trailing bytes).
    - Two screen blobs in `War3.RES` are **empty 0-widget containers** with `recsize == 0, nbytes == 0`:
      1. **`Sec 55 (Blob 50)` at `0x1cfe8`** (`Sec 3 rec 4`, `sec0_idx=110` `'bg'`, `blob_id=51`), followed by the
         12-byte prefix `(7, 51, 0)` of `Sec 56` at `0x1cff0..0x1cffb` (which explains why `S-M3-01b` observed
         `0x1cff0` starting with byte `0x07`).
      2. **`Sec 123 (Blob 118)` at `0x38f40`** (`Sec 4 rec 114`, `sec0_idx=74` `'dlg_smal'`, `blob_id=119`),
         followed by the 12-byte prefix `(7, 119, 0)` of `Sec 124`.
    - When a reader treats `(recsize == 0, nbytes == 0)` as an empty `count = 0` section (advancing by `8 + 12 =
      20` bytes) and allows the final section before EOF to have 0 trailing bytes, all three `.RES` files walk
      cleanly to exact EOF: `War3.RES` has **142 sections (`Sec 0..141`)** to `0x3c6c4`; `mpwar3.res` has **134
      sections (`Sec 0..133`)** to `0x38f88` (with empty `Sec 55` at `0x1c784` and `Sec 117` at `0x36010`);
      `War3Ed.RES` has **46 sections (`Sec 0..45`)** to `0x1cf68`. Region `[B]` (`0x1cff0..0x3c6c4` in `War3.RES`)
      is therefore `Sec 56..141`, and all UI strings live inline inside widget records. (See `BACKLOG.md` for the
      follow-up update to `src/core/sage_res.{c,h}` and `src/ui/ui_screen.c`.)
- **The 5 full-screen `640×480` canvases in `Sec 3` (`rec 1..5`):**
  1. `Sec 3 rec 1` (`id=1`, `sec0_idx=1` `'picts\startup'`, `blob_id=1`) → **`Sec 5 (Blob 0)`** Main Menu (`2724 B`,
     30 widgets).
  2. `Sec 3 rec 2` (`id=2`, `sec0_idx=4` `'picts\setupscr'`, `blob_id=7`) → **`Sec 11 (Blob 6)`** Per-Side Setup
     Screen (`8720 B`, 96 widgets).
  3. `Sec 3 rec 3` (`id=3`, `sec0_idx=10` `'mainscr'`, `blob_id=10`) → **`Sec 14 (Blob 9)`** In-Game Main Screen
     (`2700 B`, 23 widgets).
  4. `Sec 3 rec 4` (`id=4`, `sec0_idx=110` `'bg'`, `blob_id=51`) → **`Sec 55 (Blob 50)`** Empty background canvas
     (`0 B` at `0x1cfe8`, 0 widgets).
  5. `Sec 3 rec 5` (`id=5`, `sec0_idx=113` `'scr_pln'`, `blob_id=56`) → **`Sec 60 (Blob 55)`** Random Map
     Generator Screen (`5296 B`, 48 widgets).
- **Widget record byte sizes by class (`col[0]`) across `Sec 5..141`:**
  - Notably, **`cls=17` (static sprite/icon widget referencing a `Sec 2` entry in `col[5]`) is 24 bytes (`6 × u32`:
    `cls=17, id, x, y, flag, sec2_idx`)**, shorter than the 44-byte (`11 × u32`) base header used by other classes.
  - Other recurring widget record sizes (`base + inline payload`): `cls=19` (dynamic text label) = `44 B`;
    `cls=20` = `48 B`; `cls=14` = `52 B`; `cls=13` = `64 B`; `cls=11` (slider) = `104 B`; `cls=12` (scrollable list)
    = `104 B` (`52 B` variant in 3 dialogs); `cls=18` (static text label with inline string) = `108 B`; `cls=3`
    (custom region) = `112 B`; `cls=1` (hotspot/button with inline label + help text) = `132 B`; `cls=6` = `164 B`;
    `cls=5` (checkbox toggle with inline label + help text) = `172 B`; `cls=4` (radio button with inline label +
    help text) = `176 B`; `cls=21` (scroll push-button with inline label + help text) = `176 B`.
- **Coordinate spaces and text anchor conventions:**
  - **`Sec 3` full-screen canvases (`640×480`):** all widget `(x, y)` coordinates inside `Sec 5`, `Sec 11`,
    `Sec 14`, and `Sec 60` are in **`640×480` screen space** (`(0, 0)` = top-left of the `640×480` screen).
  - **`Sec 4` modal dialogs (`w × h`):** in `Sec 4 rec 1..132`, the dialog's `(x, y)` fields (`cols[5..6]`) are
    `(0, 0)` for centered modals (or explicit screen coordinates for positioned popups). When `(x, y) == (0, 0)`,
    the dialog frame is centered on the `640×480` screen at **`ox = (640 - w) / 2`, `oy = (480 - h) / 2`**, and all
    widget `(x, y)` coordinates inside that dialog's blob are **dialog-relative** (`screen_x = ox + x`,
    `screen_y = oy + y`).
  - **Reconciling `cls=19` (`44 B`) and `cls=18` (`108 B`) text coordinates with `S-M3-01b`:** in `cls=18` and
    `cls=19`, `col[2]` (`x`) and `col[3]` (`y`) specify the text anchor point and `col[9]` is an alignment code in
    `{0, 1, 2}` (`0` = left-aligned at `x`, `1` = horizontally centered on `x`, `2` = right-aligned at `x`, `(?)`).
    In `Sec 11 (Blob 6)`, the three 8-slot `cls=19` label groups (`id=41..48`, `id=49..56`, `id=81..88`) all store
    `col[9] == 0` (left-aligned at `x`) and carry per-slot values `(15, 13, 72, 70, 59, 39, 43, 103)` in `col[5]`
    rather than pixel widths `(?)`.

### 2. Pre-menu launcher / game-mode dialog (`War3.RES` `Sec 52 / Blob 47`)

- Before the Main Menu (`Startup.pcx`), the game presents a startup launcher (single-player entry vs multiplayer entry and
  display resolution `640×480` / `800×600` / `1024×768`; see `S-M3-02`), and `War3.RES` `Sec 52 (Blob 47)` (`Sec 4
  rec 45`, `520×375` `dlg_med` centered at `(60, 52)` in `640×480` screen space, 10 widgets) defines the
  game-mode/connection selector dialog with 3 radio-style mode choices (`cls=4`: `Standard` for single-computer
  play, `Network` for LAN/IPX/TCP play, and `Modem`), a connection/provider list (`cls=12`), and 3 bottom scroll
  buttons (`cls=21`).

### 3. Main Menu screen structure (`Startup.pcx`, `640×480`, `War3.RES` `Sec 5 / Blob 0`, 30 widgets)

- **Runtime source of truth:** the implementation reads exact widget rectangles from `War3.RES` `Sec 5 (Blob 0)`
  (`2724 B`, 30 widgets in **`640×480` screen space**: `8 × cls=1`, `3 × cls=5`, `1 × cls=11`, `3 × cls=18`,
  `15 × cls=19`).
- **Structural grouping (all coordinates in `640×480` screen space):**
  - **Central ornate menu frame (`x ≈ 175..468, y ≈ 67..467`):** contains **7 vertically stacked clickable
    hotspots** (`cls=1`, `id=1..7`, spanning `x = 214..266`, `y = 123..423`, `w = 116..230`, `h = 34..61`) paired
    with **7 centered text labels** (`cls=19`, `id=8..14`, `col[9]=1` centered at `x = 324`, `y = 130, 170, 210,
    250, 290, 330, 380`, `font_id=2`). Top-to-bottom order of the 7 actions:
    1. Start a new campaign (`id=1`, `id=8`)
    2. Start a new scenario (`id=2`, `id=9`)
    3. Generate a random map (`id=3`, `id=10`)
    4. Load a saved game (`id=4`, `id=11`)
    5. Start the tutorial (`id=5`, `id=12`)
    6. View the credits (`id=6`, `id=13`)
    7. `Quit` the game (`id=7`, `id=14`)
  - **Bottom-left global toggles (`x ≈ 14..182, y ≈ 429..470`):** 2 checkbox toggles (`cls=5`, `id=22` at
    `y = 429` and `id=20` at `y = 454`) with companion static labels (`cls=18`):
    - Upper toggle: forces standard rules/unit data only.
    - Lower toggle: enables or skips the startup intro video.
  - **Bottom-right personality & side options block (`x ≈ 485..632, y ≈ 390..470`):**
    - Centered header/value label (`cls=19`, `id=26`, centered at `(557, 390)` in `640×480` screen space,
      `font_id=1`) displaying the current personality point limit.
    - Horizontal skull-thumb slider (`cls=11`, `id=25`, `(493, 407, 128, 16)` in `640×480` screen space, integer
      range `0..34`).
    - 2 checkbox toggles (`cls=5`, `id=23` at `y = 431` and `id=17` at `y = 454`) paired with static labels
      (`cls=18`, `id=24, 18`): upper toggle lets computer sides auto-pick personality traits; lower toggle restricts
      side selection to standard scenario sides.
  - **Bottom-center hover help bar:** `cls=19` (`id=15`, `col[9]=1` centered at `(320, 464)` in `640×480` screen
    space, `font_id=1`), which displays the single-line help text of the currently hovered widget ( plus a
    multiplayer chat button `cls=1` `id=16` and auxiliary title/version labels `id=19, 21, 27..30`).
  - **Keyboard focus/navigation on Main Menu:** none observed (`Tab`, arrow keys, and `Escape` do not move a focus
    highlight or activate items on the Main Menu; interaction is pointer-driven).

### 4. New-Game Per-Side Setup screen structure (`SetupScr.pcx`, `640×480`, `War3.RES` `Sec 11 / Blob 6`, 96 widgets)

- **Runtime source of truth:** the implementation reads exact widget rectangles from `War3.RES` `Sec 11 (Blob 6)`
  (`8720 B`, 96 widgets in **`640×480` screen space**: `34 × cls=1`, `7 × cls=4`, `1 × cls=5`, `2 × cls=11`,
  `16 × cls=17`, `4 × cls=18`, `29 × cls=19`, `3 × cls=21`).
- **Structural grouping (all coordinates in `640×480` screen space):**
  1. **Top Scenario Title Ribbon (`x ≈ 50..412, y ≈ 6..52`):** scroll banner across the top of the left 2×4 grid
     with the active scenario's title centered at `id=57` (`cls=19`, `col[9]=1` centered at `(229, 16)`,
     `font_id=3`).
  2. **8 Side Panels in a 2×4 Grid (`x ≈ 30..452, y ≈ 56..460`):**
     - **Column & row arrangement:** Left column (`x ≈ 30..240`) holds **Slots `0..3`** top-to-bottom; Right column
       (`x ≈ 240..450`) holds **Slots `4..7`** top-to-bottom. The 4 row bands sit at `y ≈ 56..148`, `162..252`,
       `268..356`, and `373..460` (vertical stride `≈ 106 px`). Each panel frame in `SetupScr.pcx` has 3 small
       non-interactive border studs tinted in that slot's fixed colour.
     - **7widgets per panel (`8 × 7 = 56` widgets across `id=1..56` and `id=81..96`, ordered by control group across
       Slots `0..7`):**
       - **Control-level cycler hotspot (`id=1..8`, `cls=1`, `~45×44`) + level icon sprite (`id=25..32`, `cls=17`,
         `PICTS/LVL_ICN.PCX`):** on the left side of each panel (`x ≈ 45..52` in left column, `x ≈ 255..260` in
         right column); clicking cycles the slot's control state (`Human` → `Knight` → `Lord` → `Warlord` → `Off`).
         Driven by `SIDES.DAT` active flag `u8@0` and initial level / `W3.DAT` cache.
       - **Top gemstone orb button (`id=9..16`, `cls=1`, `19×19`, `PICTS/BUT_SETU.PCX`):** centered on the top
         border of each panel (`x = 117` left col, `x = 327` right col); clicking opens the `Sides` chooser dialog
         (`Sec 89 / Blob 84`).
       - **Shield hotspot (`id=17..24`, `cls=1`, `~41×47`) + large shield sprite (`id=33..40`, `cls=17`,
         `PICTS/LRG_FLG.PCX`):** on the right side of each panel (`x ≈ 192..199` left col, `x ≈ 402..408` right
         col); clicking opens the shield-editor dialog (`Sec 10 / Blob 5`). Driven by `SIDES.DAT` `@161` banner
         tag.
       - **Side name label (`id=49..56`, `cls=19`, `col[9]=0` left-aligned at `x ≈ 95..96` left col / `304..310`
         right col, `font_id=5`):** displays `SIDES.DAT` `@1` side name in the slot's colour (or the unused-slot
         label when `u8@0 == 0`).
       - **Control-level text label (`id=41..48`, `cls=19`, `col[9]=0` left-aligned at `x = 110` left col / `318`
         right col, `font_id=1`):** displays the current control tier name.
       - **Personality text label (`id=81..88`, `cls=19`, `col[9]=0` left-aligned at `x ≈ 108..110` left col /
         `317..318` right col, `font_id=1`) + clickable hotspot (`id=89..96`, `cls=1`, `~86×18`):** displays the
         side's selected trait summary (or default no-trait label) and opens the `Personalities` dialog (`Sec 138 /
         Blob 133`) when clicked.
  3. **Right-Hand Options Panel (`x ≈ 444..608, y ≈ 16..464`, 39 widgets across `id=58..80`):**
     - **Section header (`id=58`, `cls=18`, `Options`)** near the top (`y = 20`).
     - **5 Difficulty Preset Radio Buttons (`id=59..63`, `cls=4`, stacked at `x = 464, y = 84..155`):** `Beginner`,
       `Intermediate`, `Advanced`, `Advanced` with hidden map, and `Psycho`.
     - **Turn Time Limit block (`id=66..68`, `y = 176..194`):** static label (`cls=18`), dynamic value label
       (`cls=19`), and horizontal slider (`id=68`, `cls=11`, `(462, 194, 128, 16)`, range `0..20`: `0` = no limit,
       `1` = 30 s, `2..20` = `1.0..10.0` minutes in 0.5-minute steps per `Sagetext.tex`).
     - **Victory Conditions cycler (`id=77..79`, `y = 215..229`):** static header (`cls=18`), centered value label
       (`id=78`, `cls=19`, `col[9]=1` at `(527, 229)`), and clickable cycler hotspot (`id=79`, `cls=1`,
       `(463, 215, 122, 29)`). `Sagetext.tex` and `S-M3-02` define 7 victory condition strings (last remaining
       side, most cities, most victory points, most money, king-of-the-hill objective, capture-the-flag objective,
       and fortress objective; which subset is selectable for a given scenario/duration mode is `(?)`).
     - **Duration block (`id=72..76`, `y = 247..294`):** static label (`cls=18`), dynamic value label (`cls=19`),
       horizontal slider (`id=74`, `cls=11`, `(462, 265, 128, 16)`, range `0..100`, where `0` = unlimited and
       `1..100` = count of turns or minutes), and 2 unit radio buttons (`cls=4`: `Turns` `id=75` and `Time`
       `id=76`).
     - **Bottom controls (`y = 339..463`):** 3 stacked scroll buttons (`cls=21`, `138×33` at `x = 457`: `id=71` at
       `y = 339` opens options-customisation dialog `Sec 13 / Blob 8`; `id=70` at `y = 393` returns to the Main Menu;
       `id=69` at `y = 429` starts the game), 1 `EMail` checkbox between them (`id=64`, `cls=5` at `(493, 375)`),
       1 bottom-right hover help bar (`id=65`, `cls=19`, `col[9]=1` centered at `(526, 463)`), and 1 bottom-left
       multiplayer chat button (`id=80`, `cls=1`, `(6, 453, 20, 20)`).
- **Focus and Keyboard Navigation across Setup & Sub-Dialogs:**
  - `Tab` and arrow keys do not move a focus highlight ring between buttons on `SetupScr.pcx`.
  - **`Escape` key behaviour (verified in Wine):**
    - Pressing `Escape` on `SetupScr.pcx` triggers the return-to-menu button (`id=70`) and returns to the Main Menu.
    - Pressing `Escape` inside the scenario chooser (`Sec 7 / Blob 2`), shield-editor dialog (`Sec 10 / Blob 5`),
      options-customisation dialog (`Sec 13 / Blob 8`), city-setup dialog (`Sec 15 / Blob 10`), army-setup dialog
      (`Sec 16 / Blob 11`), or `Sides` (`Sec 89 / Blob 84`) acts as `Cancel` and closes the modal dialog.
    - Pressing `Escape` inside `Personalities` (`Sec 138 / Blob 133`) does **not** close the dialog; the user must
      click `Okay` or `Cancel`.
  - **`Return` key behaviour:** activates the default `Okay` / `Accept` scroll button in modal dialogs with text
    or list selection (scenario chooser, `Sides`, new-hero offer, idle-city production prompt).

### 5. In-Game top-level screen structure (`SETS/Fantasy/MAINSCR.PCX`, `640×480`, `War3.RES` `Sec 14 / Blob 9`, 23 widgets)

- **Runtime source of truth:** `War3.RES` `Sec 14 (Blob 9)` (`2700 B`) contains **23 widgets in `640×480` screen
  space** (`15 × cls=1`, `6 × cls=3`, `2 × cls=17`), complemented by the 4 `SETS/Fantasy/` border PCX bitmaps
  drawn around the left tactical area:
  1. **Left Tactical Map Column (`(0, 0, 528, 480)` in `640×480` screen space — `id=1` `cls=17` frame sprite +
     `id=4` `cls=3` custom region):**
     - **Top border (`BORD_T.PCX`, `(0, 0, 528, 84)`):** contains three engine-drawn indicator areas:
       - **Turn-Order Indicator Box (`x ≈ 48..205, y ≈ 10..36`):** draws up to 8 mini-shields (`16×20` from
         `PICTS/SML_FLG.PCX`, 20 px horizontal stride starting at `x ≈ 50, y ≈ 13`) for live active sides, with a
         white highlight frame around the active side.
       - **Central Turn-Indicator Crystal Orb (`(246, 22, 36, 36)`):** `36×36` gem from `SETS/Fantasy/GEMS.PCX`
         showing the active side's colour.
       - **Right Side-Name & Clock Banner (`x ≈ 322..480, y ≈ 10..36`):** renders the active side's name and host
         wall-clock time (`HH:MM`).
     - **Side & bottom borders:** `BORD_L.PCX` (`(0, 84, 36, 356)`), `BORD_R.PCX` (`(492, 84, 36, 356)`), and
       `BORD_B.PCX` (`(0, 440, 528, 40)`).
     - **Playable Tactical Map Viewport (`(36, 84, 456, 356)` in `640×480` screen space):** `456×356 px` inner
       area (`9.50 × 7.42` tiles at **`48×48 px` per tile** — `9×7` full tiles = `432×336 px` plus `24×20 px` border
       margin; supersedes the earlier unmeasured `40×40 px` / `11.4 × 8.9` estimate, see `S-M2-01`).
  2. **Right Sidebar (`(528, 0, 112, 480)` in `640×480` screen space — 21 widgets):**
     - **Strategic Map / Minimap (`(535, 4, 100, 125)`):** `id=2` (`cls=17` background sprite) + `id=3` (`cls=3`
       interactive `100×125` minimap region matching `STRAT_S.BMP`).
     - **Upper Action Palette — 7 Command Buttons (`id=14..20`, `cls=1`, in `(530, 133, 107, 39)`):** six `26×19`
       buttons in a 3×2 grid (`x = 530, 557, 584`, `y = 133, 153` for next stack, defend, leave, deselect, move,
       and group-all commands) plus the double-height **`26×39` end-turn shield button at `(611, 133, 26, 39)`
       (`id=20`)**.
     - **Lower Action Palette — Popup-Menu Shield Grid (`id=13`, `cls=3`, `(531, 173, 108, 70)`):** single `108×70`
       custom region subdivided into a 3×2 grid of `35×35` / `35×34` shield icons (group, current-stack, cities,
       heroes, reports, and game-options popup menus).
     - **Treasury & Mana Strip (`y = 242..254`):** 2 custom display regions (`cls=3`) — gold readout at
       `(528, 243, 53, 10)` (`id=21`) and mana readout at `(588, 242, 49, 12)` (`id=22`).
     - **Stack Palette — 8 Unit Slots in a 2×4 Grid (`id=5..12`, `cls=1`, in `(533, 257, 102, 207)`):** 8 clickable
       `48×48` unit-slot hotspots at `x = 533` (left col) and `x = 587` (right col), `y = 257/258, 311, 363, 416`.
     - **Bottom-Right Status / Help Line:** `id=23` (`cls=3`, `(530, 467, 108, 10)`).


## Open setup options (S-M3-02c / Q9)

2026-11-01. Role: spec; engine: Gemini. Method: black-box Wine observation on the owner Frontier install plus
inspection of `DATA/War3.RES`, `Sagetext.tex`, `SCENARIO/*/SIDES.DAT`, `RANDOM/Grass/SIDES*.DAT`,
`DATA/OPTIONS.DAT`, `W3.DAT`, and shipped documentation/manual (paraphrased; no decompilation; no verbatim
multi-word UI strings per `LEGAL.md` §3 and §5). Resolves the open setup questions in `BACKLOG.md` Q9 and
`COUCH-COOP-PLAN.md` §11 Q9.

### 1. Personalities point limit and trait system (`COUCH-COOP-PLAN` §11 Q9a)

- **Where the point limit is configured:** on the **Main Menu** (`Startup.pcx`, `War3.RES` `Sec 5 / Blob 0`) via
  the bottom-right slider `id=25` (`cls=11`, `(493, 407, 128, 16)` in `640×480` screen space), which has integer
  range **`0..34`**:
  - `0` → disables custom personality traits (`None`; clicking a side's personality hotspot on `SetupScr.pcx` is a
    no-op).
  - `1..33` → allows spending up to `1..33` trait points per side (`1` point up to `33` points).
  - `34` → `Unlimited` trait points.
- **Main Menu companion toggles (`640×480` screen space):**
  - Upper checkbox (`id=23`, `cls=5` at `(489, 431, 16, 16)`): when enabled, computer sides automatically purchase
    personality traits up to the point limit at game start.
  - Lower checkbox (`id=17`, `cls=5` at `(490, 454, 16, 16)`): when enabled, restricts side selection to standard
    scenario sides.
- **`Personalities` modal dialog (`War3.RES` `Sec 138 / Blob 133`, `Sec 4 rec 129`, `620×460` `dlg_big` centered at
  `(10, 10)` in `640×480` screen space, 23 widgets):**
  - Opened by clicking an active side's personality label/hotspot on `SetupScr.pcx` when the Main Menu point limit
    is `≥ 1`.
  - **Structural layout (the implementation reads exact widget coordinates from `Sec 138 / Blob 133` at runtime;
    coordinates below are dialog-relative inside the `620×460` frame, add `(10, 10)` for `640×480` screen space):**
    - Top header banner (`id=2`, `cls=18`, `Personalities`) and three status labels (`cls=19` / `cls=18`): point
      limit readout on the upper-left (`id=23` at `(46, 74)`), side-specific header in the upper-center (`id=3`
      centered at `(309, 65)`), and spent-points counter (`id=8` label + `id=7` value at `(319..325, 90)`).
    - **Right-hand trait catalog:** scrollable list box (`id=5`, `cls=12`, `(326, 108, 224, 245)`) paired with a
      vertical scrollbar (`id=6`, `cls=14`, `(550, 107, 16, 247)`), displaying the 22 available traits with each
      trait's name, effect summary, and point cost.
    - **Left-hand chosen-trait slots:** 12 vertically stacked dynamic text rows (`id=11..22`, `cls=19`,
      left-aligned at `x = 36`, `y = 110..352` at `22 px` vertical stride) listing the traits currently added to
      this side.
    - **Bottom action buttons (`4 × cls=21` scroll buttons at `y = 382`):** `Cancel` (`id=1`, `(39, 382, 101, 33)`),
      `Delete` (`id=10`, `(182, 382, 101, 33)` — removes the highlighted trait from the side's list), `Add`
      (`id=9`, `(331, 382, 101, 33)` — adds the highlighted catalog trait if within the point limit), and `Okay`
      (`id=4`, `(463, 382, 101, 33)`).
  - **Complete 22-trait catalog and point costs (`Sagetext.tex`, confirmed against Wine screenshots `p1.png`,
    `p2.png`, `29b-personalities-added.png`; all 22 traits have positive point costs in `1..5` points):**
    1. **Army combat strength bonus** (3 tiers: `+1`, `+2`, `+3` strength): **1 pt**, **3 pt**, **5 pt**
       *(corrects the `2pt` visual reading on tier 2 in `S-M3-02`)*.
    2. **Army movement bonus** (3 tiers: `+3`, `+6`, `+9` movement points): **1 pt**, **2 pt**, **3 pt**.
    3. **Sight / view radius bonus** (2 tiers: `+2`, `+4` tiles): **1 pt**, **2 pt**.
    4. **Hero hire cost discount** (2 tiers: `40 %`, `80 %` discount): **1 pt**, **2 pt**.
    5. **Merchant item offer discount** (`80 %` discount): **1 pt**.
    6. **Mercenary hire cost discount** (2 tiers: `40 %`, `80 %` discount): **1 pt**, **2 pt**.
    7. **City unit production time reduction** (`-1` turn per unit): **4 pt**.
    8. **Unit hit-point bonus** (2 tiers: `+1`, `+2` hit points): **3 pt**, **5 pt**.
    9. **Per-city gold income bonus** (2 tiers: `+5`, `+15` gold per city): **1 pt**, **3 pt**.
    10. **Siege / engineering bonus** (2 tiers: `+2`, `+6` engineering): **1 pt**, **3 pt**.
    11. **Combat medal chance** (doubled chance of earning medals): **2 pt**.
    12. **Temple blessing** (all units start blessed): **2 pt**.
  - On `SetupScr.pcx`, a side with 0 traits displays the default no-trait label; a side with traits displays either
    the single trait's name or a total-point summary (`<N>pt` personality label).

### 2. Teams vs in-game alliances (`COUCH-COOP-PLAN` §11 Q9b)

- **No pre-game Team assignment exists anywhere in setup:** neither `SetupScr.pcx` (`Sec 11`), options-customisation dialog
  (`Sec 13`), city-setup dialog (`Sec 15`), army-setup dialog (`Sec 16`), nor `Sides` (`Sec 89` / `Sec 118`)
  has a team number or fixed-coalition selector.
- **Alliances are strictly in-game diplomatic states:** enabled by the `Diplomacy` checkbox in options-customisation dialog
  (`Sec 13 / Blob 8`, `id=30`) and managed during play via the diplomatic report (`Sec 92 / Blob 87`) and alliance
  offer dialog (`Sec 94 / Blob 89`).

### 3. Colour per side slot (`COUCH-COOP-PLAN` §11 Q9c)

- **Colour is fixed by the side slot position (`0..7`), NOT user-pickable:**
  - Across all 112 shipped scenarios in `SCENARIO/*/SIDES.DAT`, `RANDOM/Grass/SIDES*.DAT`, and `SetupScr.pcx`, each
    of the 8 player slots (`0..7`) carries a fixed slot colour (stored as the 9-byte banner/colour tag at record
    offset `+161` in `SIDES.DAT` and baked into the `SetupScr.pcx` panel border studs and `BUT_SETU.PCX` top
    gemstone orbs):
    - **Left column (`Slots 0..3`, top-to-bottom):**
      - Slot `0` (Top-Left): **White** (`Bwhite` in `110 / 110` populated Slot 0 records)
      - Slot `1` (2nd-Left): **Yellow** (`Byellow` in `101 / 102` populated Slot 1 records)
      - Slot `2` (3rd-Left): **Orange** (`Borange` in `92 / 93` populated Slot 2 records)
      - Slot `3` (Bottom-Left): **Red** (`Bred` in `103 / 105` populated Slot 3 records)
    - **Right column (`Slots 4..7`, top-to-bottom):**
      - Slot `4` (Top-Right): **Green** (`Bgreen` in `98 / 98` populated Slot 4 records)
      - Slot `5` (2nd-Right): **Blue** (`Bblue` in `94 / 94` populated Slot 5 records)
      - Slot `6` (3rd-Right): **Cyan / Light Blue** (`Bcyan` in `93 / 94` populated Slot 6 records)
      - Slot `7` (Bottom-Right): **Black** (`Bblack` in `110 / 111` populated Slot 7 records)
    - **Slot `8` (`Neutrals`):** empty colour tag (`''` in `112 / 112` scenarios).
  - **What the `Sides` chooser (top gemstone orb on a panel, `War3.RES` `Sec 89 / Blob 84`, `Sec 4 rec 80`,
    `350×442` `dlg_long` centered at `(145, 19)` in `640×480` screen space, 13 widgets) changes:** selecting a
    custom/template side from `RANDOM/Grass/Sides0..7.dat` (or editing it via `Sec 90 / Blob 85`, `620×460`, 61
    widgets) loads that side's **name, army production roster, hero types, and personality**, while the slot's
    **map/UI colour remains fixed to the panel slot (`0..7`)**.
  - **What shield-editor dialog (clicking a panel's shield emblem, `War3.RES` `Sec 10 / Blob 5`, `Sec 4 rec 5`,
    `620×460` `dlg_big` centered at `(10, 10)` in `640×480` screen space) changes:** lets the player customize the
    heraldic shield graphic (`PICTS/LRG_FLG.PCX`, `MED_FLG.PCX`, `SML_FLG.PCX` motif/overlay layers) without
    changing the slot's map colour.

### 4. Start options — Difficulty presets, Customize Options, City Setup, and Army Setup (`COUCH-COOP-PLAN` §11 Q9d)

- **5 Difficulty Presets on `SetupScr.pcx` (`Beginner`, `Intermediate`, `Advanced`, `Advanced` with hidden map,
  `Psycho`):** selecting a radio button loads a preset vector of rule/setup toggles (`DATA/OPTIONS.DAT` /
  `OPT101.DAT`), which the player can inspect or override via the options-customisation dialog (`Sec 13 / Blob 8`).
- **options-customisation dialog modal dialog (`War3.RES` `Sec 13 / Blob 8`, `Sec 4 rec 7`, `620×460` `dlg_big` centered at
  `(10, 10)` in `640×480` screen space, 58 widgets: `12 × cls=4`, `20 × cls=5`, `4 × cls=11`, `12 × cls=18`,
  `4 × cls=19`, `6 × cls=21`):**
  - **Structural grouping (matches `S-M3-02` and `S-M5-W3CP` F-12; the implementation reads exact widget rects from
    `Sec 13 / Blob 8` at runtime):**
    1. **Razing (`3 × cls=4` radio buttons):** no razing, raze on capture only, or raze at any time.
    2. **Viewing Options (`6 × cls=5` checkboxes):** enemy-move observation, ruin discovery visibility, stack
       inspection, city inspection, hidden unexplored map, and fog of war.
    3. **Neutral Cities (`3 × cls=4` / `cls=5` controls):** whether neutral cities actively produce/attack and
       whether neutral garrisons are weaker or stronger.
    4. **City Setup (`4 × cls=4` radio buttons + `1 × cls=11` slider + `2 × cls=5` capitol toggles + `1 × cls=21`
       `Customize` button):** chooses between scenario-defined cities, all cities pre-owned, one starting city per
       side, or custom per-side city counts; includes random-capitol vs player-chosen-capitol toggles and a
       `Customize` scroll button that opens city-setup dialog (`Sec 15 / Blob 10`).
    5. **Army Setup (`4 × cls=4` radio buttons + `1 × cls=11` slider + `1 × cls=21` `Customize` button):** chooses
       between scenario-defined armies, 1 unit per city, 1–4 units per city, or custom per-side army points;
       includes a `Customize` scroll button that opens army-setup dialog (`Sec 16 / Blob 11`).
    6. **Combat (`2 × cls=5` checkboxes + `1 × cls=11` slider + `1 × cls=21` `Combat` button):** combat advisor
       and city-damage toggles, a combat-dice randomness slider (`cls=11`), and a `Combat` scroll button that opens
       the combat-screen options dialog (`Sec 33 / Blob 28`, `520×375`, 25 widgets).
    7. **Game rules (`7 × cls=5` checkboxes):** `Diplomacy`, hidden ruins, `Quests`, `Spells`, `Merchants`,
       `Mercenaries`, and random turn order.
    8. **Movement & bottom bar (`1 × cls=11` slider + `2 × cls=5` checkboxes + `3 × cls=21` scroll buttons):**
       naval embark/disembark penalty slider (boat-penalty toggle), timed vectoring and human-vectoring restriction
       checkboxes, plus bottom `Preferences`, `Cancel`, and `Okay` scroll buttons.
  - *(Note: `War3.RES` `Sec 119 / Blob 114` (`Sec 4 rec 110`, `520×375`, 47 widgets) is a separate in-game
    read-only game-options summary dialog displaying the active match's rules with `Preferences` and `Done`
    buttons, not the pre-game options-customisation dialog editor.)*
- **city-setup dialog sub-dialog (`War3.RES` `Sec 15 / Blob 10`, `Sec 4 rec 8`, `520×375` `dlg_med` centered at
  `(60, 52)` in `640×480` screen space, 35 widgets: `8 × cls=5`, `8 × cls=11`, `1 × cls=18`, `16 × cls=19`,
  `2 × cls=21`):**
  - Contains 8 per-side rows (for Slots `0..7`), each pairing a random-capitol checkbox (`cls=5`) with a
    starting-city count slider (`cls=11`) and dynamic readout labels (`cls=19`), plus bottom `Cancel` and `Okay`
    scroll buttons (`cls=21`).
- **army-setup dialog sub-dialog (`War3.RES` `Sec 16 / Blob 11`, `Sec 4 rec 9`, `520×375` `dlg_med` centered at
  `(60, 52)` in `640×480` screen space, 27 widgets: `8 × cls=11`, `1 × cls=18`, `16 × cls=19`, `2 × cls=21`):**
  - Contains 8 per-side starting-army sliders (`cls=11` for Slots `0..7`) with dynamic readout labels (`cls=19`)
    and bottom `Cancel` and `Okay` scroll buttons (`cls=21`). Manual start-of-game unit placement uses the separate
    army-placement dialog (`War3.RES` `Sec 17 / Blob 12`, `Sec 4 rec 10`, `620×460` `dlg_apos` centered at
    `(10, 10)` in `640×480` screen space, 36 widgets).

### 5. `SIDES.DAT` (`9 × 452 = 4068 B`) fixed-offset record layout and per-side control fields (`COUCH-COOP-PLAN` §11 Q9e — supersedes `S-M4-01` / `S-M4-01d` / `S-M4-01e` `4 + 8 × 508` slicing)

- **Why `S-M4-01e` found no fixed-offset numeric fields under `4 + 8 × 508`:**
  - `S-M4-01` initially factored `4068 B` as `4 + 8 × 508`. In reality, **`4068 == 9 × 452` with no 4-byte file
    header**: **9 fixed 452-byte records**, where records `0..7` are the 8 player sides (`Slots 0..7`) and record
    `8` (offset `3616..4067`) is the 9th record for `Neutrals`.
  - Under the `4 + 8 × 508` slicing, slot `0`'s side name at file offset `+1..+3` was misread as a 4-byte file
    header, and each subsequent record `s` was sampled at `4 + 508·s = 452·s + (4 + 56·s)`, drifting by `+56`
    bytes per slot across variable-length NUL-terminated string buffers.
- **Verified fixed-offset layout of each 452-byte record across all 112 scenarios (`112 × 9 = 1008` records) and
  `RANDOM/Grass/SIDES*.DAT`:**
  - `+0` (`u8`): **active flag**, strictly in **`{0, 1}`** across all `1008 / 1008` records (`1` = active side in
    `575 / 896` player records and `112 / 112` Slot `8` neutral records; `0` = inactive unused-slot label in `321 / 896`
    player records).
  - `+1..+32` (`char[32]`): NUL-terminated **side name** (starts at `+1` in 100 % of populated records).
  - `+33..+160` (`char[128]`): NUL-terminated **side description** text buffer.
  - `+161..+169` (`char[9]`): NUL-terminated **shield / banner colour tag** (`Bwhite`, `Byellow`, `Borange`,
    `Bred`, `Bgreen`, `Bblue`, `Bcyan`, `Bblack` in Slots `0..7`; `""` in Slot `8`).
  - `+170..+205` (`4 × char[9]` at `+170, +179, +188, +197`): 4 fixed 9-byte **hero / flag tag slots**.
  - `+206` (`u16` LE): **army-type count** (`4..8` across all 575 active player slots; `0` in Slot `8` neutrals).
  - `+208` (`u16` LE): small integer in `{0, 1, 2, 3}` (`0` in 570 / 575 active player slots).
  - `+210` (`u16` LE): 4-value integer strictly in **`{0, 1, 2, 3}`** across all 1008 records. Over the **575
    active player slots** (`Slots 0..7`): `0` in **26**, `1` in **140**, `2` in **224**, `3` in **185** (and `2` in
    all 8 player slots of `RANDOM/Grass/SIDES*.DAT`; `0` in all `112 / 112` Slot `8` neutral records).
  - `+212` (`u16` LE): integer in `-1..7` (`0` in 495 / 575 active player slots).
  - `+214` (`u16` LE): constant **`0`** in `1008 / 1008` records.
  - `+216` (`i16` LE, `0xD8`): 4-value signed integer strictly in **`{-1, 0, 1, 2}`** across all 896 player records
    (`-2..0` in Slot `8`). Over the **575 active player slots** (`Slots 0..7`):
    - `-1` (`0xFFFF`): **125 / 575** active player slots (and `-1` in all 9 slots of `RANDOM/Grass/SIDES*.DAT` and
      `Randscen/Random/SIDES.DAT`).
    - `0`: **28 / 575** active player slots.
    - `1`: **35 / 575** active player slots.
    - `2`: **387 / 575** active player slots (**67.3 %**).
  - `+218..+223` (`3 × i16` LE): small signed integers (`-1..7`).
  - `+224..+226` (`3 × u8`): boolean flags, each strictly in **`{0, 1}`** across all 1008 records (`u8@224 == 1` in
    562 / 575 active player slots; `u8@225 == 1` in 569 / 575; `u8@226 == 1` in 38 / 575).
  - `+227` (`u8`): small byte (`0..7`).
  - `+228..+259` (`char[32]`): NUL-terminated **leader / title string** (repeats the side name in `RANDOM/Grass`).
  - `+260..+439` (`20 × char[9]` at `+260, +269, ..., +431`): **20 fixed 9-byte produced army-type tag slots**.
  - `+440..+448` (`char[9]`): trailing 9-byte tag slot (`"None"` or unit tag), followed by 3 tail bytes `+449..+451`.
- **Two candidate readings for the scenario-stored initial control / AI-level field (`(?)`):**
  - **Reading A (`i16@216` in `{-1, 0, 1, 2}`):** `-1` encodes `Human` (or template default in `RANDOM/Grass`) and
    `0, 1, 2` encode the three computer difficulty tiers (`Knight`, `Lord`, `Warlord`, with `2 = Warlord` in
    `387 / 575` active scenario slots).
  - **Reading B (`u16@210` in `{0, 1, 2, 3}`):** `0` encodes `Human` (`26 / 575` active slots) and `1, 2, 3` encode
    `Knight`, `Lord`, `Warlord` (`140, 224, 185` active slots; `2 = Lord` in `RANDOM/Grass`).
  - Furthermore, at runtime `W3.DAT` (`1812 B` in the install root, rewritten on exit) caches the last-played
    per-side setup levels across sessions. Pinning whether `i16@216` or `u16@210` is the scenario-editor's AI-level
    dropdown requires a 1-field scenario-editor save diff and remains **`(?)`**.

### 6. Remaining `(?)` after S-M4-02 / S-M3-02b / S-M3-02c

- Whether the scenario-authored per-side control/AI level in `SIDES.DAT` (`9 × 452 B`) is `i16@216` (`{-1, 0, 1, 2}`)
  or `u16@210` (`{0, 1, 2, 3}`), and the exact meanings of the companion numeric fields at `+208`, `+212`,
  `+218..+227`, and `+440..+451` `(?)`.
- Exact trigger in single-computer vs network play for the interrupt-game dialog (`War3.RES` `Sec 109 / Blob 104`,
  which has 8 per-side `Human` checkboxes) vs the resignation prompt (`Ctrl+G`) `(?)`.
- Exact trigger condition for the opponent surrender-offer dialog (`War3.RES` `Sec 108 / Blob 103`, `Mercy!`) `(?)`.
- Which subset of the 7 victory condition strings in `Sagetext.tex` is selectable via the `SetupScr.pcx` cycler
  (`id=79`) for each scenario and duration mode `(?)`.
- Internal byte offsets within `W3.DAT` (`1812 B`) that persist the last-used per-side control levels and Main
  Menu toggles across sessions `(?)`.
- Exact mapping of the 5 Difficulty Preset radio buttons (`Beginner`..`Psycho`) to the individual bytes of
  `DATA/OPTIONS.DAT` / `DATA/OPT101.DAT` `(?)`.


### P3-REWARD-MEASURE (2026-11-16, shipped-original evidence; GUI part blocked)

Black-box measurement of the `REWARD<i>.DAT` box mapping against the owner's shipped originals
(read-only Mac copy `~/warlords3-native-port-data/home-michael/Games/GOG/Warlords3-Frontier/`,
clean-room per LEGAL.md §4; no decompilation). VERIFIED from the shipped Campaign Editor
instructions (`Editors/Game Editor Instructions.txt` §Campaign Editor, "Rewards button"):

- **Granting side**: rewards go to "**the human player**" "upon successfully completing this
  episode" — one completing human side, not every earning side.
- **Magnitudes**: exactly **+1 strength, +1 hits, +1 view, +2 movement, −1 turn production time**
  (five documented kinds).
- **Box value semantics**: "placing a 2 in the Strength box means that **two separate unit types
  can be rewarded** with a +1 strength bonus" — the value counts rewardable unit types; which
  types (editor/reward-screen selection rule) stayed unmeasured.

New file evidence — all nine `u16` boxes are populated in the wild (DRAKDUM main campaign,
`u16` LE): `REWARD0.DAT = 2,1,2,0,0,1,1,0,0` · `REWARD1.DAT = 3,2,4,1,0,1,2,1,0` ·
`REWARD2.DAT = 4,1,2,3,5,2,2,2,1` (values `0..5`); the ten shipped campaigns carry `3..10`
`REWARD*.DAT` files each. So boxes `5..8` encode kinds beyond the five documented ones — the
box-INDEX→kind order for all 9 boxes remains `(?)`.

BLOCKED (not measured): the live GUI pass (Campaign Editor Rewards screen ↔ `REWARD<i>.DAT`
byte diff, plus in-game reward-screen unit-type selection). Reasons: the agent sandbox refused
the Wine prefix (`wine: '…' is not owned by you`), the Frontier install ships **no separate
editor exe** (editors live inside `Darklord.exe`, but the Campaign Editor Start-Menu shortcut
target is absent from this install), and the Claw SSH route rejected all configured keys on
2026-11-16. Prepared for the follow-up slice: full install copy (290 MB, MUSIC excluded) at
`/srv/storage/tmp/w3-reward-meas/` with `ddraw.ini` preset to `renderer=gdi, windowed=true`
(Xvfb `:79`, 800×600×16).


### Original `.SAV` savegame container (clean-room T1/T2 black-box diff, 2026-11-25)

Measured by binary diffing two clean-room Turn 1 vs Turn 2 save captures from `Drak-Dum Chapter 1`
(`orig_t1.SAV`, `397,624 B`, sha256 `c3569e3a…` vs `orig_t1orig_t2.SAV`, `397,338 B`, sha256 `acc943a3…`;
no disassembly of game binaries per `LEGAL.md` §4):

- **Header (`0x0000..0x0963`):**
  - `+0x0000` (`char[32]`): save title string (`"orig_t1"`, `"orig_t1orig_t2"`).
  - `+0x0020` (`char[32]`): save filename (`"orig_t1.SAV"`, `"orig_t1orig_t2.SAV"`).
  - `+0x0048` (`u32 LE`): format version/type tag (`3` in DLR 1.02).
  - `+0x0058` (`char[32]`): campaign tag (`"drakdum"` or empty).
  - `+0x093d` (`char[9]`): tileset theme tag (`"Fantasy"`).
  - `+0x0946` (`char[12]`): scenario folder tag (`"drakgate"`).
  - `+0x0952..+0x0963` (`18 B`): embedded `MAP.DAT` header (`u16` `map_w`, `map_h`, `map_stride`, `log2_stride`, `cell_count = stride*height`, `mini_h = 250`, `mini_w = 200`, `u32` pad — `100×125`, `stride=128` in `drakgate`).
- **Live map cell array (`0x0964`):** `cell_count * 10` bytes (`128 * 125 * 10 = 160,000 B`, ending at `0x27a64` in `drakgate`) matching `MAP.DAT` `0x500`-byte row stride with runtime fog/occupant mutations.
- **Embedded scenario tables + live Sides table (`sides_off` = `0x335f2` in `drakgate`):**
  - The Drak-Dum captures have `8 × 504 B` (`0x1f8 B` stride) live side records after the embedded scenario tables. Slots `0..6` are empire slots, followed by `01 01 01 00 "Neutrals\0"` at slot `7`.
  - The importer also accepts `9 × 504 B` tables with eight empire slots and Neutral at slot `8`. It validates the preceding player record headers and selects eight players when the first record is active or a city has owner ID `9` and at least one player is active. The eight-empire layout is covered by synthetic tests.
  - Per side record (`504 B`): `+0x00` `3×u8` active/alive/present flags (`01 01 01` when active), `+0x04` `char[32]` name, `+0x24` `char[128]` description, `+0xa4` `char[16]` shield tag, `+0xe0` `u16 LE` counter `(?)`, `+0xe4` `u32 LE` treasury gold (verified T1→T2: Gnolls `322→1323`, Dwarfs `221→242`, Orcs `150→164`, Lysea `125→132`, Giants `92→116`, Gorag `100→106`, Neutrals `100`).
- **Live Cities table (`neutral_record_off + 504 + 0x142` in both supported layouts, `0x346f4` in `drakgate`):**
  - `u16 LE city_count` (`42` in `drakgate`), followed by `city_count × 222 B` (`0xde B`) fixed-stride city records:
    `+0x00` `u16 x`, `+0x02` `u16 y`, `+0x04` `char[32]` name, `+0x24` `char[128]` desc, `+0xa4` `u8 defence`, `+0xa5` `u8 owner`, `+0xa7` `u8 income`, `+0xaa` `4 × char[9]` production slots (verified `"heavyinf"` → `"ogres"` at `Hig`).
  - City owner IDs are one-based for empires. ID `0` is accepted as Neutral in both layouts. ID `8` is Neutral for seven empires (verified across six T1→T2 captures) and is the eighth empire for eight empires, where ID `9` is Neutral.
- **Partial import.** The importer reads the header and map geometry, then maps side treasuries and city state onto the matching scenario. It removes conflicting scenario stacks at cities that changed owner and all scenario stacks at razed cities. The turn counter's location in the variable tail is unverified `(?)`. The session keeps its current turn. Army stacks, hero state, inventory, and active orders are also undecoded, and the CLI reports those missing parts.
