# Статус портирования — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

> [!IMPORTANT]
> Все пункты в таблице «Что уже работает» проверены на реальном устройстве **OnePlus 13 (`dodge`, Snapdragon 8 Elite / SM8750)** при запуске в RAM (`fastboot boot`), без записи на UFS-накопитель.

---

## 1. Что уже работает

| Компонент | Статус | Детали / реализация |
| --- | --- | --- |
| **CPU (8 ядер)** | Работает | Все 8 ядер SM8750 онлайн (`0 100 200 300 400 500 10000 10100`), GICv3 redistributor stride `0x40000` |
| **RAM** | Работает | `~9.0 GiB` (`MAX_MEM_SIZE = 0x240000000`, `9215 MiB` / `5965 MiB` `sane_size` после ramdisk) без `ARM_LARGE_MEMORY` (`BOOTSTRAP_TABLE_SIZE * 32`, `ZONE_MAP_VA_SIZE = 16 GiB`) |
| **Дисплей и подсветка** | Работает | `1440×3168` (`fb_base = 0xfc800000`), аппаратный рендер Adreno 830 + Metal (`feat/gpu-adreno8-metal`) или фолбэк софт-рендер (`gpu=0`), аппаратная подсветка DCS `0x51` (`8..3515`) + ползунок в Настройках/Пункте управления (`components/brightness/inject_brightness.c`) |
| **GPU Adreno 830 + Metal (`adreno8=23 metal=1`)** | Работает (`feat/gpu-adreno8-metal`) | `drivers/board/adreno8/` + Mesa 26.2.5 (`fd6`/`ir3` + `air`, `components/metal/tools/mesa26/a830.patch`) + `HakiosMetal`: аппаратно ускоренный UI (`45–60 FPS`), стабильные Safari / Настройки / Библиотека приложений, `0` гонок и таймаутов HFI (`logs/ios26_metal_gpu_final.log`) |
| **Тачскрин** | Работает | Synaptics S3910 (SPI SE4 CS 0), `0` битых отчётов (`bad=0`), переживает сон/пробуждение экрана |
| **Кнопки** | Работает | SPMI v7 (`channel 581` PON, `channel 610` GPIO6, `buttons_swap=1`), `0` ошибок при одновременной работе с тачем |
| **iOS 26 UI (`SpringBoard` / `backboardd`)** | Работает | `system26-prune-metal.apfs` (`--prune --metal`, или `system26-prune.apfs` `3.05 GiB` для `gpu=0`), патчи `inject*.c` под `23G90`, `0` крашей `backboardd`, стабильные Safari / Настройки / Библиотека приложений |
| **Wi-Fi (`WCN7850` / `peach_v2`)** | Работает | `ath12k.o` (`v3-peer0-fix` в `kernel/ath12k/build.sh`) + `mhi` lease handoff; автоматический bring-up в `oem run` за ~`0.16 с` (`wififw`), iOS 26 `908`-байтный `ASSOCIATE`, прерывание скана при Join, автоподключение через `fw/network`, DHCP (`en0`), проверен трафик в Safari и переподключение через Настройки (`2.4 ГГц`) |
| **SSH и SCP по Wi-Fi** | Работает | `dropbear` + `mksh` (`/hakios/bin/sh`) + `scp` (`darwin/userland/ssh.sh` в `$IOS/obj-ssh`, `darwin/userland/rc.jobs.ssh`), авторизация только по Ed25519-ключам |
| **Battery / ADSP (`batt_dsp=4`)** | Работает | `drivers/board/battery_adsp.c` + `drivers/iokit/BoardBattery.cpp`: SM8750 `PAS 36` (`adsp_dtb`) + `PAS 1` (`adsp`, `/fw` из `ADSP_FW`, 64-битный `pas_load()` за ~`2.3 с` вместо `17.3 с`, `batt_dsp_wait=0` с ожиданием `/fw`, первый опрос на `+5.0 с` после `launchd`), `SMP2P`, `GLINK` (`IPCRTR`, `adsp_apps`, `PMIC_RTR_ADSP_APPS`), `QRTR`, `GPR`, read-only опрос OPlus PMIC + `ChargerData` (зелёная индикация зарядки в Настройки → Аккумулятор) и чистый перезапуск ADSP при повторном `oem run` |
| **Хаптик (`PMIH010x`, `haptic=4`)** | Работает | `drivers/board/haptic_pmih.inc`: Qualcomm `PMIH010x hv-haptics` по SPMI v7 (`channels 648..650`, `7692 us`, `2400 mV`, `brake ff 3f 1f`, `hakios_spmi_lock()`), воспроизведение `/dev/hakios-haptic` из `HakiosAudio` с короткими кликами (`haptic_tap_ms=9`, 1 мс опрос, смягчённая кривая амплитуды), проверено `104` тапа / `9` вибраций (`0` fault'ов, `15006` чтений SPMI `0 failed`) |
| **Алерт-слайдер (`AK09970`, `slider=1 slider_power=1`)** | Работает | `drivers/board/slider_ak09970.inc` + `arch/arm64/boot/src/op13_wifi/op13_slider_rpmh.h` (`pm_humu_l1` / `0x40700`, `1800 mV`) + `inject.c` + `inject_sb.c`: 3 положения (Звонок / Без звука / Не беспокоить), быстрая готовность UI в `SpringBoard` (`23G90`, `+1.8 с` вместо 20 с таймера), нативный HUD с иконкой луны для DND и системный `DNDModeAssertionService` (`donotdisturbd`) с XPC-ретраями |
| **Возврат / ребут** | Работает | `loader_return_after` возвращает управление в `xnuloader` с дампом лога (`oem logdump`); `fastboot reboot` (`PSCI_SYSTEM_RESET`) перезагружает в Android |

---

## 2. Известные проблемы (Known Issues — `feat/gpu-adreno8-metal`)

Ниже перечислены известные визуальные артефакты текущего GPU/Metal-среза (запланированы на следующий полировочный этап):

- Едва заметная микропунктирная диагональ под 45° на части векторных иконок (`primitive_coverage`: `discard_fragment` + `fwidth` → `OPC_KILL`).
- Отсутствуют белые SF Symbols в нескольких строках **Настроек** и контур батареи в статус-баре.
- Периодическая инверсия светлого/тёмного контраста Liquid Glass и статус-бара на чёрном фоне (`MobileTimer` / выборка яркости фона).
- Пустые белые карточки виджетов в Today View при сборке образа с флагом `--prune` (из-за вырезанных приложений-провайдеров в `PRUNED_APPS`).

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
| **Оптимизации GPU / Metal (полировка)** | Базовый стек Adreno 830 + Mesa 26.2.5 + `HakiosMetal` уже работает на `feat/gpu-adreno8-metal` (`45–60 FPS`); далее — фикс перечисленных выше визуальных багов, `HUPCF` в SMMU-контексте GPU (`0316` из `data-a-live`, чтобы чтение невалидного адреса возвращало `0` вместо зависания GPU), тач-буст (`dadaboost=1500 ms` / GPU `>= 734 MHz` из `hakios-dada`), а также оптимизации (`setCull`, HSR, planar `IOSurface`) из `Filarh` |
| **Частоты CPU (SCMI / `cpucp`)** | Прямой перенос на SM8750 `dodge` по референсу `hakios_dada_cpu.c` (`hakios-dada`): mailbox `cpucp` (`0x17830000`), `SCMI_SHMEM` (`0x17b4e000`), `SCMI_PERF = 0x13` (кластеры + governor) и `SCMI_QCOM = 0x80` (`dadamemlat=1` для DDR/LLCC) — уберёт зависимость от частот загрузчика |
| **Аудио (`AudioReach` + `AW88230`)** | 2 графа `AudioReach` (`APM -> I2S_SINK` на secondary MI2S + `WR_SHARED_MEM_EP`) и SMMU stream `0x1001` на последнем нетранслирующем контекст-банке (`addr \| (1ULL << 32)`) из `hakios_dada_audio.c` + слой iOS 26 из `iola1999`, но усилители — **строго `AW88230`** из `hakios_devices_dodge` (не `CS35L43` из `dada` и не `TFA986x` из K90). **Обязательное требование:** стартовая громкость `0%` (mute) или `1%` |
| **Bluetooth (`WCN7850`, UART SE14 H4)** | Слой iOS 26 Skywalk (`annibale_bt_*`) из `iola1999` + прошивки `fw-bt/` (`peach`/`peach_v2`) и питание `pcie_bt_en` из `hakios_devices_dodge` |
| **Видеодекодер Iris VPU** | Общий блок SM8750 (`annibale_iris.c` / HFI Gen2) + `fw-video/vpu35_4v.mbn` из `hakios_devices_dodge` |
| **Сон ядер / энергосбережение** | `psci_idle.c` и `soc_sleep.c` (RPMh TCS sleep sets) из `telegdyd` с адаптацией под SM8750 |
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

См. также: [Структура папок](dodge-layout.md) · [Гайд по сборке и запуску](dodge-building.md)
