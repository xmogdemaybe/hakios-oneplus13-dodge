# OnePlus 13 (`dodge`, SM8750) Engineering Plan

This roadmap tracks verified milestones and prioritized next steps for the OnePlus 13 (`dodge`, SM8750) iOS 26.6.2 (`23G90`) port in `hakios-xnu-kernel`. For current hardware bring-up status see [dodge-status.md](dodge-status.md), and for repository rules see [../AGENTS.md](../AGENTS.md).

## Completed (P0)

- **`arm64e` CPUID reporting (`3b6ea9ef`):** Reports `CPU_ARCH_ARMv8E` by default with an `arm64e=0` fallback for compatibility.
- **IOKit backlight service (`1b54dd33`):** Adds `MiniAppleARMBacklight` and forwards `IOMFBBrightnessLevel` to the board DCS backlight driver.
- **Framebuffer module split (`4699f0d2`):** Splits `MiniIOMobileFramebuffer.cpp` into 4 focused `.inc` files to stay maintainable and under the size budget.
- **SM8750 TSENS v2 and SCMI 4.0 cap (`f99fc9c3`):** Adds SM8750 TSENS v2 thermal zone reporting and SCMI 4.0 performance capping via `scmi_perf=2 scmi_perf_mhz=2500 thermal=2`.
- **Direct zero-copy scanout (`2f5e81c8`):** Adds `dodge_direct=1/2` zero-copy display scanout bypassing redundant framebuffer copies.
- **Symmetric Status Bar alignment (`6b976539`):** Replaces the inactive CenterX constraint in DynamicSplit `SquishyLayout` horizontal regions with leading and trailing anchors pinned at `+/- 30.0 pt`, verified visually and via `ios26_sb_fix_v4.log` (`12` `applied#`, `0` skips/crashes, clean quiesce).

## P1 — Functional & UI Bugs

- **Phantom home-exit gesture:** Investigate unintended exits to the Home Screen during normal touch interaction by auditing `EDGE_BOTTOM` handling in `userland/userland/src/inject.c` and touch classification (`cls`) in `drivers/board/synaptics.c`, together with spontaneous app minimization symptoms.
- **`Stripe` wallpaper Lock Screen crop/offset:** Fix `components/wallpaper/inject_wallpaper.m` so `renderInContext:` accounts for layer transforms instead of cropping to model-layer `bounds` and stops permanently hiding `CAShapeLayer` instances.
- **Empty Control Center:** Diagnose why Control Center opens empty on `23G90` and verify whether missing modules, pruned assets, or Metal/AIR rendering failures are responsible.
- **Alert slider / Settings bell UI race:** Fix the race condition where toggling the physical alert slider back to Ring while Settings is animating a prior Silent transition allows the delayed animation to overwrite the final state.

## P2 — Power, Thermals & 60 FPS Pacing

- **Dynamic `cpufreq` governor:** Layer a dynamic frequency governor on top of `scmi_perf.c` with load/touch boost, idle drop-down, and battery thermal capping rather than holding a static frequency cap.
- **Screen-off power transition:** Implement `kFBMethodRequestPowerChange` (selector 12) for clean screen-off handling and verify `dd_restore()` and `dodge_refresh_restore()` sequencing on wake.
- **End-to-end 60 FPS frame-pacing audit:** Profile Metal command submission, direct scanout timing, and shader compilation stalls to stabilize frame delivery at a consistent 60 FPS.

## P3 — Targeted Architectural Refactors (Audit-First, Responsibility-Based)

Legacy files over `1200` lines MUST follow the mandatory **Audit -> Plan -> Migrate -> Verify** workflow in a dedicated commit separate from behavioral fixes. Current top active candidates are listed below with exact line counts:

| File | Lines | Scope |
| --- | ---: | --- |
| `components/metal/plugin/plugin/HakiosMetalCA.m` | 11920 | CoreAnimation Metal plugin |
| `components/metal/tools/mesa/air/air_metal.c` | 10543 | AIR-to-Gallium runtime translation |
| `components/metal/src/metal_driver.m` | 10224 | Userspace `HakiosMetal` driver |
| `userland/userland/src/inject.c` | 3273 | Core injected userland hooks |
| `drivers/iokit/MiniIOSurface.cpp` | 3123 | IOKit `IOSurface` service |
| `drivers/iokit/BoardGPU.cpp` | 2385 | IOKit GPU submission/memory bridge |

## P4 — Platform Expansion & Donor Ports (`annibale` / Redmi K90)

Evaluate and selectively port SM8750-compatible components from donor forks (including Redmi K90 `annibale`) strictly one component at a time after checking board device trees and firmware compatibility:

- **Dynamic Island feasibility audit:** Check whether the `dodge` hole-punch geometry and `23G90` `DynamicSplit` layout can support Dynamic Island presentation cleanly without clipping.
- **Today View widgets:** Determine which pruned provider apps or extensions are required to eliminate blank white widget cards under `--prune`.
- **Selective SM8750 donor ports:** Evaluate OpenGL ES 3.0, Iris VideoToolbox hardware decode/encode, 120 Hz double-buffer scanout with `fb_overlay=1`, `12 GiB` GPU VA space, and targeted AIR/Metal correctness fixes.

## P5 — UFS & Persistent Storage

UFS drivers, DSU booting, and persistent `/private/var` storage are explicitly deferred until mature upstream or sibling solutions exist and an explicit read-only plan plus user approval are granted. RAM-only `fastboot boot` remains mandatory, and any future UFS work must begin with a strict read-only phase and verified backups of `LUN0` headers and calibration partitions.
