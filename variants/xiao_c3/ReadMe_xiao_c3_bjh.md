# Readme for Xiao C3 and fixes to BjH

## Power consumption C3
- Stock MeshCore branch: 29.5 mA (48 mA when measured)
- PowerSave on (via CLI): 9.4 mA
- DeepSleep??

### PowerSaving & BLE Sleep (`POWERSAVING_BLE_SLEEP=1`)
- CLI commands: `powersaving on`, `powersaving off`, `powersaving`
- With `powersaving on` and `POWERSAVING_BLE_SLEEP=1` enabled on the `Xiao_C3_companion_radio_ble_sensors*` envs, BLE is disabled after **120 s** (`POWERSAVING_FIRSTSLEEP_SECS`) of inactivity (and when the OLED is off) and the ESP32-C3 enters light sleep (`board.sleep(30)`).
- Wakes on LoRa RX (`DIO1` / `D1`) or pressing the user button (`D0` / `GPIO2`, which also re-enables BLE for 120 s).
- **Measurement note:** Having USB plugged into a PC holds a `NO_LIGHT_SLEEP` power lock (`PowerSaving::updateUsbPowerLocks()`), so measure power consumption on battery or a 5 V power supply rather than a PC USB port.

## Hardware Pinout & I2C Addresses (`variants/xiao_c3/platformio.ini`)
- **User Button:** `D0` (`GPIO2`, active LOW, internal pull-up) — wakes OLED & BLE, cycles pages, long-press on **WiFi OTA Update** starts OTA
- **I2C:** `SDA = D6` (`GPIO21`), `SCL = D7` (`GPIO20`)
- **LoRa SX1262:** `DIO1 = D1` (`GPIO3`), `RESET = D2` (`GPIO4`), `BUSY = D3` (`GPIO5`), `NSS = D4` (`GPIO6`), `RXEN = D5` (`GPIO7`)
- **I2C Addresses:**
  - OLED (`SSD1306` / `SH1106`): `0x3C`
  - `INA3221`: `0x40` (overridden from MeshCore's default `0x42`)
  - `BME280`: `0x76` / `0x77` (auto-probed)
  - `INA226` (on `Xiao_C3_sensor`): `0x41` (overridden from MeshCore's default `0x44`)

## GIT fix for fork of fork
- **A** – Original upstream repository.
- **B** – Someone else's fork of A.
- **C** – Your fork of B.

```bash
git remote add parent https://github.com/other-person/B.git
git remote add upstream https://github.com/original-owner/A.git
```

### B, fork of A
```bash
git remote add parent https://github.com/IoTThinks/MeshCore.git
```

### A, original
```bash
git remote add upstream https://github.com/meshcore-dev/MeshCore.git
# if error, remove upstream first:
git remote remove upstream
```

## Check path
```text
git remote -v
origin    https://github.com/bjornh2/MeshCorePowerSave.git (fetch)
origin    https://github.com/bjornh2/MeshCorePowerSave.git (push)
parent    https://github.com/IoTThinks/MeshCore.git (fetch)
parent    https://github.com/IoTThinks/MeshCore.git (push)
upstream  https://github.com/meshcore-dev/MeshCore.git (fetch)
upstream  https://github.com/meshcore-dev/MeshCore.git (push)
```

## Pull changes from remote C, B and A

### This pulls changes from your own fork (C), not B or A
```bash
git pull origin main
```

### Fetch updates from fork (B)
```bash
git fetch parent
git checkout main
git merge parent/main
git push origin main
```
*(or go to GitHub and press the "Sync" button)*

### Sync new branches from parent (B) to your fork (C)
*(GitHub's web "Sync" button only updates existing branches and will not create new branches from `parent`.)*

1. Fetch and list branches in `parent`:
   ```powershell
   git fetch parent --prune
   git branch -r
   ```
2. Push a single new branch directly to `origin` (or check it out locally first):
   ```powershell
   git push origin "refs/remotes/parent/<branch-name>:refs/heads/<branch-name>"

   # Or also create a local branch:
   git checkout -b <branch-name> parent/<branch-name>
   git push -u origin <branch-name>
   ```
   Example for `Dev-PS19`:
   ```powershell
   git fetch parent
   git push origin refs/remotes/parent/Dev-PS19:refs/heads/Dev-PS19

   # Optional: check out a local tracking branch afterward
   git checkout -b Dev-PS19 origin/Dev-PS19
   ```
3. Or sync all new branches from `parent` to `origin` (skipping `main`; without `--force`, diverged branches on `origin` will not be overwritten):
   ```powershell
   git fetch parent --prune
   git for-each-ref --format="%(refname:short)" refs/remotes/parent |
     Where-Object { $_ -ne "parent/HEAD" -and $_ -ne "parent/main" } |
     ForEach-Object {
       $b = $_ -replace "^parent/", ""
       git push origin "refs/remotes/parent/${b}:refs/heads/${b}"
     }
   ```

### To get updates directly from A
Useful if B hasn't incorporated the latest changes from A.
> **Caution:** Merging `upstream/main` directly instead of `parent/main` can introduce merge conflicts with `IoTThinks/MeshCore` PowerSaving changes.

```bash
git fetch upstream
git merge upstream/main
git push origin main
```

## Custom Environments & Modified Files
- **Custom Xiao C3 envs** in `variants/xiao_c3/platformio.ini`:
  - `Xiao_C3_companion_radio_ble_sensors` (SSD1306 OLED + BLE sleep + BME280/INA3221)
  - `Xiao_C3_companion_radio_ble_sensors_ota` (adds Wi-Fi OTA)
  - `Xiao_C3_companion_radio_ble_sensors_sh1106` (SH1106 OLED variant)
  - `Xiao_C3_sensor` (standalone sensor node with INA226/INA3221/BME280/SSD1306)
- **Files modified for companion Wi-Fi OTA** (helpful to watch during future merges):
  - `variants/xiao_c3/platformio.ini`
  - `src/helpers/esp32/SerialBLEInterface.h` & `src/helpers/esp32/SerialBLEInterface.cpp`
  - `examples/companion_radio/MyMesh.h` & `examples/companion_radio/MyMesh.cpp`
  - `examples/companion_radio/ui-new/UITask.cpp`
  - `examples/companion_radio/main.cpp`

## RV monitoring
RV - MeshCore Sensor with powersave -> `(10mA * 5V) = 0.05W * 24h * 30 days = 36Wh / 12V = 3Ah`
- Repeaters
- HA - MeshCore addon

## OTA over WiFi (`Xiao_C3_companion_radio_ble_sensors_ota`)

### Added the companion OTA state machine
1. Briefly flushes any pending BLE CLI reply, saves dirty contacts, disables `PowerSaving` / light sleep, and unloads BLE (`bluetooth_interface.deinit()` / `BLEDevice::deinit(true)`).
2. Starts an open (no password) `MeshCore-OTA` Wi-Fi SoftAP and lightweight built-in `WebServer` + `Update.h` uploader at `http://192.168.4.1/update` (`/` redirects to `/update`).
3. Updates the OLED through `Stopping BLE...` → `Starting WiFi...` → `WiFi OTA Ready` (showing `AP: MeshCore-OTA`, `192.168.4.1/update`, `Status: WiFi Ready`, and live `Timeout: XXs` countdown) → `Status: Uploading` (showing KB written) → `OTA Complete! / Rebooting...`.
4. Reboots automatically if no upload has started within **180 s** (`OTA_TIMEOUT_SECS=180`, paused while an upload is actively in progress so flashing is never interrupted).

### Important Partition & Flash Limits
- Uses `min_spiffs.csv`, giving two OTA slots (`app0` / `app1`) of **1,966,080 bytes (1,920 KB)** each.
- Current `firmware.bin` size is **1,869,488 bytes** (~94 KB headroom). **Do not** re-add `${esp32_ota.lib_deps}` (`ESPAsyncWebServer` / `AsyncElegantOTA`) to `Xiao_C3_companion_radio_ble_sensors_ota` — that pushes `firmware.bin` to ~1.98 MB and overflows the OTA partition.
- **SPIFFS is preserved:** OTA only flashes the inactive app partition, keeping contacts, channels, identity, and preferences intact (assuming the device was already flashed with `min_spiffs.csv`).

### How to Use
1. Build and flash `Xiao_C3_companion_radio_ble_sensors_ota` once over USB (required initially so the OTA-capable firmware and `min_spiffs.csv` layout are on the device):
   ```powershell
   pio run -e Xiao_C3_companion_radio_ble_sensors_ota -t upload
   ```
2. For subsequent OTA updates, build the `.bin`:
   ```powershell
   pio run -e Xiao_C3_companion_radio_ble_sensors_ota
   ```
3. Trigger OTA either by sending `start ota` via the companion CLI or cycling the OLED menu to **WiFi OTA Update** and long-pressing the button (`D0`).
4. Connect to the open Wi-Fi AP **`MeshCore-OTA`**, open **`http://192.168.4.1/update`** in a browser, and upload the non-merged `.pio/build/Xiao_C3_companion_radio_ble_sensors_ota/firmware.bin`.
