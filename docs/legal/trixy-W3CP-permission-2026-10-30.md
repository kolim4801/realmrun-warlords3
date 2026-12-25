# Warlords III Code Patch (W3CP) – written permission from its author (2026-10-30)

**Status: permission on file.** Grantor: trixied / trixy, author of the Warlords III Code Patch
(ModDB: https://www.moddb.com/mods/warlords-iii-code-patch, member page https://www.moddb.com/members/trixied),
writing from `qwm.fur@gmail.com` (the contact address published in the patch's own README, section VII).
Grantee: Ziji (project owner, realmrun). Channel: e-mail. The full thread is archived privately by the owner;
this file keeps only what is needed to evidence the grant. Request and our reply are summarised, the grant
itself is quoted verbatim.

## Request (Ziji, 2026-10-30 10:08 Europe/Vienna) – summary
Asked for a written OK to include the W3CP fixes and tweaks **by default** in realmrun (unofficial,
non-commercial native Linux engine; no original game files or code; players bring their own files,
hash-checked), either by installing the patch or by re-implementing the fixes. Offered credit in the README,
the settings screen and the in-game credits with a link to the ModDB page, and a website write-up with links
to the download page and mirrors. (Draft: `docs/outreach/code-patch-trixied.md`.)

## Grant (trixy, 2026-10-30 16:39 Europe/Vienna) – verbatim
> Hi, Michael!
>
> OK
>
> The purpose of the W3CP is to be easily tweakable and repurposed for inclusion in any other mods. I even considered including some form of MIT-like license for this specific use-case but I didn't think the game is that popular for this case to ever happen. So I grant you any right to use the patch in any non-malicious activities (use, modify, repurpose, include in your products, disassemble, etc), I do not take responsibility for any malicious activities it can be used in, and you are requested to include a credit to the Warlords III Code Patch by trixy.
>
> About the details. The W3CP is what its name states - the code patch. It's implemented as two DLLs, and it patches the Darklord.exe for those tweaks to work. Sadly, you can't install it on your linux engine and expect it to do wonders. Any tweak you desire you will have to reimplement in your engine code. If you need specifics feel free to write. I can't guarantee to have an answer for every single question but I'll try to clear things where I can.

## Reply (Ziji, 2026-10-30 18:05 Europe/Vienna) – summary
Thanked trixy; confirmed the credit "Warlords III Code Patch by trixy" (README, settings screen, in-game
credits, ModDB link) and that the fixes are reimplemented natively.

## What this permits (project reading – not legal advice)
- Scope: any non-malicious use of the patch – use, modify, repurpose, include in our products, **disassemble**.
  No warranty or responsibility from the author.
- realmrun cannot load the patch (two DLLs that patch `Darklord.exe` in memory), so every fix is
  **reimplemented natively** in `src/game/fixes/` (spec: `docs/FORMATS.md` §"Warlords III Code Patch fix spec
  (S-M5-W3CP)"). The patch files are still **never shipped or fetched** (they target the original exe and
  would be useless here; LEGAL §2).
- Disassembly of the patch DLLs/`.bin` is allowed by the author; in this project it stays a **spec-side**
  activity (LEGAL §4, D-012): raw output only in gitignored `gamedata/rea/`, the repo gets written facts only.
  This grant does **not** cover the original game's `Darklord.exe`; decompiling that stays governed by
  LEGAL §6 Q1.

## Obligation – credit (required, exact wording)
**"Warlords III Code Patch by trixy"**, linked to https://www.moddb.com/mods/warlords-iii-code-patch, in:
1. `README.md` (section "Credits"),
2. the settings screen, next to the `codepatch_fixes` switch (`docs/settings-inventory.md` §"realmrun settings
   screen – credit"),
3. the in-game credits screen (`docs/CREDITS.md`).
Keep the wording unchanged in every language; it may be preceded by a short description of what was reimplemented.

## Contact
trixy offered to answer technical questions about specific tweaks (no guarantee). Any future questions go only
through Ziji's own mail account; no bot sends anything. The former open questions (Q1..Q7) in `docs/FORMATS.md`
§S-M5-W3CP were all resolved directly from the patch binaries in §"W3CP details resolved from the patch
(S-M5-W3CP-b)" under the disassembly permission above, so no mail to trixy is needed.
