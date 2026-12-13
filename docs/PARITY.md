# Native parity and release gates

Reference: supplied Kurulum2 `TrafikOyunu.exe`, SHA-256 `3f03e29298bd58f03e2274f206a54d8ecbdb0bffd0d38bf353dffc6fb575ab97`. The PE imports oxGLODE's QuickStep and custom hinge correction. See [driving](re/DRIVING.md), [maps](re/MAPS.md), [actors](re/WORLD.md) and [rules](re/RULES.md) for addresses and confidence tags. Static recovery is not runtime equivalence.

| Area | Original evidence | Native baseline 02cd542 | Acceptance evidence still required |
|---|---|---|---|
| Startup and data | Delphi forms, CP1254, loose meshes, quiz bank, HG.vdd | Clean Linux build; 38 unit/data tests passed with v2. Xvfb selected llvmpipe GL, not Vulkan. | Real GPU presentations; invalid media must preserve existing installation |
| Physics | 0x4d5cf8: clamp 40 ms, accumulate ×7, solve 50 ms per 0.1; update joints **after** solve | ODE updates before solve; rear axes reset, unlike DLL 0x1001b900 which corrects rotation outside stops | Matched input traces, collision response, wheel position and spin, slopes, reset, memory and CPU under load |
| Player | Yaris radius .26; +X left, +Z forward; speed = magnitude ×10.8; target velocity, not a gearbox | Steering return, coast and joystick increments per draw | Compare timing at all display rates. Physical torque curves and gearing are not recovered parameters |
| Eğitim Sahası | 150 points / 240 s, sign questions | Scripted pass and retry paths exist | Repeat both with saved score/key reload |
| Kasaba | 350 / 600 s | Load/drive smoke | Complete and unlock Şehir, verify dialogue |
| Şehir | 450 / 600 s; train and barriers | Four position-only anchors correctly omitted; four actual medians missing height | Check closure and release, unlock final stage |
| Şehir Merkezi | 450 / 600 s; Logo-dependent result | Load/drive smoke | Pass with both Logo settings, check totals and result key |
| Otoban | Demo-only fifth map, outside four-stage totals | Pass indexes past campaign arrays | Pass/retry without changing campaign unlocks |
| Environment | TGLOXStaMesh city cepli and highway bar, world basis in maps.json | Only boxes installed; random trees missing | Collision and camera matches; uncertain billboard, bus, rail and water placements |
| Traffic | Route graph, signals, visibility-based spawning, priority routine 0x5390d0 | Distance bands; simplified priority, permanent emergency siren | Original visibility, priority table, overtaking, queues and long-run stability |
| Pedestrians | Reciprocal road/walk links, 2.8 m gate, .7 m spacing | Radial checks; repeated subset of models | Linked yields, penalties, animation and timed spawns |
| Education | Quiz 8 correct / 3 errors, sign and violation scores, Turkish report | Quiz, warnings and reports; incomplete retry, repeat-answer and save semantics | Full campaign, trigger boundary and cooldown traces; no independent stop-sign fine established |
| Audio/video | Speed-based pitch bands; vehicle horns; WAV narration, IV41 and MPEG | Player horn event lost, video seeks on decoder lead | Audibility, A/V sync, clip restarts and event timing |
| UI and input | VCL layout, mode 3 Yaris interior, chase camera | Logical 4:3, raw joystick, no calibrated wheel profiles | Matched views, Turkish text, remapping, pedals and hardware feedback |
| Rendering | Original GLScene; modern features separate | GL and Vulkan, ray shadows, clouds, relief, water, FSR 3.1.4 | Resize/lifetime validation; graphics profiles, HDR, lighting and separate real/generated frame measurements |
| Distribution | User-owned assets only | Arch-based packaging | ODE-free validated Jolt build, notices, clean installs on Arch/Fedora/Ubuntu and available GPU families |

**Şehir recovery (v2, static).** At `0x5011d8` slots 4, 6, 7, 9 branch to `0x501761`, which sets a position but neither attaches the physics manager (`0x4d8720`) nor creates a collider (`0x4d81b0`). They are not four missing obstacles. `0x502500` separately builds four 6×102 m medians from the slot positions, reading height at `0x502547` from slots 0–3 (`+0x9c`, set to 0.4 by `0x5013b4..0x5013c0`). The emulator recorded setter arguments without writing back `+0x9c`; the exported zero heights were wrong.

**Yaris under Wine (v2, runtime).** Two Talim runs from rest, facing +Z, with 3 s Up followed by F:
8.22 km/h at 1 s, 16.49–16.63 at 2 s, 25.05 at 3 s, 12.24–12.25 m to brake application,
2.65–2.69 m to stop in 0.63 s. Resting chassis Y 0.62231, hub Y 0.25994. Separate 4 s reverse
runs reached 28.18–28.23 km/h; a long forward run reached 98.36 before obstruction. These are sampled
values, not exact pass thresholds. `tto_drive_bench` uses an isolated runway, not an identical traffic scene.

## Native Jolt comparison

The matrix above describes the **pre-migration** baseline. Jolt 5.3.0 is now the default, with a 60 Hz gameplay
clock and four collision substeps at the default physics rate. The 60 Hz setting was closest to the recorded
3 s acceleration trial. Direct forward/reverse drive, tire friction, roll coupling and suspension travel are
derived models, not recovered gearbox data. ODE is an optional comparison build only.

- Runway, same input timing: 8.27, 16.69 and 25.12 km/h at 1, 2 and 3 s, 12.21 m before braking,
  2.53 m to stop in 0.62 s. Braking is still 12–16 cm shorter than the Wine trials. Peak reverse
  28.25 km/h; forward 98.43 km/h. Equal inputs do not imply equal traffic or identical collisions.
- Eleven scenarios at six display schedules (including a synthetic 317 Hz unpaced sample) gave identical
  histories within each solver/rate. The 30-minute Şehir runs used seed 7 and a stationary player. At
  120 Hz Jolt the mean update was 0.166 ms, max 0.410 ms on the test machine. The native queue rule
  lets a vehicle clear a walker it already obstructs; that tie-break is not established in the original.
- All five maps loaded and drove on the native build. The automated campaign checks exercise the actual
  score, answers, report, unlocks and save transitions with scripted selections. The packaged Vulkan
  campaign passed from the licence quiz through all four stages (161, 368, 451, 500 points) with
  seed 3 and sign attempts every 2 s in stage four. A 5 s cadence instead ended below the target in
  traffic. This demonstrates a playable route, not that all junctions or placements match Windows.
- GL and Vulkan each passed 69 runtime checks with each solver on an RX 7900 XTX. Classic, Enhanced,
  RT and Ultra were exercised separately. Presentation counters measure application throughput, not
  physical monitor refresh. Audio was mixed into a dummy output; this does not prove subjective sync or
  audibility. Physical wheel feedback, HDR display output and other GPU vendors need hardware checks.

Do not publish a stable build on the strength of automated checks alone.
