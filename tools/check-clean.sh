#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Fails if tracked files include game data, binaries or decompiler output (LEGAL.md §5).
set -eu
bad=$(git ls-files | grep -iE '\.(exe|dll|pcx|ogg|wav|smk|res|w3c|dat|rul|bmp|sav|eml|arm|itm|her|cit|pgs|flg|rar|zip|gog|snap|gzf)$|(^|/)gamedata/|(^|/)rea/' || true)
# images: only the shipped VIM1S cover (original Pixellab art, packaging/vim1s/SPEC) may be tracked
img=$(git ls-files | grep -iE '\.(png|jpe?g|avif|webp|gif|tga|ico)$' | grep -vxF 'packaging/vim1s/cover.png' || true)
big=$(git ls-files -z | xargs -0 -r du -k 2>/dev/null | awk '$1>1024{print $2}')
# decompiler artefacts in tracked non-doc files (docs may name the patterns)
dec=$(git ls-files -z | grep -zvE '(\.md|^tools/check-clean\.sh)$' | xargs -0 -r grep -lIE '\bFUN_[0-9a-fA-F]{6,}|\bDAT_00[0-9a-fA-F]+|\bundefined[1248]\b|__thiscall' 2>/dev/null || true)
if [ -n "$bad$img$big$dec" ]; then echo "check-clean: forbidden, oversized or decompiler-derived files:"; echo "$bad"; echo "$img"; echo "$big"; echo "$dec"; exit 1; fi
echo "check-clean: OK"
