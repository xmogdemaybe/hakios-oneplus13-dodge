# AGENTS.md — HakiOS (`dodge` / SM8750) Engineering Rules

This file defines repository-wide workflow rules for automated agents and human contributors working on this single-repository `hakios-xnu-kernel` fork targeting OnePlus 13 (`dodge`, SM8750) with iOS 26.6.2 (`23G90`) on Linux (`distrobox` / Ubuntu container).

See [CONTRIBUTING.md](CONTRIBUTING.md) for upstream conventions, [Documentation/dodge-status.md](Documentation/dodge-status.md) for verified hardware status, and [Documentation/dodge-plan.md](Documentation/dodge-plan.md) for the active roadmap.

## §1 Search & Large-Directory Ban

Never run recursive `grep` across the workspace or scan build, output, cache, log, or unpacked SDK/IPSW directories (for example `build/`, `obj*/`, `xnu-*/`, `mesa-*/`, `logs/`, or unpacked firmware trees). Always use `git grep` with explicit pathspecs or targeted single-file reads. When searching for a symbol in a known subsystem, scope the query to that directory (such as `drivers/board/`, `drivers/iokit/`, `components/metal/`, or `components/statusbar/`).

## §2 Code Size & Responsibility-Based Refactoring

Every new or heavily modified source file MUST stay under `1200` lines. Split code cleanly by responsibility or architectural layer (for example separating protocol parsing, state machines, and hardware register access into `.inc` or module files), never by mechanical line-count slicing and never by cramming multiple statements onto one line. Existing legacy files over `1200` lines require a read-only dependency audit first and MUST be refactored in a dedicated commit separate from functional changes.

## §3 Root-Cause Discipline & Native Alignment

Read the relevant source files, headers, and device logs completely before proposing edits. Always verify Objective-C method type encodings with `method_getTypeEncoding()` before swizzling or replacing any Darwin method, and skip gracefully with a diagnostic log if an encoding does not match. Do not introduce silent workarounds, speculative fallbacks, or faked success paths. Never claim a bug is fixed without reproduction and on-device log or visual verification; mark any unverified assumption explicitly as `[UNVERIFIED]`.

## §4 Hard Project Invariants (`dodge` / SM8750)

Booting remains RAM-only volatile (`fastboot boot`): NEVER add or enable UFS, GPT, or persistent storage writes without an explicit read-only audit and user approval. Keep the `9 GiB` RAM ceiling without `ARM_LARGE_MEMORY`: preserve `MAX_MEM_SIZE = 0x240000000ULL`, `BOOTSTRAP_TABLE_SIZE = ARM_PGBYTES * 32`, `ZONE_MAP_VA_SIZE = 16 GiB`, and Wi-Fi DMA placed outside `0x8c0000000..0xb00000000`.

Preserve existing working driver locks and guards: `bl_dcs_lock`, `hakios_disp_clock_lock()`, `hakios_spmi_lock()`, `hakios_smmu_lock()`, the `DSI_HW_VERSION` bypass in `drivers/board/backlight.c`, `CTLFLAG_ANYBODY` on `hw.backlight.*` sysctls, and the QuartzCore `0x183f0f21c` NOP in `userland/userland/src/inject.c`. Keep default AudioReach + `AW88230` startup volume at `0%` (muted). Preserve the shared `dodge` TSENS v2 MMIO map (`0x0c228000` `d0: 1..14`, `0x0c229000` `d1: 1..6`, `0x0c22a000` `gpu: 1..8`, per-sensor `200 ms` stale cache) and the `hakios_tsens_init()`-before-`hakios_scmi_perf_init()` ordering invariant in `drivers/board/drivers.c` for `scmi_perf=3` (`scmi_perf_mhz=0`, per-domain envelope `d0: 80/84/86 C` with fast ramp `< 80 C` vs `d1: 74/80/82 C` with `+2` step/tick cap, `90/95 C` thermal loop, `42/45 C` battery guard, `550 ms` edge-triggered touch boost, WALT `hispeed`, lock-free v7 `state_update` QoS background cap). Keep modular GPU DVFS in `drivers/board/adreno8/adreno8_dvfs.inc` (`SPEED_SAFE_MAX = 10` / `832 MHz`, unscaled `raw_permille` hysteresis, TSENS group `2` at `90/85/95 C`, battery guard `42/45 C`, `0 us` non-thermal drain, `adreno8_touch_ms = 800`, and lock-free `adreno8_speed_idle_tick()`). Keep `psci_idle=0` as the default; opt-in `psci_idle=1` enables C4-only retention (`StateID 0x00000004`, `560/686 us` `24 MHz` timebase, lock-free `psci_smp_idle_inhibit_until()` on `600 ms` touch + `50 ms` QoS UI expiry, `psci_smp_stopping` quiesce guard, permanent `wfi` fallback). Current verified baseline payload is `/tmp/payload-gpu-inflight16.bin` (`perf/gpu-inflight`: `adreno8_inflight` default `16`, max `32`, uncached `wcomb` EOP poll without `dsb sy`, cached `adreno8_batt_cap_cached` inside `SPEED_TICK_NS`, conditional `did_flush` barrier in `BoardGPUSubmit.inc`; `ALL 52.88`, `HIGH 77.3%`, `p95 22.0/21.5 ms`, CC Main `50–51 FPS`, CC Media `60.0 FPS`, `GPU 58.1 C`; on top of Step 3b-1 `/tmp/payload-metal-async-v1.bin` and Patch 3a modular `BoardGPU.cpp` + `BoardGPUMemory.inc` + `BoardGPUSubmit.inc`; `root26-darwin.apfs` SHA-256 `570995b58b597df3d83f0e33234ed5af9665b2321edf36ecf110c526fdd10030`) with `scmi_perf=3 scmi_perf_mhz=0 thermal=2 psci_idle=1 adreno8_speed=12 adreno8_speed_unthrottled=1 adreno8_inflight=16`. Never edit `kernel/patches/*.patch` by hand: regenerate them from an assembled tree via `kernel/export.sh` and validate with `kernel/verify.sh`. Keep `components/metal/tools/mesa26/a830.patch` and the force-tracked `arch/arm64/boot/dts/dodge/{board.dts,soc.dtsi}` files tracked in git.

## §5 Privacy & Publishability

Never commit personal filesystem paths, device serial numbers, credentials, Wi-Fi passwords, SSH keys, Apple binaries, IPSW extracts, SDK headers, or vendor firmware blobs. Before merging any branch, run both repository checks inside the Linux build container:

```sh
make lint boards-check kconfig-check docs-check
bash ./tools/check-publishable.sh
```

## §6 Commit Conventions & Batching

Write commit messages in English using Linux style: `<area>: <summary>` in the imperative mood (`<= 72` characters), followed by a body that explains *why* first and *what* second, and ending with `Tested:` (stating exact verification level: compiles, host checks, log, or visual) and optional `Refs:`. Never commit before on-device verification for behavioral changes. Batch closely related fixes into meaningful milestones rather than emitting tiny diary commits. Keep diagnostic probes out of final commits unless explicitly requested.

## §7 Documentation Hygiene

Write each paragraph as one physical line with no hard line wraps. Keep paragraphs short and focused (`3–5` sentences). Maintain a single source of truth for status, rules, and plans using relative Markdown links between documents. Prune obsolete diary entries and superseded notes immediately when a milestone lands.

## §8 Minimal Regression Checklist

Before marking a milestone ready to merge into `common`, verify the affected areas from this checklist:

- **GPU / UI:** SF Symbols render cleanly, Status Bar leading/trailing regions align symmetrically without clipping, direct scanout (`dodge_direct=2`) and frame pacing remain stable without HFI timeouts or panics, and SpringBoard / Lock Screen transitions succeed cleanly.
- **Touch / Gestures:** Synaptics S3910 reports no malformed packets (`bad=0`), slot lifecycle stays clean across presses and wake cycles, and no phantom home-exit swipes occur.
- **Wallpaper / Lock Screen:** Lock Screen and Home Screen wallpaper geometry (including optional `/hakios/wallpaper.jpg` on the background layer `ctx.level < 0.0`) renders cleanly without cropping, occlusion, or frame-pacing stutters.
- **Build / Checks:** `make lint boards-check kconfig-check docs-check` and `bash ./tools/check-publishable.sh` exit `0`, and `kernel/verify.sh` passes whenever kernel patches are touched.
