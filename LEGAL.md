# Legal notes — realmrun

**Not legal advice.** This file summarises how the project stays clean.

1. **What this is.** realmrun is an independent, unofficial, clean-room engine written from scratch in C11/SDL2.
   It is not affiliated with, endorsed by or sponsored by the original developer, publisher, any rights holder or
   any store. All trademarks belong to their respective owners and are used only to describe compatibility.
2. **Licences.** Source code: GPL-3.0-or-later (`LICENSE`). Documentation: CC BY 4.0 (`LICENSE-docs`).
   Bundled third-party tools are listed with their licences in `THIRD-PARTY-NOTICES.txt` (for example
   *innoextract*, zlib licence, used only to unpack the user's own installer).
3. **Clean-room approach.** realmrun contains no original code. Behaviour is implemented from our own written
   format descriptions (`docs/FORMATS.md`) and black-box observation of a lawfully owned copy. No disassembly or
   decompiler output is committed, and no original rule values are copied.
4. **Observed data.** Only facts (file layouts, field meanings, hashes, formulas described in prose) are
   recorded. Where a value is unknown, realmrun uses clearly marked engine-own placeholders.
5. **No game assets.** This repository and every release archive contain **no** original game data,
   executables, art, music, video, text or branding (`tools/check-clean.sh` enforces this). Players supply their
   own legally obtained copy of Warlords III: Darklords Rising; the installers can unpack the user's own GOG
   offline installer on their machine. The two campaign portraits shipped under `share/campaign_art/` are our own
   original artwork.
6. **Mods.** realmrun bundles no third-party mod files. The *Warlords III Code Patch by trixy* fixes are
   re-implemented natively with the author's written permission (`docs/legal/`).
