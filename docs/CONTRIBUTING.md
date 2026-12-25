# Contributing

## Licence headers (SPDX)
- C, shell and CMake files start with:
  ```
  SPDX-License-Identifier: GPL-3.0-or-later
  ```
  as the first line of the file's existing top comment (e.g. after `#!/bin/sh`, or as the first line of
  a `/* ... */` or `#` comment block).
- Docs (`.md` and anything under `docs/`) are licensed CC BY 4.0 as a whole (see `LICENSE-docs`, README
  "Licence" section) and do not need a per-file SPDX line.

## Before every commit
Run, in order, from the repo root:
```
sh tools/check-clean.sh
sh tools/ci-local.sh
```
Both must pass. `check-clean.sh` guards the legal/clean-room rules (LEGAL.md §5); `ci-local.sh` mirrors
`.github/workflows/ci.yml` while GitHub Actions is billing-blocked (see docs/HANDOVER.md).

## Clean-room rules
See `LEGAL.md` §3–§5 and `docs/MASTER-PLAN.md` §5: never paste or transliterate original/decompiled code;
research facts only in `docs/FORMATS.md` and `docs/research/`; implementation never opens `gamedata/`.
