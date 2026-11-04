# v0.10.0 intermittent startup crash

## Observed failure

The v0.10.0 OTA image downloaded and flashed correctly, but the LCD sometimes stayed black after restart and rolled back to v0.9.1. Readback of the failed OTA slot matched the archived v0.10.0 image byte for byte. Direct USB installation of that same image reproduced repeated crashes before the dashboard UI started. The serial log captured:

```text
FuelDashboard v0.10.0 starting
Board initialize success
RGB bounce buffer: 20 lines
Beginning board (Waveshare:ESP32-S3-Touch-LCD-7)
GT911: Unable to initialize the I2C address
Guru Meditation Error: Core 1 panic'ed (Unhandled debug exception).
Debug exception reason: Stack canary watchpoint triggered (ipc1)
```

The GT911 address warning also appears in successful v0.9.1 and v0.10.1 boots. It is not independently evidence of a touch-controller failure. v0.10.0 eventually booted after several retries and ran with its trip data intact, which establishes that the failure was intermittent and occurred during `board->begin()` before trip migration or gauge drawing.

## Likely mechanism

The board uses GPIO 4 for the GT911 touch interrupt. The vendored touch driver calls `gpio_install_isr_service(0)` from `esp_lcd_touch_register_interrupt_callback()` during board startup. The installed Arduino ESP32-S3 libraries set `CONFIG_ESP_IPC_TASK_STACK_SIZE=1024`. The crash names the IPC task on core 1. Espressif's [Arduino issue #12650](https://github.com/espressif/arduino-esp32/issues/12650) describes the same intermittent `ipc1` stack-canary failure when GPIO ISR installation and nested interrupt work exceed that stack, and its [ESP-IDF IPC guide](https://docs.espressif.com/projects/esp-idf/en/latest/esp32s3/api-reference/system/ipc.html) states that IPC stack size may need increasing for complex callbacks.

This is a **high-confidence diagnosis**, not a complete stack trace from this unit: its backtrace was corrupted by the overflow. The crash preceded new DEF accumulation and NVS migration code, so those are unlikely to be the direct cause.

## v0.10.1 change and verification

v0.10.1 installs the GPIO ISR service in `setup()` before `board->begin()`. The vendored touch driver explicitly accepts `ESP_ERR_INVALID_STATE` from its later install call, then adds the GPIO 4 touch handler to the existing service. This matches a [hardware-tested workaround](https://github.com/lucyd-dev/LucydDeck-firmware/commit/b66f2748028fbf26b06bd2ae2dc2935261a17715) for the same failure path.

The v0.10.1 public OTA binary matched the archived hash. The LCD installed it over Wi-Fi, restarted, logged `Board begin success` and `OTA: boot health confirmation: ESP_OK`, and showed Home. Two further normal RESET actions also reached Home, with two successful board-initialization logs and no `ipc1` panic. More cold starts would strengthen the reliability evidence.

Raw serial captures remain outside the repository in `C:\Users\triss\Documents\waveshare_sdk_copy\v0.10.0_direct_usb_boot.log`, `v0.10.1_ota_install.log`, and `v0.10.1_repeat_boots.log`.
