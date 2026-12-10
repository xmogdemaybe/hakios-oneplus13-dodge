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
| **Дисплей и подсветка** | Работает | `1440×3168` (`fb_base = 0xfc800000`), аппаратный рендер Adreno 830 + Metal (`feat/gpu-adreno8-metal`) или фолбэк софт-рендер (`gpu=0`), аппаратная подсветка DCS `0x51` (`8..3515`) + ползунок в Настройках/Пункте управления (`components/brightness/inject_brightness.c`) |
| **GPU Adreno 830 + Metal (`adreno8=23 metal=1`)** | Работает (`feat/gpu-adreno8-metal`) | `drivers/board/adreno8/` + Mesa 26.2.5 (`fd6`/`ir3` + `air`, `components/metal/tools/mesa26/a830.patch`) + `HakiosMetal`: аппаратно ускоренный UI (`45–60 FPS`), стабильные Safari / Настройки / Библиотека приложений, `0` гонок и таймаутов HFI (`logs/ios26_metal_gpu_final.log`) |
| **Тачскрин** | Работает | Synaptics S3910 (SPI SE4 CS 0), `0` битых отчётов (`bad=0`), переживает сон/пробуждение экрана |
| **Кнопки** | Работает | SPMI v7 (`channel 581` PON, `channel 610` GPIO6, `buttons_swap=1`), `0` ошибок при одновременной работе с тачем |
| **iOS 26 UI (`SpringBoard` / `backboardd`)** | Работает | `system26-prune-metal.apfs` (`--prune --metal`, или `system26-prune.apfs` `3.05 GiB` для `gpu=0`), патчи `inject*.c` под `23G90`, `0` крашей `backboardd`, стабильные Safari / Настройки / Библиотека приложений |
| **Wi-Fi (`WCN7850` / `peach_v2`)** | Работает | `ath12k.o` + `mhi` lease handoff; автоматический bring-up в `oem run` за ~`0.16 с` (`wififw`), iOS 26 `908`-байтный `ASSOCIATE`, прерывание скана при Join, автоподключение через `fw/network`, DHCP (`en0`), проверен трафик в Safari (`2.4 ГГц`) |
| **SSH и SCP по Wi-Fi** | Работает | `dropbear` + `mksh` (`/hakios/bin/sh`) + `scp`, авторизация только по Ed25519-ключам |
| **Battery / ADSP (`batt_dsp=4`)** | Работает | `drivers/board/battery_adsp.c` + `drivers/iokit/BoardBattery.cpp`: SM8750 `PAS 36` (`adsp_dtb`) + `PAS 1` (`adsp`, `/fw` из `ADSP_FW`, 64-битный `pas_load()` за ~`2.3 с` вместо `17.3 с`, `batt_dsp_wait=0` с ожиданием `/fw`, первый опрос на `+5.0 с` после `launchd`), `SMP2P`, `GLINK` (`IPCRTR`, `adsp_apps`, `PMIC_RTR_ADSP_APPS`), `QRTR`, `GPR`, read-only опрос OPlus PMIC + `ChargerData` (зелёная индикация зарядки в Настройки → Аккумулятор) и чистый перезапуск ADSP при повторном `oem run` |
| **Хаптик (`PMIH010x`, `haptic=4`)** | Работает | `drivers/board/haptic_pmih.inc`: Qualcomm `PMIH010x hv-haptics` по SPMI v7 (`channels 648..650`, `7692 us`, `2400 mV`, `brake ff 3f 1f`, `hakios_spmi_lock()`), воспроизведение `/dev/hakios-haptic` из `HakiosAudio` с короткими кликами (`haptic_tap_ms=9`, 1 мс опрос, смягчённая кривая амплитуды), проверено `104` тапа / `9` вибраций (`0` fault'ов, `15006` чтений SPMI `0 failed`) |
| **Алерт-слайдер (`AK09970`, `slider=1 slider_power=1`)** | Работает | `drivers/board/slider_ak09970.inc` + `arch/arm64/boot/src/op13_wifi/op13_slider_rpmh.h` (`pm_humu_l1` / `0x40700`, `1800 mV`) + `inject.c` + `inject_sb.c`: 3 положения (Звонок / Без звука / Не беспокоить), быстрая готовность UI в `SpringBoard` (`23G90`, `+1.8 с` вместо 20 с таймера), нативный HUD с иконкой луны для DND и системный `DNDModeAssertionService` (`donotdisturbd`) с XPC-ретраями |
| **Возврат / ребут** | Работает | `loader_return_after` возвращает управление в `xnuloader` с дампом лога (`oem logdump`); `fastboot reboot` (`PSCI_SYSTEM_RESET`) перезагружает в Android |

### Известные проблемы (Known Issues — `feat/gpu-adreno8-metal`)

Ниже перечислены известные визуальные артефакты текущего GPU/Metal-среза (запланированы на следующий полировочный коммит):

- Едва заметная микропунктирная диагональ под 45° на части векторных иконок (`primitive_coverage`: `discard_fragment` + `fwidth` → `OPC_KILL`).
- Отсутствуют белые SF Symbols в нескольких строках **Настроек** и контур батареи в статус-баре.
- Периодическая инверсия светлого/тёмного контраста Liquid Glass и статус-бара на чёрном фоне (`MobileTimer` / выборка яркости фона).
- Пустые белые карточки виджетов в Today View при сборке образа с флагом `--prune` (из-за вырезанных приложений-провайдеров в `PRUNED_APPS`).

### Что осталось портировать

#### А. Ускоряемый порт за счёт донорских форков SM8750 / iOS 26 + базы `hakios_devices_dodge`

Большинство оставшихся драйверов **существенно проще портировать и приблизить к нативной работе**, потому что в активных форках уже есть готовый слой именно под **SM8750 и iOS 26.6.2 (`xnu-12377`)** — прежде всего форк Redmi K90 (`iola1999` / `annibale`, тот же SoC SM8750, GPU Adreno 830, Wi-Fi/BT WCN7850 и та же версия iOS 26.6.2), референс **Xiaomi 15 (`dada`, SM8750 / Adreno 830)**, а также `Filarh` (оптимизации Metal) и `telegdyd` (сон ядер / RPMh). Это экономит месяцы адаптации KPI/IOKit/Skywalk под XNU-12377, но **аппаратные параметры платы OnePlus 13** (усилители, прошивки, тайминги, пины/клоки) нужно брать строго из `hakios_devices_dodge` (`a13be6f`, iOS 16.5):

| Компонент | Что уже есть / как переносится |
| --- | --- |
| **Оптимизации GPU / Metal (полировка)** | Базовый стек Adreno 830 + Mesa 26.2.5 + `HakiosMetal` уже работает на `feat/gpu-adreno8-metal` (`45–60 FPS`); далее — фикс перечисленных выше визуальных багов и перенос оптимизаций (`setCull`, HSR, planar `IOSurface`) из `Filarh` |
| **Аудио (`AudioReach` + `AW88230`)** | Слой iOS 26 AudioReach / SMMU / `lowdma` / `mic` / `guard` из `iola1999`, но усилители — **строго `AW88230`** из `hakios_devices_dodge` (не `TFA986x` из K90). При интеграции задать **безопасную стартовую громкость `0%` (mute) или `1%`**, чтобы при отладке на проводе динамики не стартовали на высокой громкости |
| **Bluetooth (`WCN7850`, UART SE14 H4)** | Слой iOS 26 Skywalk (`annibale_bt_*`) из `iola1999` + прошивки `fw-bt/` (`peach`/`peach_v2`) и питание `pcie_bt_en` из `hakios_devices_dodge` |
| **Видеодекодер Iris VPU** | Общий блок SM8750 (`annibale_iris.c` / HFI Gen2) + `fw-video/vpu35_4v.mbn` из `hakios_devices_dodge` |
| **Сон ядер / энергосбережение** | `psci_idle.c` и `soc_sleep.c` (RPMh TCS sleep sets) из `telegdyd` с адаптацией под SM8750 |
| **Ядерный read-only UFS** | `annibale_ufshc.c` + патч UFSHCI 4.x (`hakios-metroid-sm8735`) для быстрого чтения системного раздела |

#### Б. Готового порта под SM8750 нет (дальние задачи / с нуля)

| Компонент | Сложность / детали |
| --- | --- |
| **Сотовая связь (модем LTE/5G, звонки, SMS, SIM)** | Самая сложная задача: нет `MPSS`/`IPA`/QMI-слоя под SM8750 и связки с `CommCenter` |
| **Камеры (сенсоры / ISP / CAMSS / CCI)** | В донорах сенсоры другие; под OnePlus 13 нужно поднимать с нуля по Android DT |
| **Датчики (`SSC`: гироскоп, акселерометр, свет/приближение)** | База `ssc.c`/`imu.c` есть для других плат, под SM8750 не адаптирована |
| **UFS R/W и хранение `/private/var` / DSU на флешке** | Сейчас `/private/var` живёт в RAM-диске (оно даже тянет видос в вк видео в сафари, норм там все по памяти на рам пока что) |
| **5 ГГц Wi-Fi / доп. CLI-утилиты / USB-C (ADB/PD/DP)** | `5 GHz` железо работает (фиксировалось в логах), но из-за принудительного пассивного скана на Peach большинство ТД пропускается и по умолчанию используется `2.4 GHz`; в SSH только `mksh` + `ps` (без `busybox`/`toybox`); USB в XNU не работает |

---

## 2. Структура папок

### Репозиторий `hakios-xnu-kernel`
| Путь | Назначение |
| --- | --- |
| `arch/arm64/boot/` | UEFI-загрузчик `xnuloader` (`loader.c`, `src/run.c`, `src/commands.c`, `src/op13_wifi/`, `mkpayload.py`, `mkboot.py`) и DTS плат (`boot/dts/dodge/{board.dts,soc.dtsi}`) |
| `drivers/board/` | Драйверы периферии (`adreno8/`, `wifi.c`, `mhi*.c`, `lx.c`, `sta.c`, `apple80211.c`, `battery_adsp.c`, `haptic_pmih.inc`, `slider_ak09970.inc`, `synaptics.c`, `buttons.c`, `backlight.c`, `spmi.h` и др.) |
| `drivers/iokit/` | IOKit-обвязка (`BoardGPU.cpp`, `BoardBattery.cpp` с `ChargerData` для iOS 26 и др.) |
| `include/board/` | Общие заголовки между ядром, драйверами и `ath12k.o` |
| `kernel/` | Скрипты сборки ядра (`build.sh`, `assemble.sh`, `export.sh`, `verify.sh`, патчи XNU) и `kernel/ath12k/build.sh` (сборка `ath12k.o` из `hakios_devices_dodge`) |
| `components/` | Юзерленд-инжекты под iOS (`brightness/`, `statusbar/`, `tweaks/`, `metal/` включая `tools/mesa26/a830.patch`, `mk-mesa26-linux.sh`, `mk-metal-linux.sh`, `store/` и т.д.) |
| `darwin/` | Сборка рамдиска и системного образа iOS 26/27 (`darwin/userland/inj26.sh`, `darwin/userland/root26-darwin.sh`, `darwin/userland/ssh.sh`, `darwin/userland/rc.jobs.ssh`, `darwin/tools/mkimage26.py`, `darwin/tools/dodge-run.sh`) |
| `firmware/` | Локальные приватные файлы устройства (`firmware/dodge/fw/network` — в `.gitignore`) |
| `fs/`, `crypto/`, `security/`, `init/`, `lib/` | APFS/ramfs, криптография/AMFI-заглушки, `init`/`stage0` |

### Ожидаемая структура рабочего каталога (`$WORKDIR`)
```text
$WORKDIR/
├── hakios-oneplus13-dodge/     # Этот репозиторий (ветка common)
├── hakios_devices_dodge/       # wuxianlin/hakios_devices_dodge (билд #149, коммит a13be6f; содержит fw-wifi, fw-audio и wifi/ath12k)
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

### Вариант А: Запуск готового артефакта из GitHub Actions (`build-dodge-ios26`)

В артефакте `dodge-ios26-23G90` лежат отдельные файлы (`dodge-boot.img`, `mach.development.bcm2837`, `root26-darwin.apfs`, `system26-prune.apfs`, `combined.bin`), а также `mkpayload.py` и `run.sh`.

> [!WARNING]
> Нельзя делать `fastboot stage combined.bin` вместо `payload.bin` перед `oem run`: `xnuloader` ждёт по адресу `0xf0000000` контейнер `XNUP` (`mkpayload.py`), иначе выдаст `no payload at f0000000 (magic 464c457f)` (`0x464c457f` — это заголовок ELF от `combined.bin`). Скрипт `./run.sh` собирает `payload.bin` автоматически.

```bash
# Из каталога с распакованным артефактом (fastboot должен быть в PATH, рядом или в FASTBOOT=...):
./run.sh

# Снять лог после возврата в xnuloader:
./run.sh --log ios26_run.log
fastboot reboot
```

### Вариант Б: Полная локальная сборка с нуля

#### Шаг 0. Подготовка окружения
1. **Клонируйте репозитории в общий каталог (например, `~/ios`):**
   ```bash
   export WORKDIR=~/ios
   mkdir -p "$WORKDIR"/{logs,ssh,ios26}
   cd "$WORKDIR"
   git clone git@github.com:xmogdemaybe/hakios-oneplus13-dodge.git
   git clone https://github.com/wuxianlin/hakios_devices_dodge.git
   git -C hakios_devices_dodge checkout a13be6f   # билд #149; внутри уже есть fw-wifi, fw-audio и wifi/ath12k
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

#### Шаг 1. Загрузчик (`dodge-boot.img`)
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

#### Шаг 2. Драйвер `ath12k.o` и ядро XNU
```bash
cd "$REPO"
DODGE_ATH12K="$DODGE_REF/wifi/ath12k" bash ./kernel/ath12k/build.sh
make kernel
```
*(Итоговое ядро соберётся в `../xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837` рядом с `$REPO`.)*

#### Шаг 3. Автоподключение Wi-Fi + SSH + рамдиск (`root26-darwin.apfs`)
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

#### Шаг 4. Системный образ (`system26-prune.apfs`)
```bash
cd "$REPO"
LAUNCHDAEMONS="$IOS/jobs26" ADSP_FW="$DODGE_REF/fw-audio" \
  python3 ./darwin/tools/mkimage26.py --prune "$IOS/system26-prune.apfs"
```
*(Переменная `ADSP_FW` кладёт прошивки `adsp.*` в `/fw` для драйвера батареи и ADSP `batt_dsp=4`.)*

#### Шаг 5. Упаковка `payload.bin` и запуск на телефоне
```bash
export KERNEL_BIN="$WORKDIR/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837"

python3 "$REPO/arch/arm64/boot/mkpayload.py" \
  -o /tmp/payload.bin \
  kernel="$KERNEL_BIN" \
  ramdisk="$IOS/root26-darwin.apfs" \
  wififw="$DODGE_REF/fw-wifi/combined.bin" \
  --cmdline "rd=md0 hv_wdt_pet=1 loader_return_after=300 epoch=$(date +%s) cpus=8 gpu=0 touchscreen=1 buttons=1 buttons_swap=1 haptic=4 haptic_tap_ms=9 slider=1 slider_power=1 slider_probe=1 cpufreq=0 wifi=1 adsp=0 batt_dsp=4 batt_dsp_wait=0 sound=0 cam=0 var_apfs=1 launchd_unsecure_cache=1 sb_delay=8 backlight=2 -v"

# 1. В стоковом bootloader (fastboot):
$FB boot "$REPO/build/dodge-boot.img"

# 2. После появления xnuloader (oem run сам поднимет WCN7850 за ~0.16 с):
$FB oem ramdisk
$FB stage "$IOS/system26-prune.apfs"
$FB stage /tmp/payload.bin
$FB oem run
```
*(Для постоянной работы алерт-слайдера используйте калибровку своего экземпляра вместо `slider_probe=1`: в первом прогоне `slider_probe=1` печатает сырые `x,y,z` для верхнего/среднего/нижнего положений, из которых задаётся `slider_cal=xU,yU,zU,xM,yM,zM,xD,yD,zD`.)*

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
- `common` — `~9.0 GiB` RAM, Battery / ADSP (`batt_dsp=4`, `ChargerData`), Хаптик (`PMIH010x`, `haptic=4`) и Алерт-слайдер (`AK09970`, `slider=1 slider_power=1`).
- `feat/gpu-adreno8-metal` — стабилизация GPU Adreno 830 + Metal (Mesa 26.2.5 `fd6`/`ir3` + `air` + `HakiosMetal`, `45–60 FPS`, `0` гонок/таймаутов HFI в `logs/ios26_metal_gpu_final.log`, живой тач после сна/пробуждения, Wi-Fi + Dropbear SSH).
- Подробности оригинального проекта HakiOS см. в [Documentation/](Documentation/) и [CONTRIBUTING.md](CONTRIBUTING.md).

## Лицензия
Исходный код HakiOS — MIT (`LICENSES/preferred/MIT`); компоненты XNU / Apple и расширения ядра — APSL 2.0 (`LICENSES/other/APSL-2.0`), см. [NOTICE.md](NOTICE.md).
