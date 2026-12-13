# Testing

```sh
cmake -S . -B build -G Ninja && ninja -C build
cd build && ctest --output-on-failure                     # unit tests; data and playthrough tests skip
TTO_GAME_DIR="/path/to/Toyota Trafik Oyunu v2" xvfb-run -a -s "-screen 0 1280x1024x24" ctest --output-on-failure
```

## Solver comparison and in-game diagnostics

Set `TTO_GAME_DIR` to an installed game. Run from the project root with a display and a fresh result path:

```sh
build/toyota-trafik --physics=jolt --renderer vulkan --self-test jolt.json
build/toyota-trafik --physics=ode --renderer gl --self-test ode.json
build/tto_drive_bench --scenario straight --fps all --csv straight.csv
build/tto_drive_bench --scenario city --city-seconds 600 --csv traffic.csv
```

Self-test creates a temporary profile. It uses real quiz answers and sign picking with a test camera, places a traffic
vehicle for the crash check, and submits frames at checkpoints. A pass is not proof that a player can drive every
route. With SDL's dummy audio device the queue test verifies sample consumption, not audible output. The Vulkan
tests require a presentable Vulkan device. Xvfb alone may only support OpenGL; use a hardware-backed compositor
for Vulkan. For private Wayland runs set `SDL_VIDEO_DRIVER=wayland` and unset `DISPLAY`.

`--record inputs.txt` and `--replay inputs.txt` operate on driving controls at 60 Hz, not menu choices.
Use the same `--seed`, `--fixed-step` and `--script` for matching map loads and questions. Keep separate
`--save` directories. `--telemetry run.jsonl` records the player, wheels, traffic commands, routes, mission state,
light bits (red=1, yellow=2, green=4), body counts and previous render counters. Compute native and generated
presentation rates independently from counter differences over `realNs`. `gameTickMs` includes gameplay and audio;
it is not pure solver time. Diagnostics add CPU and I/O overhead.

`--save-tuning stock.json` writes unit multipliers. Edit torque, spring, damping, grip or steering (0.25–4)
and run `--physics=jolt --tuning stock.json`. These adjust the derived controller, never original files.
Recordings, tuning exports, telemetry and self-test results require new output paths.

## Unit tests (`tto_tests`, GoogleTest)

| Suite | Covers |
|---|---|
| Tds | 3DS chunks, materials, UVs, smoothing normals; truncation sweep, bad chunk, out-of-range face index |
| Smd | bones, frames, triangles grouped by texture; malformed lines |
| Vdd | nesting, lists, comma decimals, CP1254; bad indentation, missing `=` |
| SoruBank | record layout, CP1254, overlong strings, truncation sweep |
| UserData | 271-byte profile round trip, truncated file, score key |
| Dfm | TPF0 values (int, string, set, binary, bool), glyph extraction, truncation sweep, bad PE |
| Rules / Quiz | penalty/bonus values, messages, report counters, school-bus reset quirk; quiz pass/fail rules, Ehliyet-only pool, no immediate repeat |
| Vehicle | input ramps and clamps, forward = +Z on ground, positive steer turns right (ODE car) |
| MapData | `data/maps.json` loads |
| Import | setup-folder and archive import: v2 tree preferred over v1, only the game tree extracted, `..` entries rejected, failed import keeps the previous one |
| RealData (needs `TTO_GAME_DIR`) | 71+79 questions, HG.vdd, all 178 real 3DS files parse, real TGIRISFORM/TFORMOYUN forms |

## Playthrough tests (need `TTO_GAME_DIR` and an X display; exit 77 = skipped)

`tests/run_playthrough.sh` runs the real binary with `--fixed-step --seed 3 --script`. Screenshots and logs go to
`build/playthrough/<name>/`.

| Script | Path |
|---|---|
| `talim_playthrough` | title → help → new driver → licence quiz (8 correct) → map select → loader → Eğitim Sahası → drive → sign question answered (+40) → 240 s time-out → report → ENTER → map continues |
| `talim_pass` | same start, then autopilot driving with sign answers until ≥ 150 points → F4 → "Tebrikler" menu question → unlock map 2 → report → Kasaba loads |
| `playlist_editor` | main menu → Müzik Listesi → add/reorder/remove tracks → Kaydet → `<save>/playlist.m3u` |
| `map1`..`map5` | each map loads and drives 8 s via autopilot |
| `map3_gl` | map 3 on the OpenGL fallback (`--renderer gl`) |
| `talim_fsr_framegen` | `talim_playthrough` with `--fsr balanced --framegen` (Vulkan, ray tracing on) |

`tto_tests` also runs `World.*` (train/crossings, spawners, sirens, take-over on the shipped `maps.json`, no game
files) and `Smd.PoseSkinsVerticesByBoneName`. The Vulkan paths were run clean under
`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` (talim playthrough with RT, FSR and frame generation).

Script commands are documented at the top of `App::load_script` (`src/app/app.cpp`). `autodrive` only presses
the arrow keys and drives through the normal physics and rules.

## Comparison with the original

The original was run under Wine with the same path (`work/runs/recover_verified/`, private). Its report text, HUD
layout and menu layout served as references. The fonts differ (Noto instead of MS Sans Serif).
See [parity evidence](PARITY.md) for measured driving targets and remaining comparison gaps.

## Legal check before publishing

```sh
git ls-files | grep -iE '\.(exe|dll|msi|cab|3ds|smd|jpg|bmp|gif|wav|mp3|avi|mpg|dat|vdd)$'   # must print nothing
```
