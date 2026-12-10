# Contributing to realmrun

Bug reports, fixes and ports are welcome. Please keep the project **clean-room**:

- Never add original game data, executables, art, music, video, text, branding or decompiler/disassembly output.
  `sh tools/check-clean.sh` must pass (it runs in CI).
- Describe file formats and rules as facts in `docs/FORMATS.md`; implement from those notes and from black-box
  observation of a lawfully owned copy.
- Code is C11, SDL2-based, `-Wall -Wextra -Werror` clean. Run the test suite before sending a pull request:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build && ctest --test-dir build --output-on-failure
```

- Sanitizer runs (`-fsanitize=address,undefined`) are expected to stay green.
- By contributing you agree your contribution is licensed under GPL-3.0-or-later (code) / CC BY 4.0 (docs).
