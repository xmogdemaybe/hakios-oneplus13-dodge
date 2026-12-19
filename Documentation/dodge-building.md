# Гайд по сборке и запуску с нуля — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

> [!NOTE]
> Оригинальный апстримный гайд (macOS, `renoir`, QEMU) сохранён без изменений в [building.md](building.md).
> На immutable-системах (SteamOS, Fedora Silverblue и т.п.) **все команды сборки и проверок** (`make lint boards-check kconfig-check docs-check`, `make loader`, `make kernel`, `ath12k`, Mesa/Metal, `ssh.sh`, `inj26.sh`, `root26-darwin.sh`, `mkimage26.py`) выполняются строго внутри Ubuntu 24.04 контейнера (`distrobox enter hakios-ubuntu`), потому что `gen_headers` и тулчейны требуют системных заголовков libc и LLVM 20. На голом хосте SteamOS выполняются только хостовые команды (`mkpayload.py`, `mkboot.py`, `$FB`).

---

## Вариант А: Запуск готового артефакта из GitHub Actions (`build-dodge-ios26`)

> [!IMPORTANT]
> Workflow `.github/workflows/build.yml` по умолчанию собирает режим **GPU / Metal** (`dodge-ios26-23G90-metal`: `system26-prune-metal.apfs`, `METAL_GALLIUM=1`, `GPU_FW`, `SHARE=1`, без SSH-ключей и `fw/network`). Режим софт-рендера **`gpu=0`** (`dodge-ios26-23G90-gpu0`, `system26-prune.apfs`) доступен при ручном запуске `workflow_dispatch` (`gpu_mode=gpu0`).

В артефакте лежат `dodge-boot.img`, `mach.development.bcm2837`, `root26-darwin.apfs`, `system26-prune-metal.apfs` (или `system26-prune.apfs` для `gpu0`), `combined.bin`, `mkpayload.py` и `run.sh`.

> [!WARNING]
> Нельзя делать `fastboot stage combined.bin` вместо `payload.bin` перед `oem run`: `xnuloader` ждёт по адресу `0xf0000000` контейнер `XNUP` (`mkpayload.py`), иначе выдаст `no payload at f0000000 (magic 464c457f)` (`0x464c457f` — это заголовок ELF от `combined.bin`). Скрипт `./run.sh` собирает `payload.bin` автоматически и сам определяет режим по наличию `system26-prune-metal.apfs` (либо принудительно через `--metal` / `--gpu0`).

```bash
# Из каталога с распакованным артефактом (fastboot в PATH, рядом или в FASTBOOT=...):
./run.sh                 # автовыбор (GPU/Metal при наличии system26-prune-metal.apfs)
./run.sh --gpu0          # принудительный fallback в софт-рендер (system26-prune.apfs)

# Снять лог после возврата в xnuloader:
./run.sh --log ios26_run.log
fastboot reboot
```

---

## Вариант Б: Полная локальная сборка с нуля

### Шаг 0. Подготовка окружения

> [!NOTE]
> Для полной локальной сборки потребуется **не менее 70 ГБ свободного места на диске** (фактическое дерево с распакованным IPSW, XNU, Mesa 26 и APFS-образами занимает ~64 ГБ).

1. **Клонируйте репозитории в общий каталог (например, `~/ios`):**
   ```bash
   export WORKDIR=~/ios
   mkdir -p "$WORKDIR"/{logs,ro_logs,ssh,ios26}
   cd "$WORKDIR"
   git clone git@github.com:xmogdemaybe/hakios-oneplus13-dodge.git hakios-xnu-kernel
   git clone https://github.com/wuxianlin/hakios_devices_dodge.git
   git -C hakios_devices_dodge checkout a13be6f   # билд #149; внутри fw-gpu, fw-wifi, fw-audio и wifi/ath12k
   ```
2. **Установите зависимости внутри Ubuntu 24.04 / `distrobox enter hakios-ubuntu`:**
   ```bash
   cd "$WORKDIR/hakios-xnu-kernel"
   bash scripts/setup-ubuntu.sh kernel loader phone
   sudo apt-get install -y uuid-dev zlib1g-dev libssl-dev
   ```
3. **Подготовьте `theos` (с `ld64`), `iPhoneOS16.5.sdk` и распакуйте IPSW iOS 26.6.2 (`23G90`)** по инструкции в [building.md](building.md) и `darwin/tools/unpack.sh` в `$WORKDIR/ios26`.
4. **Переменные окружения (внутри контейнера для сборки):**
   ```bash
   export WORKDIR=~/ios
   export REPO="$WORKDIR/hakios-xnu-kernel"
   export DODGE_REF="$WORKDIR/hakios_devices_dodge"
   export IOS="$WORKDIR/ios26"
   export THEOS="$WORKDIR/theos"
   export DARWIN_SDK="$WORKDIR/sdks/iPhoneOS16.5.sdk"
   export XNU_CLANG_DIR=/usr/lib/llvm-20/bin
   export TOOLCHAIN=cctools
   ```

---

### Шаг 1. Загрузчик (`dodge-boot.img`)

Сборка `loader.efi` выполняется в `distrobox`; упаковка `mkpayload.py` / `mkboot.py` может выполняться и на хосте:

```bash
# Внутри Ubuntu / distrobox:
cd "$REPO"
make loader

# Упаковка (хост или контейнер):
python3 "$REPO/arch/arm64/boot/mkpayload.py" --usb \
  -o "$REPO/build/dodge-usb-payload.bin" \
  loader.efi="$REPO/arch/arm64/boot/loader.efi" \
  dtb="$IOS/DeviceTree.bin"
python3 "$REPO/arch/arm64/boot/mkboot.py" --board dodge \
  -p "$REPO/build/dodge-usb-payload.bin" \
  -o "$REPO/build/dodge-boot.img"
```

---

### Шаг 2. Драйвер `ath12k.o` и ядро XNU (внутри `distrobox`)

```bash
cd "$REPO"
DODGE_ATH12K="$DODGE_REF/wifi/ath12k" bash ./kernel/ath12k/build.sh
make kernel
```
*(Итоговое ядро: `$WORKDIR/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837`.)*

---

### Шаг 3. Mesa (`libhakios-air.dylib`) и `HakiosMetal` (для GPU/Metal, внутри `distrobox`)

> [!NOTE]
> Патч `components/metal/tools/mesa26/a830.patch` должен отслеживаться в git.

```bash
cd "$REPO"
bash ./components/metal/tools/mk-mesa26-linux.sh
bash ./components/metal/tools/mk-metal-linux.sh
```

---

### Шаг 4. Wi-Fi `fw/network`, SSH (`$IOS/obj-ssh`) и рамдиск (`root26-darwin.apfs`, внутри `distrobox`)

1. **(Опционально) Локальный файл автоподключения Wi-Fi (`firmware/dodge/fw/network`, в `.gitignore`):**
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
3. **Сборка SSH (`dropbear` + `mksh` + `scp` в отдельный `$IOS/obj-ssh`), инжектов и упаковка `root26-darwin.apfs`:**
   ```bash
   cd "$REPO"
   SSH_KEYS="$WORKDIR/ssh" bash ./darwin/userland/ssh.sh
   bash ./darwin/userland/inj26.sh

   # Для GPU / Metal (всегда с METAL_GALLIUM=1, GPU_FW и SSH):
   BOARD=dodge METAL_GALLIUM=1 RC_JOBS=darwin/userland/rc.jobs.ssh GPU_FW="$DODGE_REF/fw-gpu" \
     bash ./darwin/userland/root26-darwin.sh
   ```
   *(В выводе упаковки проверьте наличие `bin/dropbear`, `fw/gen80000_*`, `libhakios-air.dylib` и `HakiosMetal`. Для софт-рендера `gpu=0` достаточно убрать `METAL_GALLIUM=1` и `GPU_FW=...`.)*

---

### Шаг 5. Системный образ (внутри `distrobox`)

> [!WARNING]
> Не смешивайте образы: для `metal=1` всегда собирайте и используйте `system26-prune-metal.apfs` (`--prune --metal`), а для `gpu=0` — `system26-prune.apfs` (`--prune`).

**Режим 1 (основной — GPU / Metal):**
```bash
cd "$REPO"
LAUNCHDAEMONS="$IOS/jobs26" ADSP_FW="$DODGE_REF/fw-audio" \
  python3 ./darwin/tools/mkimage26.py --prune --metal "$IOS/system26-prune-metal.apfs"
```

**Режим 2 (fallback — софт-рендер `gpu=0`):**
```bash
cd "$REPO"
LAUNCHDAEMONS="$IOS/jobs26" ADSP_FW="$DODGE_REF/fw-audio" \
  python3 ./darwin/tools/mkimage26.py --prune "$IOS/system26-prune.apfs"
```

---

### Шаг 6. Упаковка `payload.bin` и запуск на телефоне (хост SteamOS, `fish`)

Задайте переменные `$WORKDIR` (например, `set -gx WORKDIR ~/ios`) и `$FB` на путь к `fastboot` (например, `set -gx FB $WORKDIR/hakios-dodge-63fc2b46/platform-tools/fastboot`). Для разовых тестов собирайте пейлоад в `/tmp/payload.bin`.

#### Режим 1 (основной): GPU Adreno 830 + Metal (`system26-prune-metal.apfs`)

```fish
python3 $WORKDIR/hakios-xnu-kernel/arch/arm64/boot/mkpayload.py \
  -o /tmp/payload.bin \
  kernel=$WORKDIR/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837 \
  ramdisk=$WORKDIR/ios26/root26-darwin.apfs \
  wififw=$WORKDIR/hakios_devices_dodge/fw-wifi/combined.bin \
  --cmdline "rd=md0 hv_wdt_pet=1 loader_return_after=240 epoch=$(date +%s) cpus=8 gpu=0 gpu_keep=1 adreno8=23 adreno8_keep=1 adreno8_return=0 adreno8_secure_preflight=4 adreno8_watch=2 adreno8_speed=6 gpu_coherent=1 metal=1 metal_profile=1 metal_skip=none caenv=CA_DISABLE_INLINE_SDFS=1 touchscreen=1 buttons=1 buttons_swap=1 haptic=4 haptic_tap_ms=9 slider=1 slider_power=1 slider_probe=1 cpufreq=0 wifi=1 adsp=0 batt_dsp=4 batt_dsp_wait=0 sound=0 cam=0 var_apfs=1 launchd_unsecure_cache=1 sb_delay=8 backlight=2 -v"

$FB boot $WORKDIR/hakios-xnu-kernel/build/dodge-boot.img
sleep 5
$FB oem ramdisk
$FB stage $WORKDIR/ios26/system26-prune-metal.apfs
$FB stage /tmp/payload.bin
$FB oem run
```

#### Режим 2 (fallback): софт-рендер `gpu=0` (`system26-prune.apfs`)

```fish
python3 $WORKDIR/hakios-xnu-kernel/arch/arm64/boot/mkpayload.py \
  -o /tmp/payload.bin \
  kernel=$WORKDIR/xnu-12377-hakios/BUILD/obj/DEVELOPMENT_ARM64_BCM2837/mach.development.bcm2837 \
  ramdisk=$WORKDIR/ios26/root26-darwin.apfs \
  wififw=$WORKDIR/hakios_devices_dodge/fw-wifi/combined.bin \
  --cmdline "rd=md0 hv_wdt_pet=1 loader_return_after=150 epoch=$(date +%s) cpus=8 gpu=0 touchscreen=1 buttons=1 buttons_swap=1 haptic=4 haptic_tap_ms=9 slider=1 slider_power=1 slider_probe=1 cpufreq=0 wifi=1 adsp=0 batt_dsp=4 batt_dsp_wait=0 sound=0 cam=0 var_apfs=1 launchd_unsecure_cache=1 sb_delay=8 backlight=2 -v"

$FB boot $WORKDIR/hakios-xnu-kernel/build/dodge-boot.img
sleep 5
$FB oem ramdisk
$FB stage $WORKDIR/ios26/system26-prune.apfs
$FB stage /tmp/payload.bin
$FB oem run
```

> [!IMPORTANT]
> **Bluetooth (`WCN7850` / Brahma v2.0, A2DP):** драйвер в ядре поддерживает работу A2DP и кнопок громкости на `3.2` Мбод (`bt=2 bt_baud=3200000`), но приватных проприетарных блобов прошивок (`brhbtfw20.tlv`, `brhbtnv20.bin`) в репозитории **нет**. Изначально собирается версия **без поддержки `3` Мбод**; если нужен готовый билд с поддержкой `3` Мбод — обращайтесь в Telegram владельца репозитория.

*(Для постоянной работы алерт-слайдера замените `slider_probe=1` на калибровку своего экземпляра `slider_cal=xU,yU,zU,xM,yM,zM,xD,yD,zD` по сырым координатам из первого прогона. Для включения звука добавьте `sound=4 sound_below=0 sound_pad=1 sound_pause=0`.)*

---

### Шаг 7. SSH и снятие лога после возврата в `xnuloader`

Подключение по SSH (IP смотреть в **Настройки → Wi-Fi → (i)**):
```bash
ssh -i "$WORKDIR/ssh/id_phone" root@IP_ТЕЛЕФОНА
scp -O -i "$WORKDIR/ssh/id_phone" /локальный/файл root@IP_ТЕЛЕФОНА:/var/tmp/
```

Снятие лога и возврат в Android (после срабатывания `loader_return_after` `xnuloader` сам перерисует экран с SPMI-меню `Reboot to Android` / `Reset USB`, при ошибках USB автоматически выполнит `usb_reinit()`, а `download:` использует ping-pong двойную буферизацию до `~335 MiB/s`):
```fish
$FB oem logdump
$FB get_staged $WORKDIR/logs/ios26_runN.log
$FB reboot
```
*(Вернуться в Android или принудительно сбросить USB можно также напрямую кнопками `Vol+`/`Vol-` и `Power` в меню загрузчика.)*

---

## Проверки и дополнительные материалы

- Проверка документации, плат, Kconfig и `boot-args` (строго внутри `distrobox enter hakios-ubuntu`):
  ```bash
  distrobox enter hakios-ubuntu -- bash -c 'cd "$WORKDIR/hakios-xnu-kernel" && make lint boards-check kconfig-check docs-check'
  ```
- См. также: [Статус портирования](dodge-status.md) · [Структура папок](dodge-layout.md) · [QEMU](qemu.md) · [Заметки по загрузке Darwin 26](darwin26-boot.md)
