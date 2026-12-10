# Warlords III Code Patch (W3CP) — permission and credit

The author of the **Warlords III Code Patch**, *trixy* (ModDB: https://www.moddb.com/mods/warlords-iii-code-patch),
granted the project owner written permission (e-mail, 2026-10-30) to use the patch's ideas and fixes in
other software. The grant, quoted verbatim from that e-mail, reads:

> The purpose of the W3CP is to be easily tweakable and repurposed for inclusion in any other mods. […] So I
> grant you any right to use the patch in any non-malicious activities (use, modify, repurpose, include in your
> products, disassemble, etc), I do not take responsibility for any malicious activities it can be used in, and
> you are requested to include a credit to the Warlords III Code Patch by trixy.

## What this means for realmrun
- The patch itself (two DLLs that patch the original `Darklord.exe` in memory) is **never shipped or fetched**.
  Its fixes are **re-implemented natively** in realmrun (on by default; `codepatch_fixes = off` disables them).
- Required credit, unchanged in every language: **"Warlords III Code Patch by trixy"**, linked to the ModDB page
  above — shown in the README, the settings screen and the in-game credits.
- The permission covers the patch only, not the original game.
