# Isolated high-performance RGB SDK — v0.3.3 candidate

The user confirmed that `v0.3.1` and `v0.3.2` both develop the top-left display glitch after running. `v0.3.2` used partial LCD transfers and still glitched within a minute on Home and Engine. These were test candidates, not releases; the last tagged release is `v0.3.0`.

The installed Arduino ESP32 3.3.10 SDK has 32-byte data-cache lines and PSRAM XIP disabled. Espressif's [LCD FAQ](https://docs.espressif.com/projects/esp-faq/en/latest/software-framework/peripherals/lcd.html) says RGB bounce buffering needs 64-byte cache lines and recommends XIP when flash writes may interrupt PSRAM access. The [ESP32_Display_Panel guidance](https://github.com/esp-arduino-libs/ESP32_Display_Panel/blob/master/docs/envs/use_with_arduino.md) points to a high-performance Arduino SDK. No matching high-performance package was published for core 3.3.10; the available `esp32-3.2.0-h` SDK matches core 3.2.0.

An isolated Arduino CLI installation with core 3.2.0 is at `C:\Users\triss\Documents\waveshare_sdk_copy` (a space-free path required by its GCC toolchain). The high-performance SDK archive was downloaded from `https://dl.espressif.com/AE/esp-arduino-libs/esp32-3.2.0-h.zip`, 360,151,740 bytes, SHA-256 `3D6A0CA36C644B1AD1B3B1C405423C7E2FCD947AE8BD2A733D54289C7D540B07`. The actual `qio_opi` ESP32-S3 build configuration contains `CONFIG_SPIRAM_XIP_FROM_PSRAM=1`, `CONFIG_ESP32S3_DATA_CACHE_LINE_64B=1`, and `CONFIG_COMPILER_OPTIMIZATION_PERF=1`. The normal Arduino installation has not been modified.

The candidate firmware retains the `v0.3.2` partial-refresh display code and adds start/end timestamps around periodic trip NVS saves. It compiled successfully with the isolated core and SDK for the same 8 MB FQBN.

- App image: `drafts/v0.3.3/FuelDashboard.ino.bin`, 461,104 bytes, SHA-256 `9E2FC3342D50224601BC7038D0FF86F30AD3A03719BB1EFF76AC891C4A2B9834`.
- Matching bootloader: `drafts/v0.3.3/FuelDashboard.ino.bootloader.bin`, SHA-256 `FF3D579F93B41D6A504924F6BA97837AC4178494604981D3965BC2594867F958`.
- Partition binary: `drafts/v0.3.3/FuelDashboard.ino.partitions.bin`, SHA-256 `1D9CCA96DE0FE07AD7FC0648B9878DDECD9CE565E38B589AD20FEA698ED4C80C`, byte-for-byte identical to the current 3.3.10 partition binary.
- Read-only backup of the current first 512 KiB of flash: ignored `build/backup_before_highperf_20261102.bin`, SHA-256 `D2C1EC3C1776993327A0F0429C988227B4493803603FD8C7376F87C93FFA5436`. Its bootloader, partition segment, and current `v0.3.2` app segment were hash-matched to their source images. This includes the settings/NVS region.

Next try the candidate **app image alone** at `0x10000` and verify boot, trip/Engine settings, and NVS-save logs. This avoids a bootloader change if the app starts with the current bootloader. If it does not, use the backup to restore or review a matching bootloader update; do not alter the partition table or erase NVS. The image is still a candidate: sustained visual verification is required before a release/tag.
