# Статус портирования — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

> [!IMPORTANT]
> Все пункты в таблице «Что уже работает» проверены на реальном устройстве **OnePlus 13 (`dodge`, Snapdragon 8 Elite / SM8750)** при запуске в RAM (`fastboot boot`), без записи на UFS-накопитель.

---

## 1. Что уже работает

| Компонент | Статус | Детали / реализация |
| --- | --- | --- |
| **CPU (8 ядер)** | Работает | Все 8 ядер SM8750 онлайн (`0 100 200 300 400 500 10000 10100`), GICv3 redistributor stride `0x40000` |
| **RAM** | Работает | `~9.0 GiB` (`MAX_MEM_SIZE = 0x240000000`, `9215 MiB` / `5965 MiB` `sane_size` после ramdisk) без `ARM_LARGE_MEMORY` (`BOOTSTRAP_TABLE_SIZE * 32`, `ZONE_MAP_VA_SIZE = 16 GiB`) |
| **Дисплей и подсветка** | Работает | `1440×3168` (`fb_base = 0xfc800000`), аппаратный рендер Adreno 830 + Metal (`common`) или фолбэк софт-рендер (`gpu=0`), аппаратная подсветка DCS `0x51` (`8..3515`) + ползунок в Настройках/Пункте управления (`components/brightness/inject_brightness.c`) |
| **GPU Adreno 830 + Metal (`adreno8=23 metal=1`)** | Работает (`common`) | `drivers/board/adreno8/` + Mesa 26.2.5 (`fd6`/`ir3` + `air`, `components/metal/tools/mesa26/a830.patch`) + `HakiosMetal`: аппаратно ускоренный UI (`ALL 52.88`, `HIGH 77.3%`, `p95 22.0/21.5 ms`, CC Main `50–51 FPS`, CC Media `60.0 FPS`, `GPU 58.1 C`, `/tmp/payload-gpu-inflight16.bin`, `adreno8_inflight=16`, макс `32`, `root26-darwin.apfs` SHA-256 `570995b58b597df3d83f0e33234ed5af9665b2321edf36ecf110c526fdd10030`), модульный GPU DVFS (`drivers/board/adreno8/adreno8_dvfs.inc`: `SPEED_SAFE_MAX = 10` / `832 MHz`, unscaled `raw_permille`, TSENS group `2` `90/85/95 C`, батарея `42/45 C`, `0 us` non-thermal drain, `adreno8_touch_ms = 800`, lock-free `adreno8_speed_idle_tick()`, кэшированный `adreno8_batt_cap_cached` внутри `SPEED_TICK_NS`, `scmi_perf=3 scmi_perf_mhz=0 thermal=2 psci_idle=1 adreno8_speed=12 adreno8_speed_unthrottled=1 adreno8_inflight=16`), модульный `BoardGPU` (`BoardGPU.cpp` + `BoardGPUMemory.inc` + `BoardGPUSubmit.inc`, отложенный teardown BO вне `gGPULock`, пропуск лишнего `hakios_gpu_to_memory(NULL, 0)` при `!did_flush`), async fence completion Step 3b-1 (`rwa_flush_fence`/`rwa_fence_wait`/`rwa_fence_release` в `components/metal/tools/mesa/air/air_fence.inc` + FIFO pthread `hakios.metal.completion` в `components/metal/src/metal_completion.inc`), стабильные Safari / Настройки / Библиотека приложений, `0` гонок и таймаутов HFI (`logs/ios26_metal_gpu_final.log`), null-`zsbuf` DSA guard + YCbCr `500`/`540` shadow для видео, выровненные атрибуты кэша CPU/SMMU (`gpu_cached`/`gpu_coherent`), GPU-копия unaligned RO SSBO (фикс мигания Liquid Glass), zero-clear `MTLLoadActionLoad` + `write_texture_2d` `src_type`, дефолтный `.line_width = 1.0f` (`3faeb415`), неблокирующий `rwa_flush()` (`342ec13a`), `ir3` disk cache + 4-lane FNV-1a + `_cfCache*` dedup/throttle + `last_fb` + async `rwa_dispatch_buffers()` + narrowed `needsFinish` + гейт `rw_profile=1` (`air_draw_prof.inc`), `MiniAppleARMBacklight` (`1b54dd33`), разделённый `MiniIOMobileFramebuffer` (`4699f0d2`), direct zero-copy scanout (`dodge_direct=1/2`, `2f5e81c8`) |
| **CPU / Термал / `arm64e` / PSCI C4** | Работает (`common`) | `arm64e` CPUID по умолчанию (`CPU_ARCH_ARMv8E`, фолбэк `arm64e=0`, `3b6ea9ef`), SM8750 TSENS v2 с общим MMIO-маппингом (`0x0c228000` `d0: 1..14`, `0x0c229000` `d1: 1..6`, `0x0c22a000` `gpu: 1..8`, `200 ms` stale cache, `hakios_tsens_init()` строго до `hakios_scmi_perf_init()`), динамический SCMI 4.0 governor `scmi_perf=3 scmi_perf_mhz=0 thermal=2` (раздельный термал-коридор `d0: 80..86 C` с быстрым подъёмом при `< 80 C` и `d1: 74..82 C` с лимитом `+2` ступени/тик, `90/95 C` термал-цикл, `42/45 C` лимит батареи, `550 ms` touch boost, WALT `hispeed`, lock-free v7 `state_update` QoS background cap; `scmi_perf=1/2` без изменений) и opt-in PSCI C4 retention (`psci_idle=1`, по умолчанию `psci_idle=0`: `StateID 0x00000004`, порог `560/686 us` на таймбейзе `24 MHz`, lock-free `psci_smp_idle_inhibit_until()` на `600 ms` touch + `50 ms` QoS UI expiry, quiesce-гард `psci_smp_stopping`, постоянный фолбэк в `wfi`) |
| **Статус-бар (`DynamicSplit`)** | Работает (`common`) | `components/statusbar/inject_statusbar.c` + `inject_statusbar_squishy.inc` (`6b976539`): симметричное выравнивание левой и правой зон на `+/- 30.0 pt` (`ios26_sb_fix_v4.log`: `12` `applied#`, `0` skips/crashes, чистый quiesce) |
| **Тачскрин** | Работает | Synaptics S3910 (SPI SE4 CS 0), `0` битых отчётов (`bad=0`), переживает сон/пробуждение экрана; `253cde75`: убран отложенный `rwtouch` свайп из `rc.jobs.ssh`, `EDGE_*` в `inject.c` подогнаны под `480×1056 pt`, добавлены проверки SPMI EE0/RPMh/decode в `synaptics.c` |
| **Кнопки** | Работает | SPMI v7 (`channel 581` PON, `channel 610` GPIO6, `buttons_swap=1`), `0` ошибок при одновременной работе с тачем |
| **iOS 26 UI (`SpringBoard` / `backboardd`)** | Работает | `system26-prune-metal.apfs` (`--prune --metal`, или `system26-prune.apfs` `3.05 GiB` для `gpu=0`), патчи `inject*.c` под `23G90`, `0` крашей `backboardd`, стабильные Safari / Настройки / Библиотека приложений; опциональные статичные обои `/hakios/wallpaper.jpg` (`CUSTOM_WALLPAPER`, только фоновый слой `ctx.level < 0.0`) |
| **Wi-Fi (`WCN7850` / `peach_v2`)** | Работает | `ath12k.o` (`v3-peer0-fix` в `kernel/ath12k/build.sh`) + `mhi` lease handoff; автоматический bring-up в `oem run` за ~`0.16 с` (`wififw`), iOS 26 `908`-байтный `ASSOCIATE`, прерывание скана при Join, автоподключение через `fw/network`, DHCP (`en0`), проверен трафик в Safari и переподключение через Настройки (`2.4 ГГц`) |
| **SSH и SCP по Wi-Fi** | Работает | `dropbear` + `mksh` (`/hakios/bin/sh`) + `scp` (`darwin/userland/ssh.sh` в `$IOS/obj-ssh`, `darwin/userland/rc.jobs.ssh`), авторизация только по Ed25519-ключам |
| **Battery / ADSP (`batt_dsp=4`)** | Работает | `drivers/board/battery_adsp.c` + `drivers/iokit/BoardBattery.cpp`: SM8750 `PAS 36` (`adsp_dtb`) + `PAS 1` (`adsp`, `/fw` из `ADSP_FW`, 64-битный `pas_load()` за ~`2.3 с` вместо `17.3 с`, `batt_dsp_wait=0` с ожиданием `/fw`, первый опрос на `+5.0 с` после `launchd`), `SMP2P`, `GLINK` (`IPCRTR`, `adsp_apps`, `PMIC_RTR_ADSP_APPS`), `QRTR`, `GPR`, read-only опрос OPlus PMIC + `ChargerData` (зелёная индикация зарядки в Настройки → Аккумулятор) и чистый перезапуск ADSP при повторном `oem run` |
| **Хаптик (`PMIH010x`, `haptic=4`)** | Работает | `drivers/board/haptic_pmih.inc`: Qualcomm `PMIH010x hv-haptics` по SPMI v7 (`channels 648..650`, `7692 us`, `2400 mV`, `brake ff 3f 1f`, `hakios_spmi_lock()`), воспроизведение `/dev/hakios-haptic` из `HakiosAudio` с короткими кликами (`haptic_tap_ms=9`, 1 мс опрос, смягчённая кривая амплитуды), проверено `104` тапа / `9` вибраций (`0` fault'ов, `15006` чтений SPMI `0 failed`) |
| **Алерт-слайдер (`AK09970`, `slider=1 slider_power=1`)** | Работает | `drivers/board/slider_ak09970.inc` + `arch/arm64/boot/src/op13_wifi/op13_slider_rpmh.h` (`pm_humu_l1` / `0x40700`, `1800 mV`) + `inject.c` + `inject_sb.c`: 3 положения (Звонок / Без звука / Не беспокоить), быстрая готовность UI в `SpringBoard` (`23G90`, `+1.8 с` вместо 20 с таймера), нативный HUD с иконкой луны для DND и системный `DNDModeAssertionService` (`donotdisturbd`) с XPC-ретраями |
| **Аудио (`AudioReach` + `AW88230`, `sound=4`)** | Работает | `drivers/board/sound_reach.inc`, `sound.c`, `speaker.c`: AudioReach графы `0x4005`/`0x4001` поверх `adsp_apps` GPR (`batt_dsp=4`), `lowdma` DDR-буфер (`SMMU 0x1001/0x80` + `0x1041/0x20`), два усилителя `AW88230` (`0x35`/`0x34`, I2C `72/73`, I2S1), стартовая громкость `0%` без race-окна, живой звук в Safari и системе (`0` underflows, `0` dropped) |
| **Bluetooth (`WCN7850` / Brahma v2.0, `bt=2`)** | Работает | `drivers/board/bt_wcn7850.c` + `bt_wcn7850_qca.h`: UART SE14 H4 (`0x898000`, GIC INTID 493), SPMI `BT_EN` (`0x58a`), Skywalk `com.apple.uart.sk.bluetooth`, `BTAudioHALPlugin.driver`; проверен A2DP + кнопки громкости без заиканий (`0 dropped`, `3.2 Mbaud` через Peri + фикс `tag 27`). **Важно:** приватных блобов прошивок (`brhbtfw20.tlv`, `brhbtnv20.bin`) в репозитории нет, изначально собирается версия **без поддержки `3` Мбод** — если нужен билд с поддержкой `3` Мбод, обращайтесь в Telegram владельца репозитория |
| **Загрузчик `xnuloader` (USB / WDT / SPMI-меню)** | Работает | `arch/arm64/boot/`: `loader_return_after` возвращает управление в `xnuloader` с перерисовкой экрана (`console_banner()` + меню), таймауты `download:` (`5000 ms`) и `fb_reply` (`1500 ms`), `USB->abort_xfer()`, периодический WDT-pet (`host_last_cmd` сбрасывается при возврате), авто-`usb_reinit()` при ошибках `USB->send()` (восстанавливает USB-C PD после `batt_dsp=4`), неблокирующее SPMI-меню ниже арта (`[1] Reboot to Android` через `PSCI_SYSTEM_RESET`, `[2] Reset USB`), ping-pong двойная буферизация `download:` (`3202 MiB` за `9.559 с` вместо `17.006 с`, `335 MiB/s`, `1.78×`) |

---

## 2. Известные проблемы (Known Issues — `perf/ir3-cache-and-profile` / GPU Metal `v14`)

Ниже перечислены известные визуальные артефакты и следующие цели оптимизации текущего GPU/Metal-среза:

- Следующая ветка производительности (после `v14`): оверхед `fd6_draw_vbo` в Пункте управления, управление частотами CPU/GPU, задержки `iconservicesagent` и read-only кэш Fossilize. (Опциональные `/hakios/wallpaper.jpg` с фильтрацией `ctx.level < 0.0` проверены в `ios26_60fps_v14.log`; белые SF Symbols в **Настройках** починены в `4583c29b`; контур батареи в статус-баре, колокольчик в Ringer HUD / Настройках и контролы видео в Safari — в `3faeb415`.)
- Гонка анимации колокольчика при быстром переключении алерт-слайдера (Ring ↔ Silent) в `Settings`.

---

## 3. Что осталось портировать

### А. Ускоряемый порт за счёт донорских форков SM8750 / iOS 26 + базы `hakios_devices_dodge`

Большинство оставшихся драйверов существенно проще портировать, опираясь на активные форки именно под **SM8750 и iOS 26.6.2 (`xnu-12377`)**:
- **Redmi K90 (`iola1999` / `annibale`)** — тот же SoC SM8750, GPU Adreno 830, Wi-Fi/BT WCN7850 и iOS 26.6.2;
- **Xiaomi 15 (`dada` — `superboyyy/hakios-arm64e-dada` и `ShueiTsuki/data-a-live`)** — SM8750 / Adreno 830 (SCMI CPU freq, AudioReach SMMU `0x1001`, SMMU `HUPCF`, `dadaboost`, read-only UFS);
- **`Filarh`** (оптимизации Metal) и **`telegdyd`** (сон ядер / RPMh).

Аппаратные параметры платы **OnePlus 13** (усилители, прошивки, тайминги, пины/клоки) всегда берутся строго из `hakios_devices_dodge` (`a13be6f`, iOS 16.5):

| Компонент | Что уже есть / как переносится |
| --- | --- |
| **Оптимизации GPU / Metal (полировка)** | Базовый стек Adreno 830 + Mesa 26.2.5 + `HakiosMetal` уже работает на `common` (`45–60 FPS`); далее — фикс перечисленных выше визуальных багов, `HUPCF` в SMMU-контексте GPU (`0316` из `data-a-live`, чтобы чтение невалидного адреса возвращало `0` вместо зависания GPU), тач-буст (`dadaboost=1500 ms` / GPU `>= 734 MHz` из `hakios-dada`), а также оптимизации (`setCull`, HSR, planar `IOSurface`) из `Filarh` |
| **Частоты CPU (SCMI / `cpucp`)** | Прямой перенос на SM8750 `dodge` по референсу `hakios_dada_cpu.c` (`hakios-dada`): mailbox `cpucp` (`0x17830000`), `SCMI_SHMEM` (`0x17b4e000`), `SCMI_PERF = 0x13` (кластеры + governor) и `SCMI_QCOM = 0x80` (`dadamemlat=1` для DDR/LLCC) — уберёт зависимость от частот загрузчика |
| **Видеодекодер Iris VPU** | Общий блок SM8750 (`annibale_iris.c` / HFI Gen2) + `fw-video/vpu35_4v.mbn` из `hakios_devices_dodge` |
| **Сон ядер / энергосбережение** | Частично (`psci_idle=1`) | Opt-in C4 retention (`psci_idle=1`, `StateID 0x00000004`, `560/686 us` `24 MHz`, lock-free `psci_smp_idle_inhibit_until()` на `600 ms` touch + `50 ms` QoS UI expiry, `psci_smp_stopping`, фолбэк `wfi`) реализован в `arch/arm64/kernel/psci_smp.c`; далее — более глубокий `soc_sleep.c` (RPMh TCS sleep sets) |
| **Ядерный read-only UFS и безопасность `LUN0`** | Путь `data-a-live` (`DME_HIBERNATE_EXIT` + `START STOP UNIT` на `WLUN 0xD0` + passthrough SMMU stream `0x60`) / `annibale_ufshc.c` на `ufshc@1d84000` (UFSHCI 4.0 + MCQ, `IRQ GIC_SPI 0x109`) с **жёстким запретом записи в `LUN0`** (`/dev/block/sda`, инцидент `ios-topaz` со сносом GPT). Перед любыми тестами UFS обязателен бэкап первого и последнего `1 MiB` `LUN0` + `persist`, `modemst1`, `modemst2`, `fsg`, `fsc` |

### Б. Готового порта под SM8750 нет (дальние задачи / с нуля)

| Компонент | Сложность / детали |
| --- | --- |
| **Сотовая связь (модем LTE/5G, звонки, SMS, SIM)** | Самая сложная задача: нет `MPSS`/`IPA`/QMI-слоя под SM8750 и связки с `CommCenter` |
| **Камеры (сенсоры / ISP / CAMSS / CCI)** | В донорах сенсоры другие; под OnePlus 13 нужно поднимать с нуля по Android DT |
| **Датчики (`SSC`: гироскоп, акселерометр, свет/приближение)** | База `ssc.c`/`imu.c` есть для других плат, под SM8750 не адаптирована |
| **UFS R/W и хранение `/private/var` / DSU на флешке** | Сейчас `/private/var` живёт в RAM-диске (~4.5 GiB из ~9.0 GiB RAM); запись на UFS запрещена до полной изоляции драйвера и бэкапа GPT + калибровочных разделов |
| **5 ГГц Wi-Fi / доп. CLI-утилиты / USB-C (ADB/PD/DP)** | `5 GHz` железо работает (фиксировалось в логах), но из-за принудительного пассивного скана на Peach большинство ТД пропускается и по умолчанию используется `2.4 GHz`; в SSH только `mksh` + `ps` (без `busybox`/`toybox`); USB в XNU не работает |

---

См. также: [План разработки](dodge-plan.md) · [Структура папок](dodge-layout.md) · [Гайд по сборке и запуску](dodge-building.md) · [AGENTS.md](../AGENTS.md)
