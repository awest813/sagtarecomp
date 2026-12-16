# Recompiler regressions

These tests construct small ELF files from synthetic instructions and need no
game data. Build the recompiler and run them from the repository root:

```sh
cmake -S . -B build/tools -DCMAKE_BUILD_TYPE=Release
cmake --build build/tools --target eerecomp
python3 tests/analysis_tailcall.py
python3 tests/analysis_ctor_table.py
python3 tests/elf_bss.py
python3 tests/codegen_fallthrough.py
```

Each script accepts `--recompiler /path/to/eerecomp` to check another build.
The fallthrough test also uses `clang++` or `g++` from `PATH` to check that the
generated C++ compiles.

# Launcher disc reader

`web_disc_source_test.js` loads the disc reader of `web/shell.html` in headless
Chromium and opens ISOs, raw BIN images, stored, deflated and Zip64 `.zip`
archives and `.gz` files made on the spot, plus damaged and unsupported ones.
It also builds small ISO 9660 images with a `SYSTEM.CNF` and checks that the
page reads the boot executable from them, locally and over Range requests, and
turns away another game, another release and a disc missing the file.
It needs Node, Python 3 and Playwright with Chromium, and no game data:

```sh
node tests/web_disc_source_test.js
```
