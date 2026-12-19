# Структура папок — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

> [!NOTE]
> Оригинальная карта апстримного дерева (как файлы маппятся в XNU `overlay`) сохранена без изменений в [layout.md](layout.md). Ниже — актуальная структура порта **OnePlus 13 (`dodge`)** и рабочего каталога `$WORKDIR`.

---

## 1. Репозиторий `hakios-xnu-kernel`

| Путь | Назначение |
| --- | --- |
| `arch/arm64/boot/` | UEFI-загрузчик `xnuloader` (`loader.c`, `src/run.c`, `src/usb.c`, `src/menu.c`, `src/commands.c`, `src/watchdog.c`, `src/op13_wifi/`, `mkpayload.py`, `mkboot.py`) и DTS платы `arch/arm64/boot/dts/dodge/` (`board.dts`, `soc.dtsi` — отслеживаются через `git add -f`) |
| `drivers/board/` | Драйверы периферии: GPU `drivers/board/adreno8/`, Wi-Fi (`wifi.c`, `mhi*.c`, `lx.c`, `sta.c`, `apple80211.c`), Bluetooth (`bt_wcn7850.c`, `bt_wcn7850_qca.h`), аудио (`sound_reach.inc`, `sound.c`, `speaker.c`), батарея/ADSP (`battery_adsp.c`), хаптик (`haptic_pmih.inc`), алерт-слайдер (`slider_ak09970.inc`), тач (`synaptics.c`), кнопки (`buttons.c`), подсветка (`backlight.c`), `spmi.h` |
| `drivers/iokit/` | IOKit-обвязка: `BoardGPU.cpp` (Adreno 830 / `IOSurface` + `flush_dcache64` по смене `seed`), `BoardBattery.cpp` (`ChargerData` для iOS 26) и др. |
| `include/board/` | Общие заголовки между ядром, драйверами, userland и `ath12k.o` |
| `kernel/` | Сборка ядра (`build.sh`, `assemble.sh`, `export.sh`, `verify.sh`, `patches/`) и `kernel/ath12k/build.sh` (сборка `ath12k.o` с патчем `v3-peer0-fix` из `hakios_devices_dodge`) |
| `components/` | Юзерленд-инжекты под iOS (`brightness/`, `statusbar/`, `tweaks/`, `store/`) и стек GPU/Metal `components/metal/`: Mesa 26.2.5 (`components/metal/tools/mesa26/a830.patch`, `components/metal/tools/mk-mesa26-linux.sh`) и `HakiosMetal` (`components/metal/tools/mk-metal-linux.sh`) |
| `darwin/` | Сборка рамдиска и системного образа iOS 26: `darwin/userland/inj26.sh`, `darwin/userland/root26-darwin.sh`, `darwin/userland/ssh.sh`, `darwin/userland/rc.jobs.ssh`, `darwin/tools/mkimage26.py`, `darwin/tools/dodge-run.sh` |
| `firmware/` | Локальные приватные файлы устройства (`firmware/dodge/fw/network` — в `.gitignore`) |
| `fs/`, `crypto/`, `security/`, `init/`, `lib/` | APFS/ramfs, криптография/AMFI-заглушки, `init`/`stage0` |
| `Documentation/` | Документация порта `dodge` (`dodge-status.md`, `dodge-layout.md`, `dodge-building.md`) и документация апстрима (`README.md`) |

---

## 2. Ожидаемая структура рабочего каталога (`$WORKDIR`, например `~/ios`)

```text
$WORKDIR/
├── hakios-xnu-kernel/          # Этот репозиторий (origin: xmogdemaybe/hakios-oneplus13-dodge)
├── hakios_devices_dodge/       # wuxianlin/hakios_devices_dodge (a13be6f, только для чтения: fw-gpu/, fw-wifi/, fw-audio/, fw-bt/, wifi/ath12k/; приватные BT-блобы 3 Мбод в этом репо отсутствуют)
├── xnu-12377-hakios/           # Собранное дерево XNU и бинарь mach.development.bcm2837
├── xnu-12377-hakios-deps/      # Зависимости XNU и собранный build/ath12k/out/ath12k.o
├── ios26/                      # Распакованный IPSW 23G90:
│   ├── DeviceTree.bin          #   DTB для упаковки в dodge-boot.img
│   ├── jobs26/                 #   LaunchDaemons
│   ├── obj-ssh/                #   Отдельный каталог сборки SSH (dropbear + mksh + scp)
│   ├── root26-darwin.apfs      #   Рамдиск userland (~5.0 MiB с Metal+SSH)
│   ├── system26-prune-metal.apfs  # Системный образ для GPU/Metal (~3.2 GiB, --prune --metal)
│   └── system26-prune.apfs     #   Системный образ для софт-рендера gpu=0 (~3.05 GiB, --prune)
├── ssh/                        # Локальные SSH-ключи Ed25519 (вне git)
├── logs/                       # Дампы логов xnuloader с телефона (oem logdump)
├── ro_logs/                    # Локальные Read-Only аудиты и отчёты (вне git)
├── EXTERNAL_REPOS_AUDIT.md     # Аудит внешних репозиториев SM8750 (Xiaomi 15 dada, data-a-live и др.)
├── theos/                      # Toolchain с ld64 для arm64e
└── sdks/iPhoneOS16.5.sdk/      # iOS SDK для линковки ядра и userland
```

---

## 3. Матрица соответствия образов и режимов

> [!WARNING]
> **Не смешивайте образы и флаги между режимами GPU/Metal и `gpu=0`.**
> Запуск с `metal=1` поверх `system26-prune.apfs` (или без `METAL_GALLIUM=1` / `GPU_FW` в `root26-darwin.apfs`) приводит к сломанному рендеру и падениям UI.

| Параметр | GPU / Metal (`common`, основной) | Software fallback (`gpu=0`) |
| --- | --- | --- |
| **Сборка `root26-darwin.apfs`** | `METAL_GALLIUM=1 RC_JOBS=darwin/userland/rc.jobs.ssh GPU_FW=.../fw-gpu` (внутри `bin/dropbear`, `fw/gen80000_*`, `libhakios-air.dylib`, `HakiosMetal`) | `RC_JOBS=darwin/userland/rc.jobs.ssh` (или `SHARE=1` в CI без SSH) |
| **Сборка системного образа** | `mkimage26.py --prune --metal .../system26-prune-metal.apfs` | `mkimage26.py --prune .../system26-prune.apfs` |
| **Файл в `$FB stage`** | `system26-prune-metal.apfs` | `system26-prune.apfs` |
| **Ключевые флаги `--cmdline`** | `gpu=0 gpu_keep=1 adreno8=23 adreno8_keep=1 adreno8_return=0 adreno8_secure_preflight=4 adreno8_watch=2 adreno8_speed=6 gpu_coherent=1 metal=1 metal_profile=1 metal_skip=none caenv=CA_DISABLE_INLINE_SDFS=1` | `gpu=0` (без `adreno8*` и `metal*`) |
| **CI-артефакт (`./run.sh`)** | Собирается по умолчанию в `build.yml` (`common`, `SHARE=1`, без SSH и приватных BT-блобов 3 Мбод) | Доступен через `workflow_dispatch` (`gpu_mode=gpu0`) |

---

См. также: [Статус портирования](dodge-status.md) · [Гайд по сборке и запуску](dodge-building.md)
