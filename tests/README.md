# Recompiler regressions

These tests construct small ELF files from synthetic instructions and need no
game data. Build the recompiler and run them from the repository root:

```sh
cmake -S . -B build/tools -DCMAKE_BUILD_TYPE=Release
cmake --build build/tools --target eerecomp
python3 tests/analysis_tailcall.py
python3 tests/analysis_ctor_table.py
python3 tests/overlay_constructors.py
python3 tests/elf_bss.py
python3 tests/codegen_fallthrough.py
```

Each script accepts `--recompiler /path/to/eerecomp` to check another build.
The fallthrough test also uses `clang++` or `g++` from `PATH` to check that the
generated C++ compiles.

# Runtime tests

The `*_test.cpp` files link the native runtime and need no game data either.
`spu2_mix_test.cpp` checks that core 1's gates and volumes apply to core 0, and
`spu2_effects_test.cpp` the delays and levels of the reverb, the noise, pitch
modulation and fades. `vu_exact_test.cpp` compares the four-lane arithmetic of
vector unit 0 with the scalar functions bit for bit. `vu_clip_flag_test.cpp` checks which clip result a VU instruction sees,
`memory_card_test.cpp` that saves reach the card's file whole and that a card is
read again after a state is loaded, and `console_clock_test.cpp` that the date the game
reads changes at midnight in Japan, by which the console's clock runs. `gs_readback_test.cpp` reads pictures back from
the GS and saves its state, a second time with `PS2_NO_SUSPEND=1`, where the
drawing thread may not wait for the GPU, as in a browser without JSPI.
`gs_batches_test.cpp` draws random batches with the pipelines that have a batch's
settings built in and without them, and compares the GS memory:

```sh
cmake -S . -B build/tests -DCMAKE_BUILD_TYPE=Release -DPS2_BUILD_TESTS=ON
cmake --build build/tests
ctest --test-dir build/tests
```

To check that the browser plays a game as the native build does, run the same saved
state, `--frames` and `--press` list in both with `PS2_DUMP=<file>` and compare the
files, which hold the memory of the EE, the IOP and the sound chip. Give the page
`PS2_DISC_EXACT=1` in its address: a disc read then takes the same emulated time in
both, rather than longer when the data has to be fetched first.

# Web page

`web_audio_output_test.js` plays the page's sound output against games that run at
full speed, stall, or cannot keep up, and checks that there are no gaps, no
clicks and the right pitch. It needs only Node.

`web_worker_test.mjs` asks the Cloudflare Worker of a deployed build for its files and
checks which compressed copy is sent and what the browser may keep. It needs only
Node.

`web_disc_source_test.js` loads the disc reader of `web/shell.html` in headless
Chromium and opens ISOs, raw BIN images, stored, deflated and Zip64 `.zip`
archives and `.gz` files made on the spot, plus damaged and unsupported ones.
It also builds small ISO 9660 images with a `SYSTEM.CNF` and checks that the
page reads the boot executable from them, locally and over Range requests, and
turns away another game, another release and a disc missing the file.
It needs Node, Python 3 and Playwright with Chromium, and no game data:

```sh
node tests/web_audio_output_test.js
node tests/web_worker_test.mjs
node tests/web_disc_source_test.js
```
