# Architecture and recovery strategy

## Options considered

| Option | Evidence | Verdict |
|---|---|---|
| A. Repair the original | The defects are environmental: missing Indeo 4.1 decoder, CP1254 text, an 800×600 exclusive mode switch. A copy-only transcode plus a Wine prefix runs the full game (`FAILURE_ANALYSIS.md`). | **Done** as `scripts/wine_recover.sh`, kept as the reference oracle. It still depends on Windows emulation and an obsolete GL/MCI stack, so it is not the long-term target. |
| B. Re-implement platform dependencies (GLScene/VCL/MCI/ODE DLL shims) | Game logic is in a 2.2 MB Delphi executable tied to the VCL message loop and GLScene objects. Shimming them natively means re-implementing Delphi VCL + GLScene. | Rejected: larger and less maintainable than C. |
| C. Re-implement the engine using the original data | All assets are loose standard or simple files (3DS, SMD, JPG/BMP, WAV/MP3, VDD, fixed records). Game rules, physics constants, HUD and map layout were recovered by disassembly and emulation (`re/*.md`). | **Chosen** for the native port. |
| D. Clean-room replacement | Not needed: the original assets are usable. | — |

## Native program

The program uses C++26 where supported (C++23 fallback), built with CMake + Ninja. The renderer is an immediate-mode interface (`render/renderer.hpp`)
with two backends, selected at start (`--renderer auto|vulkan|gl`):

- **Vulkan 1.3** (default, `render/vk.cpp`): dynamic rendering, bindless textures, 4× MSAA. Draw calls are recorded
  and replayed at `end_window`, so each frame can build a TLAS from its own instances first. Optional extras the
  original never had: **ray-traced sun shadows** (`VK_KHR_ray_query`, F9), **AMD FSR 3.1.4 upscaling** (`--fsr`, F10)
  with per-object motion vectors (`DrawOpts::id`), and **FSR 3.1.4 frame generation** (`--framegen`, F8), which
  presents an interpolated frame (with the current HUD) before every rendered one. FSR comes from the vendored
  FidelityFX SDK v1.1.4 subset (`third_party/FidelityFX-SDK`, MIT) and the `render/fsr.*` wrapper, both taken from
  the IKV Linux port; shaders are compiled by `tools/ffx_fsr3_blobs.py` with glslc.
- **OpenGL 3.3 core** (`render/gl.cpp`): fallback when Vulkan is missing; same look without the Vulkan extras.

Both backends share `render/shaders/water.glsl` (animated sea) and `render/shaders/enhanced.glsl` (enhanced graphics,
F7 / `--no-enhanced`: a raymarched cloud layer composited in the sky pass, and parallax occlusion mapping on the
surfaces `Renderer::upload` tags with `GpuMesh::Draw::relief`); the OpenGL backend embeds them as generated strings.

Default output keeps the original look (no FSR, no frame generation) except for the enhanced graphics; ray-traced
shadows are on when supported and can be switched off with `--no-rt`.

```
src/core      fs (case-insensitive Windows paths, CP1254), log
src/formats   3DS, SMD, Delphi DFM/PE resources            ┐
src/data      HG.vdd, SoruBank, UserData, maps.json, validator ├─ tto_core (no SDL/GL; unit-tested)
src/game      Jolt and optional ODE, traffic sim, map actors (world.cpp), rules, quiz ┘
src/render    Renderer interface, Vulkan (+RT, FSR 3.1.4) and OpenGL backends, images (stb), text (SDL3_ttf)
src/platform  audio (SDL3 streams, mpg123), video (FFmpeg: Indeo 4.1 intro, MPEG-1 cutscenes)
src/app       App lifecycle + script runner, menu (TGirisForm), game (TFormOyun), scene drawing
```

- **Data ownership:** user-visible texts, menu layout, button glyphs and captions come from the user's own
  `TrafikOyunu.exe` (DFM resources and string literals at recovered addresses; `ExeStrings`, `parse_dfm`), with
  built-in fallbacks. Only numeric map layout data recovered from code is shipped (`data/maps.json`).
- **Physics:** `Sim` owns a world and its vehicle pool. ODE advances 70 × 0.05 seconds per wall second.
  Jolt advances the same 3.5 simulation seconds using 60, 120 or 240 updates and 240 collision substeps per wall second.
  Both apply motor targets after the solve. Jolt's worker callbacks queue impacts until the main thread rejoins.
  The original uses velocity motors; Jolt's direct-drive controller, tire curves and anti-roll settings are derived.
  ODE corrects rear steering by rotating the wheel around axis 1, following oxGLODE.dll `0x1001b900`.
- **Timing:** the HUD clock counts simulated seconds and stops while paused, as the original's `TimerFPS` does.
  `--fixed-step` makes runs deterministic for tests.
- **Coordinates:** the HUD uses an 800×600 canvas and the menu 1024×768, letterboxed into any window size.
  Wider windows extend the 3D scene horizontally without changing vertical FOV or stretching the HUD.
- **Saves:** `UserData.dat` uses the identical 271-byte layout in `$XDG_DATA_HOME/toyota-trafik`, written atomically
  (temporary file + rename).
- **Testability:** the script runner drives the real input handlers (clicks, keys, autopilot via arrow keys). It is
  used by ctest playthroughs.
