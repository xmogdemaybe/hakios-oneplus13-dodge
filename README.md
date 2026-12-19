# HakiOS — OnePlus 13 (`dodge`, SM8750) / iOS 26.6.2 (`23G90`)

Форк [oosexgang/hakios-xnu-kernel](https://github.com/oosexgang/hakios-xnu-kernel) (`upstream`) для запуска **iOS 26.6.2 (`23G90`)** на **OnePlus 13 (`dodge`, Snapdragon 8 Elite / SM8750)** поверх **XNU `xnu-12377.121.6`**.

> [!IMPORTANT]
> В репозитории **нет** проприетарных файлов Apple, прошивок Android, образов IPSW, Wi-Fi паролей или SSH-ключей. Всё собирается локально из ваших файлов и хранится в `.gitignore` или вне репозитория.
> Запуск выполняется **в RAM (`fastboot boot`)** — без записи на UFS-накопитель телефона.

---

## Кратко о текущем состоянии

- **Железо:** 8 ядер CPU, `~9.0 GiB` RAM без `ARM_LARGE_MEMORY`, **GPU Adreno 830 + Metal** (Mesa 26.2.5 `fd6`/`ir3` + `air` + `HakiosMetal`, `45–60 FPS`, `0` гонок и таймаутов HFI, YCbCr `500`/`540` shadow, фикс unaligned SSBO `compute_average_luma`), дисплей `1440×3168` + аппаратная подсветка DCS `0x51`, тачскрин Synaptics S3910 (переживает сон/пробуждение), кнопки SPMI v7, вибромотор `PMIH010x`, алерт-слайдер `AK09970` (Ring / Silent / DND HUD), аудио **AudioReach + `AW88230`** (стартовая громкость `0%`).
- **Сеть, Bluetooth и система:** Wi-Fi `WCN7850` (`ath12k.o` + автоподъём за ~`0.16 с`), **Bluetooth `WCN7850` / Brahma v2.0** (UART SE14 H4, A2DP + кнопки громкости без заиканий; приватных блобов прошивок в репозитории нет — изначально собирается версия без поддержки `3` Мбод, за билдом с поддержкой `3` Мбод обращайтесь в Telegram владельца репозитория), Dropbear SSH/SCP по Wi-Fi, батарея / ADSP (`batt_dsp=4` + `ChargerData`), стабильные Safari / Настройки / Библиотека приложений, загрузчик `xnuloader` с неблокирующим SPMI-меню (`Reboot to Android` / `Reset USB`), перерисовкой экрана, авто-восстановлением USB после возврата из XNU (`oem logdump`) и ping-pong двойной буферизацией загрузки по USB (`3202 MiB` за `9.559 с`, `335 MiB/s`, `1.78×`).

---

## Документация порта OnePlus 13 (`dodge`)

| Раздел | Файл | Содержание |
| --- | --- | --- |
| **1. Статус и дорожная карта** | [Documentation/dodge-status.md](Documentation/dodge-status.md) | Что работает, Known Issues GPU/Metal, план портирования (Redmi K90, Xiaomi 15 `dada`, `data-a-live`, безопасность UFS `LUN0`) |
| **2. Структура папок** | [Documentation/dodge-layout.md](Documentation/dodge-layout.md) | Устройство репозитория, рабочего каталога `$WORKDIR` и матрица соответствия образов (`GPU/Metal` vs `gpu=0`) |
| **3. Сборка и запуск с нуля** | [Documentation/dodge-building.md](Documentation/dodge-building.md) | Полный гайд локальной сборки (включая `distrobox`, `ath12k`, Mesa/Metal, SSH, образы, `fish`-блоки запуска) и CI-артефакт `./run.sh` |

---

## Ветки и теги

- `dodge-ios26-23G90-stage1-8core` (`ca8fa8a4`) — Stage 1 (8 ядер, дисплей/подсветка, тач, кнопки, `SpringBoard`).
- `dodge-ios26-23G90-stage2-wifi-ssh` (`475f93b4`) — Stage 2 + 3 (Wi-Fi `WCN7850`/`ath12k` + авто-bringup + SSH).
- `common` — основная ветка: `~9.0 GiB` RAM, GPU Adreno 830 + Metal (Mesa 26.2.5 + `HakiosMetal`, `45–60 FPS`, null-`zsbuf`/YCbCr `500`/`540`, `gpu_cached`/`gpu_coherent`, GPU-копия unaligned RO SSBO, `LoadActionLoad` zero-clear + `write_texture_2d` `src_type`), Battery / ADSP (`batt_dsp=4`, `ChargerData`), Хаптик (`PMIH010x`, `haptic=4`), Алерт-слайдер (`AK09970`, `slider=1 slider_power=1`), Аудио (`AudioReach` + `AW88230`), Bluetooth (`WCN7850` / Brahma v2.0 A2DP), `v3-peer0-fix` для Wi-Fi и обновлённый `xnuloader` (таймауты USB, WDT, авто-`usb_reinit()`, SPMI-меню, ping-pong double-buffer download `335 MiB/s`).
- Подробности оригинального проекта HakiOS см. в [Documentation/README.md](Documentation/README.md) и [CONTRIBUTING.md](CONTRIBUTING.md).

## Лицензия

Исходный код HakiOS — MIT (`LICENSES/preferred/MIT`); компоненты XNU / Apple и расширения ядра — APSL 2.0 (`LICENSES/other/APSL-2.0`), см. [NOTICE.md](NOTICE.md).
