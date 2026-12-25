# Credits (spec for the in-game credits screen and the README)

The in-game credits screen (main menu → Credits, and the settings screen "About" line) shows these entries in this
order. Wording in **bold** is required by a permission and must not be changed or translated.

| # | entry | link | why / source |
|---|---|---|---|
| 1 | realmrun – unofficial native engine, contributors per git history | repository URL (once public) | project |
| 2 | **Warlords III Code Patch by trixy** – fixes and tweaks reimplemented natively | https://www.moddb.com/mods/warlords-iii-code-patch | condition of the 2026-10-30 permission, `docs/legal/trixy-W3CP-permission-2026-10-30.md` |
| 3 | Mod authors of the default set (Frontier – PlanewalkerTanthos; The Huge Wars / The Elves Return – Stephen Hand) | official pages per `docs/MODS.md` | credit offered in the outreach drafts; final wording after their replies (LEGAL §6 Q8) |
| 4 | Warlords III: Darklords Rising © Strategic Studies Group – "Warlords" is a trademark of its owner; realmrun is not affiliated | – | LEGAL §8 / README disclaimer |
| 5 | Third-party libraries: SDL2 (zlib), optional SDL2_ttf (zlib), libvorbis / libogg (BSD-3-Clause), optional FFmpeg (LGPL-2.1+), SDL_GameControllerDB (zlib) | upstream pages | licence notices (LEGAL §2, THIRD-PARTY-NOTICES.txt) |
| 6 | Liberation Sans (metric-compatible Arial substitute) – © Red Hat, SIL OFL 1.1 | https://github.com/liberationfonts | T-M3-04a font layer: the game references "Arial" but does not ship it (S-M3-01); the optional SDL_ttf backend substitutes Liberation Sans, located on the system at runtime |

Rules: plain text, no original game art or fonts; scrollable list; links shown as text (the engine opens no
network connection). Entry 2 is also shown on the settings screen next to `codepatch_fixes`
(`docs/settings-inventory.md` §"realmrun settings screen – credit") and in `README.md` §Credits.

Fonts (T-M3-04a). No font files are committed to this repo. The user's display font (`UNCIAL.TTF`, per
MASTER-PLAN T-M3-04) is loaded from the user's own install at runtime. Where the game references "Arial" — a
font it does not ship (S-M3-01) — the optional SDL_ttf backend substitutes the metric-compatible **Liberation
Sans** (SIL OFL 1.1, entry 6 above), located on the system at runtime; bundling it at install time is deferred.
The pure-C fixed-cell fallback font used for CI / headless runs reproduces no real glyph shapes.
