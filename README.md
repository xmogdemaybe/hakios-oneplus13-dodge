# HakiOS — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

Форк [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) (`upstream`) для запуска **iOS 26.6.2 (`23G90`)** на **OnePlus 13 (`dodge`, Snapdragon 8 Elite / SM8750)** поверх **XNU `xnu-12377.121.6`**.

> [!IMPORTANT]
> В репозитории **нет** проприетарных файлов Apple, прошивок Android, образов IPSW, Wi-Fi паролей или SSH-ключей. Всё собирается локально из ваших файлов и хранится в `.gitignore` или вне репозитория.
> Запуск выполняется **в RAM (`fastboot boot`)** — без записи на UFS-накопитель телефона.

---

## 1. Статус портирования (проверено на реальном устройстве)

### Что уже работает

| Компонент | Статус | Детали / реализация |
| --- | --- | --- |
| **CPU (8 ядер)** | Работает | Все 8 ядер SM8750 онлайн (`0 100 200 300 400 500 10000 10100`), GICv3 redistributor stride `0x40000` |
| **RAM** | Работает | `~9.0 GiB` (`MAX_MEM_SIZE = 0x240000000`, `9215 MiB` / `5965 MiB` `sane_size` после ramdisk) без `ARM_LARGE_MEMORY` (`BOOTSTRAP_TABLE_SIZE * 32`, `ZONE_MAP_VA_SIZE = 16 GiB`) |
| **Дисплей и подсветка** | Работает | `1440×3168` (`fb_base = 0xfc800000`), софт-рендер (`gpu=0`), аппаратная подсветка DCS `0x51` (`8..3515`) + ползунок в Настройках/Пункте управления (`inject_brightness.c`) |
| **Тачскрин** | Работает | Synaptics S3910 (SPI SE4 CS 0), `0` битых отчётов (`bad=0`) |
| **Кнопки** | Работает | SPMI v7 (`channel 581` PON, `channel 610` GPIO6, `buttons_swap=1`), `0` ошибок при одновременной работе с тачем |
| **iOS 26 UI (`SpringBoard` / `backboardd`)** | Работает | `system26-prune.apfs` (`3.05 GiB`), патчи `inject*.c` под `23G90`, `0` крашей `backboardd`, Safari открывается и работает |
| **Wi-Fi (`WCN7850` / `peach_v2`)** | Работает | `ath12k.o` + `mhi` lease handoff; автоматический bring-up в `oem run` за ~`0.16 с` (`wififw`), iOS 26 `908`-байтный `ASSOCIATE`, прерывание скана при Join, автоподключение через `fw/network`, DHCP (`en0`), проверен трафик в Safari (`2.4 ГГц`) |
| **SSH и SCP по Wi-Fi** | Работает | `dropbear` + `mksh` (`/hakios/bin/sh`) + `scp`, авторизация только по Ed25519-ключам |
| **Возврат / ребут** | Работает | `loader_return_after` возвращает управление в `xnuloader` с дампом лога (`oem logdump`); `fastboot reboot` (`PSCI_SYSTEM_RESET`) перезагружает в Android |

### Что осталось портировать

#### А. Есть готовый референс (iOS 16.5) в `hakios_devices_dodge` — нужно адаптировать под XNU-12377 и iOS 26
| Компонент | Что нужно сделать |
| --- | --- |
| **Battery / ADSP** | Перенести `hakios.battery_adsp.c` / `battery_dsp.c` и транспорт ADSP (`fw-audio/adsp.*`) — следующий этап |
| **GPU Adreno 830** | Перенести `hakios.adreno8*.c`, `fw-gpu/` и `HakiosMetal` / Mesa — уберёт тормоза софт-рендера (`~0.3 GiB` в системном образе) |
| **Bluetooth** | Перенести `hakios.bt_*.c` и `fw-bt/hmtnv20.*` |
| **Видеодекодер Iris VPU** | Перенести `hakios.iris*.c` и `fw-video/vpu35_4v.mbn` |
| **Алерт-слайдер** | Перенести `hakios.slider*.c` |

#### Б. Готового под `dodge` (SM8750) нет — придётся поднимать с нуля / по Android DT
| Компонент | Сложность / детали |
| --- | --- |
| **Сотовая связь (модем LTE/5G, звонки, SMS, SIM)** | Самая сложная задача: нет `MPSS`/`IPA`/QMI-слоя под SM8750 и связки с `CommCenter` |
| **Камеры (сенсоры / ISP / CAMSS / CCI)** | В референсе есть только видеокодек `iris`, драйверов камер под SM8750 нет |
| **Звук (динамики / микрофоны / `AW88230`)** | В референсе есть только граф `hakios.apm.graph.c`, без полного вывода на усилители |
| **Глубокий сон (Deep Sleep), `cpufreq`, `thermal`** | Не портированы на SM8750; управление питанием с Gunyah/RPMh требует отладки с нуля |
| **Датчики (`SSC`: гироскоп, акселерометр, свет/приближение)** | База `ssc.c`/`imu.c` есть для других плат, под SM8750 не адаптирована |
| **Хаптик (`PMIH010x`), фонарик (`torch`), GNSS** | Нет готового порта под `dodge` |
| **UFS R/W и хранение `/private/var` / DSU на флешке** | Сейчас `/private/var` живёт в RAM-диске (под активным Safari переполняется `knowledgeC.db`, нужно расширить `var_apfs` или перенести образ на UFS) |
| **5 ГГц Wi-Fi / доп. CLI-утилиты / USB-C (ADB/PD/DP)** | `5 GHz` сейчас слышит `0` сетей при скане (используется `2.4 GHz`); в SSH только `mksh` + `ps` (без `busybox`/`toybox`); USB в XNU не работает |

---

## 2. Структура папок

### Репозиторий `hakios-xnu-kernel`
| Путь | Назначение |
| --- | --- |
| `arch/arm64/boot/` | UEFI-загрузчик `xnuloader` (`loader.c`, `src/run.c`, `src/commands.c`, `src/op13_wifi/`, `mkpayload.py`, `mkboot.py`) и DTS плат (`boot/dts/dodge/{board.dts,soc.dtsi}`) |
| `drivers/board/` | Драйверы периферии (`wifi.c`, `mhi*.c`, `lx.c`, `sta.c`, `apple80211.c`, `synaptics.c`, `buttons.c`, `backlight.c`, `spmi.h` и др.) |
| `include/board/` | Общие заголовки между ядром, драйверами и `ath12k.o` |
| `kernel/` | Скрипты сборки ядра (`build.sh`, `assemble.sh`, патчи XNU) и `kernel/ath12k/build.sh` (сборка `ath12k.o` из `hakios_devices_dodge`) |
| `components/` | Юзерленд-инжекты под iOS (`brightness/`, `statusbar/`, `tweaks/`, `metal/`, `store/` и т.д.) |
| `darwin/` | Сборка рамдиска и системного образа iOS 26/27 (`darwin/userland/inj26.sh`, `darwin/userland/root26-darwin.sh`, `darwin/userland/ssh.sh`, `darwin/userland/rc.jobs.ssh`, `darwin/tools/mkimage26.py`) |
| `firmware/` | Локальные приватные файлы устройства (`firmware/dodge/fw/network` — в `.gitignore`) |
| `fs/`, `crypto/`, `security/`, `init/`, `lib/` | APFS/ramfs, криптография/AMFI-заглушки, `init`/`stage0` |

### Ожидаемая структура рабочего каталога (`$WORKDIR`)
```text
$WORKDIR/
├── hakios-oneplus13-dodge/     # Этот репозиторий (ветка common)
├── hakios_devices_dodge/       # wuxianlin/hakios_devices_dodge (билд #149, коммит a13be6f; содержит fw-wifi/combined.bin и wifi/ath12k)
├── ios26/                      # Распакованный IPSW 23G90 (DeviceTree.bin, root26-darwin.apfs, system26-prune.apfs)
├── ssh/                        # Ваши локальные SSH-ключи (вне git)
├── logs/                       # Логи xnuloader с телефона
├── theos/                      # Toolchain с ld64 для arm64e (см. Documentation/building.md)
└── sdks/iPhoneOS16.5.sdk/      # iOS SDK для линковки ядра и userland
```

---

## 3. Гайд по сборке и запуску с нуля

> [!NOTE]
> Сборка рассчитана на **Ubuntu 24.04 / Debian** (или macOS — см. [Documentation/building.md](Documentation/building.md)). На immutable-системах (SteamOS, Fedora Silverblue и т.п.) выполняйте все команды сборки внутри Ubuntu 24.04 контейнера (`distrobox` / Docker).

### Шаг 0. Подготовка окружения
1. **Клонируйте репозитории в общий каталог (например, `~/ios`):**
   ```bash
   export WORKDIR=~/ios
   mkdir -p "$WORKDIR"/{logs,ssh,ios26}
   cd "$WORKDIR"
   git clone git@github.com:xmogdemaybe/hakios-oneplus13-dodge.git
   git clone https://github.com/wuxianlin/hakios_devices_dodge.git
   git -C hakios_devices_dodge checkout a13be6f   # билд #149; внутри уже есть fw-wifi/combined.bin и wifi/ath12k
   ```
2. **Установите зависимости (Ubuntu 24.04 / Debian):**
   ```bash
   cd "$WORKDIR/hakios-oneplus13-dodge"
   bash scripts/setup-ubuntu.sh kernel loader phone
   sudo apt-get install -y uuid-dev zlib1g-dev libssl-dev
   ```
3. **Подготовьте `theos` (с `ld64`), `iPhoneOS16.5.sdk` и распакуйте IPSW iOS 26.6.2 (`23G90`)** по инструкции в [Documentation/building.md](Documentation/building.md) и `darwin/tools/unpack.sh` в `$WORKDIR/ios26`.
4. **Экспортируйте переменные для текущей сессии:**
   ```bash
   export REPO="$WORKDIR/hakios-oneplus13-dodge"
   export DODGE_REF="$WORKDIR/hakios_devices_dodge"
   export IOS="$WORKDIR/ios26"
   export THEOS="$WORKDIR/theos"
   export DARWIN_SDK="$WORKDIR/sdks/iPhoneOS16.5.sdk"
   export XNU_CLANG_DIR=/usr/lib/llvm-20/bin
   export TOOLCHAIN=cctools
   export FB="$(command -v fastboot)"   # или путь к свежему Android platform-tools/fastboot
   ```

### Шаг 1. Загрузчик (`dodge-boot.img`)
```bash
cd "$REPO"
make loader
python3 "$REPO/arch/arm64/boot/mkpayload.py" --usb \
  -o "$REPO/build/dodge-usb-payload.bin" \
  loader.efi="$REPO/arch/arm64/boot/loader.efi" \
  dtb="$IOS/DeviceTree.bin"
python3 "$REPO/arch/arm64/boot/mkboot.py" --board dodge \
  -p "$REPO/build/dodge-usb-payload.bin" \
  -o "$REPO/build/dodge-boot.img"
```

### Шаг 2. Драйвер `ath12k.o` и ядро XNU
```bash
cd "$REPO"
DODGE_ATH12K="$DODGE_REF/wifi/ath12k" bash ./kernel/ath12k/build.sh
make kernel
```
*(Итоговое ядро соберётся в `../xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837` рядом с `$REPO`.)*

### Шаг 3. Автоподключение Wi-Fi + SSH + рамдиск (`root26-darwin.apfs`)
1. **(Опционально) Локальный файл автоподключения Wi-Fi (`fw/network`, в `.gitignore`):**
   ```bash
   mkdir -p "$REPO/firmware/dodge/fw"
   printf '%s\n%s\n' 'ИМЯ_СЕТИ' 'ПАРОЛЬ' > "$REPO/firmware/dodge/fw/network"
   chmod 600 "$REPO/firmware/dodge/fw/network"
   ```
2. **Локальные SSH-ключи (один раз, вне git):**
   ```bash
   chmod 700 "$WORKDIR/ssh"
   ssh-keygen -t ed25519 -N "" -f "$WORKDIR/ssh/ssh_host_ed25519_key" -C "dodge-ios26-host"
   ssh-keygen -t ed25519 -N "" -f "$WORKDIR/ssh/id_phone" -C "host-to-dodge"
   cp "$WORKDIR/ssh/id_phone.pub" "$WORKDIR/ssh/authorized_keys"
   chmod 600 "$WORKDIR/ssh/ssh_host_ed25519_key" "$WORKDIR/ssh/id_phone" "$WORKDIR/ssh/authorized_keys"
   ```
3. **Сборка инжектов, SSH (`dropbear` + `mksh` + `scp`) и `root26-darwin.apfs`:**
   ```bash
   cd "$REPO"
   bash ./darwin/userland/inj26.sh
   SSH_KEYS="$WORKDIR/ssh" bash ./darwin/userland/ssh.sh
   BOARD=dodge RC_JOBS=darwin/userland/rc.jobs.ssh bash ./darwin/userland/root26-darwin.sh
   ```

### Шаг 4. Системный образ (`system26-prune.apfs`)
```bash
cd "$REPO"
LAUNCHDAEMONS="$IOS/jobs26" python3 ./darwin/tools/mkimage26.py --prune "$IOS/system26-prune.apfs"
```

### Шаг 5. Упаковка `payload.bin` и запуск на телефоне
```bash
export KERNEL_BIN="$WORKDIR/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"

python3 "$REPO/arch/arm64/boot/mkpayload.py" \
  -o /tmp/payload.bin \
  kernel="$KERNEL_BIN" \
  ramdisk="$IOS/root26-darwin.apfs" \
  wififw="$DODGE_REF/fw-wifi/combined.bin" \
  --cmdline "rd=md0 hv_wdt_pet=1 loader_return_after=300 epoch=$(date +%s) cpus=8 gpu=0 touchscreen=1 buttons=1 buttons_swap=1 haptic=0 cpufreq=0 wifi=1 adsp=0 sound=0 cam=0 var_apfs=1 launchd_unsecure_cache=1 sb_delay=8 backlight=2 -v"

# 1. В стоковом bootloader (fastboot):
$FB boot "$REPO/build/dodge-boot.img"

# 2. После появления xnuloader (oem run сам поднимет WCN7850 за ~0.16 с):
$FB oem ramdisk
$FB stage "$IOS/system26-prune.apfs"
$FB stage /tmp/payload.bin
$FB oem run
```

Подключение по SSH (IP смотреть в **Настройки → Wi-Fi → (i)**):
```bash
ssh -i "$WORKDIR/ssh/id_phone" root@IP_ТЕЛЕФОНА
scp -O -i "$WORKDIR/ssh/id_phone" /локальный/файл root@IP_ТЕЛЕФОНА:/var/tmp/
```

Снятие лога после возврата в `xnuloader`:
```bash
$FB oem logdump
$FB get_staged "$WORKDIR/logs/ios26_run.log"
$FB reboot
```

---

## 4. Теги и заметки
- `dodge-ios26-23G90-stage1-8core` (`ca8fa8a4`) — Stage 1 (8 ядер, дисплей/подсветка, тач, кнопки, `SpringBoard`).
- `dodge-ios26-23G90-stage2-wifi-ssh` (`475f93b4`) — Stage 2 + 3 (Wi-Fi `WCN7850`/`ath12k` + авто-bringup + SSH).
- Подробности оригинального проекта HakiOS см. в [Documentation/](Documentation/) и [CONTRIBUTING.md](CONTRIBUTING.md).

## Лицензия
Исходный код HakiOS — MIT (`LICENSES/preferred/MIT`); компоненты XNU / Apple и расширения ядра — APSL 2.0 (`LICENSES/other/APSL-2.0`), см. [NOTICE.md](NOTICE.md).
