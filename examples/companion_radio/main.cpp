#include <Arduino.h>   // needed for PlatformIO
#include <Mesh.h>
#include "MyMesh.h"

// PowerSaving variant
#include "helpers/PowerSaving.h"

#if defined(ESP32_PLATFORM) && defined(ENABLE_COMPANION_WIFI_OTA)
  #include <WiFi.h>
  #include <WebServer.h>
  #include <Update.h>
  #ifndef OTA_TIMEOUT_SECS
    #define OTA_TIMEOUT_SECS 120
  #endif
#endif

// Believe it or not, this std C function is busted on some platforms!
static uint32_t _atoi(const char* sp) {
  uint32_t n = 0;
  while (*sp && *sp >= '0' && *sp <= '9') {
    n *= 10;
    n += (*sp++ - '0');
  }
  return n;
}

// interface manager
#include <helpers/MultiSerialInterface.h>
MultiSerialInterface interface_manager;

// include bluetooth interface
#if defined(BLE_PIN_CODE)
  #ifdef ESP32
    // include esp32 bluetooth interface
    #include <helpers/esp32/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #elif defined(NRF52_PLATFORM)
    // include nrf52 bluetooth interface
    #include <helpers/nrf52/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #elif defined(RP2040_PLATFORM)
    // include rp2040 (Pico W / CYW43) bluetooth interface
    #include <helpers/rp2040/SerialBLEInterface.h>
    SerialBLEInterface bluetooth_interface;
  #else
    #error "SerialBLEInterface is not defined for this platform"
  #endif
#endif

// include wifi interface
#ifdef ENABLE_WIFI_INTERFACE
  #ifndef WIFI_SSID
    #define WIFI_SSID ""
  #endif
  #ifndef WIFI_PWD
    #define WIFI_PWD ""
  #endif
  #ifndef TCP_PORT
    #define TCP_PORT 5000
  #endif
  #ifndef WIFI_RETRY_INTERVAL
    #if defined(RP2040_PLATFORM)
      #define WIFI_RETRY_INTERVAL 30000   // each attempt blocks loop(), so retry less often
    #else
      #define WIFI_RETRY_INTERVAL 10000   // millis between reconnect attempts
    #endif
  #endif
  #ifndef WIFI_RETRY_TIMEOUT
    #define WIFI_RETRY_TIMEOUT 5000     // RP2040: cap on how long one join may block loop()
  #endif
  #if defined(ESP32) || defined(RP2040_PLATFORM)
    #include <helpers/wifi/SerialWifiInterface.h>
    SerialWifiInterface wifi_interface;
  #else
    #error "SerialWifiInterface is not defined for this platform"
  #endif
#endif

// include usb interface
#if defined(ENABLE_USB_INTERFACE)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface usb_serial_interface;
#endif

// include ethernet interface
#if defined(ETHERNET_ENABLED)
  #include <helpers/ethernet/EthernetInterface.h>
  ETHERNET_CLASS ethernet_interface;
#endif

// include hardware serial interface
#if defined(SERIAL_RX)
  #include <helpers/ArduinoSerialInterface.h>
  ArduinoSerialInterface hardware_serial_interface;
  HardwareSerial companion_serial(1);
#endif

// platform file system
#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  #include <InternalFileSystem.h>
  #if defined(QSPIFLASH)
    #include <CustomLFS_QSPIFlash.h>
    DataStore store(InternalFS, QSPIFlash, rtc_clock);
  #else
    #if defined(EXTRAFS)
      #include <CustomLFS.h>
      CustomLFS ExtraFS(0xD4000, 0x19000, 128);
      DataStore store(InternalFS, ExtraFS, rtc_clock);
    #else
      DataStore store(InternalFS, rtc_clock);
    #endif
  #endif
#elif defined(RP2040_PLATFORM)
  #include <LittleFS.h>
  DataStore store(LittleFS, rtc_clock);
#elif defined(ESP32)
  #include <SPIFFS.h>
  DataStore store(SPIFFS, rtc_clock);
#endif

/* GLOBAL OBJECTS */
#ifdef DISPLAY_CLASS
  #include "UITask.h"
  UITask ui_task(&board, &interface_manager);
#endif

StdRNG fast_rng;
SimpleMeshTables tables;
MyMesh the_mesh(radio_driver, fast_rng, rtc_clock, tables, store);

/* END GLOBAL OBJECTS */

void halt() {
  while (1) ;
}

/* WIFI RECONNECT TRACKERS */
#ifdef ENABLE_WIFI_INTERFACE
  bool wifi_needs_reconnect = false;
  unsigned long last_wifi_reconnect_attempt = 0;
  char wifi_ssid[33] = WIFI_SSID;   // replaced by stored prefs at boot, if set
  char wifi_pwd[64] = WIFI_PWD;
  bool wifi_was_connected = false;
  bool wifi_enabled = false;   // set at boot from prefs; false also when the effective SSID is blank
#endif

void setup() {
  Serial.begin(115200);
  board.begin();

#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.begin();
#endif

#ifdef DISPLAY_CLASS
  DisplayDriver* disp = NULL;
  if (display.begin()) {
    disp = &display;
    disp->startFrame();
  #ifdef ST7789
    disp->setTextSize(2);
  #endif
    disp->drawTextCentered(disp->width() / 2, 28, "Loading...");
    disp->endFrame();
  }
#endif

  if (!radio_init()) { halt(); }

  fast_rng.begin(radio_driver.getRngSeed());

#if defined(NRF52_PLATFORM) || defined(STM32_PLATFORM)
  InternalFS.begin();
  #if defined(QSPIFLASH)
    if (!QSPIFlash.begin()) {
      // debug output might not be available at this point, might be too early. maybe should fall back to InternalFS here?
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: failed to initialize");
    } else {
      MESH_DEBUG_PRINTLN("CustomLFS_QSPIFlash: initialized successfully");
    }
  #else
  #if defined(EXTRAFS)
      ExtraFS.begin();
  #endif
  #endif
  store.begin();
  the_mesh.begin();
#elif defined(RP2040_PLATFORM)
  LittleFS.begin();
  store.begin();
  the_mesh.begin();
#elif defined(ESP32)
  SPIFFS.begin(true);
  store.begin();
  the_mesh.begin();
#else
  #error "need to define filesystem"
#endif

#ifdef BLE_PIN_CODE // 123456 by default
  if (the_mesh.getNodePrefs()->ble_pin == 0) {
#ifdef DISPLAY_CLASS
    if (disp != NULL && BLE_PIN_CODE == 123456) {
      StdRNG rng;
      the_mesh.setBLEPin(rng.nextInt(100000, 999999)); // random pin each session
    } else {
      the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
    }
#else
    the_mesh.setBLEPin(BLE_PIN_CODE); // otherwise static pin
#endif
  } else {
    the_mesh.setBLEPin(the_mesh.getNodePrefs()->ble_pin);
  }
#else
  the_mesh.setBLEPin(0);
#endif

// add bluetooth interface
#if defined(BLE_PIN_CODE)
  bluetooth_interface.begin(BLE_NAME_PREFIX, the_mesh.getNodePrefs()->node_name, the_mesh.getBLEPin());
  interface_manager.addInterface(InterfaceType::Bluetooth, &bluetooth_interface);
#endif

// add wifi interface
#ifdef ENABLE_WIFI_INTERFACE
  // use wifi ssid and password from prefs if ssid is not empty, otherwise use the build flag defaults
  if (the_mesh.getNodePrefs()->wifi_ssid[0]) {
    strcpy(wifi_ssid, the_mesh.getNodePrefs()->wifi_ssid);
    strcpy(wifi_pwd, the_mesh.getNodePrefs()->wifi_pwd);
  }
  // only start wifi if enabled and ssid is not empty
  wifi_enabled = the_mesh.getNodePrefs()->wifi_enabled;
  if (wifi_enabled && wifi_ssid[0]) {
#if defined(ESP32)
    board.setInhibitSleep(true);   // prevent sleep when WiFi is active
    WiFi.setAutoReconnect(true);

    WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info){
        if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
            WIFI_DEBUG_PRINTLN("WiFi disconnected (reason=%s). Flagging for reconnect...",
              WiFi.disconnectReasonName((wifi_err_reason_t)info.wifi_sta_disconnected.reason));
            wifi_needs_reconnect = true;
        } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
            WIFI_DEBUG_PRINTLN("WiFi connected successfully!");
            wifi_needs_reconnect = false;
        }
    });
#endif

    WIFI_DEBUG_PRINTLN("connecting to %s", wifi_ssid);

#if defined(RP2040_PLATFORM)
    // the join itself blocks inside the core (CYW43::begin busy-waits for the
    // association), so every attempt stalls the mesh loop. beginNoBlock() only skips the
    // extra DHCP wait. Give the first connect a full window, then bound the retries below.
    WiFi.beginNoBlock(wifi_ssid, wifi_pwd);
    last_wifi_reconnect_attempt = millis();   // let DHCP finish before the poll can retry
#else
    WiFi.begin(wifi_ssid, wifi_pwd);
#endif
    wifi_interface.begin(TCP_PORT);
    interface_manager.addInterface(InterfaceType::WiFi, &wifi_interface);
  } else {
    WIFI_DEBUG_PRINTLN("wifi disabled");
  }
#endif

// add usb interface
#if defined(ENABLE_USB_INTERFACE)
  usb_serial_interface.begin(Serial);
  interface_manager.addInterface(InterfaceType::USB, &usb_serial_interface);
#endif

// add ethernet interface
#if defined(ETHERNET_ENABLED)
  ethernet_interface.begin();
  interface_manager.addInterface(InterfaceType::Ethernet, &ethernet_interface);
#endif

// add hardware serial interface
#if defined(SERIAL_RX)
  companion_serial.setPins(SERIAL_RX, SERIAL_TX);
  companion_serial.begin(115200);
  hardware_serial_interface.begin(companion_serial);
  interface_manager.addInterface(InterfaceType::HardwareSerial, &hardware_serial_interface);
#endif

  the_mesh.startInterface(interface_manager);

#if ENV_INCLUDE_GPS == 1
  // Apply PowerSaving profile for GPS
  if (sensors.getLocationProvider() != NULL) {
    // GPS on and off duration in seconds
    sensors.getLocationProvider()->setPowerSavingProfile(the_mesh.getNodePrefs()->powersaving_enabled, 600,
                                                         1800); // Max 10 minutes, 30 minutes
  }
#endif

  sensors.begin();

#if ENV_INCLUDE_GPS == 1
  the_mesh.applyGpsPrefs();
#endif

#ifdef DISPLAY_CLASS
  ui_task.begin(disp, &sensors, the_mesh.getNodePrefs());  // still want to pass this in as dependency, as prefs might be moved
  the_mesh.setListener(&ui_task);
#endif

  board.onBootComplete();

#if defined(ESP32_PLATFORM)
  PowerSaving::applyCompanionPowerSaving(the_mesh.getNodePrefs()->powersaving_enabled);
#endif
}

#ifndef POWERSAVING_FIRSTSLEEP_SECS
  #define POWERSAVING_FIRSTSLEEP_SECS 120  // Do not sleep in first 120s since boot so user has time to use CLI / connect BLE
#endif

#if defined(ESP32_PLATFORM) && defined(ENABLE_COMPANION_WIFI_OTA)
enum CompanionOTAState { OTA_IDLE, OTA_PENDING, OTA_ACTIVE };
static CompanionOTAState ota_state = OTA_IDLE;
static unsigned long ota_pending_since = 0;
static unsigned long ota_started_at = 0;
static unsigned long ota_last_ui_update = 0;
static char ota_url[48] = {0};
static char ota_short_url[36] = {0};
static WebServer* ota_server = nullptr;
static bool ota_uploading = false;
static bool ota_reboot_pending = false;
static unsigned long ota_reboot_at = 0;
static size_t ota_bytes_written = 0;

static const char OTA_HTML[] PROGMEM = R"rawliteral(<!DOCTYPE html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>MeshCore OTA</title></head><body style="font-family:sans-serif;max-width:420px;margin:2rem auto;padding:0 1rem"><h2>MeshCore OTA Update</h2><form id="f"><input type="file" id="bin" accept=".bin" required><br><br><button type="submit">Upload Firmware</button></form><br><progress id="p" value="0" max="100" style="width:100%;display:none"></progress><p id="s"></p><script>document.getElementById("f").onsubmit=function(e){e.preventDefault();var f=document.getElementById("bin").files[0];if(!f)return;var x=new XMLHttpRequest(),p=document.getElementById("p"),s=document.getElementById("s");p.style.display="block";x.upload.onprogress=function(e){if(e.lengthComputable){var pct=Math.round(e.loaded*100/e.total);p.value=pct;s.textContent="Uploading: "+pct+"%";}};x.onload=function(){s.textContent=x.responseText;};x.onerror=function(){s.textContent="Upload failed";};var fd=new FormData();fd.append("update",f);x.open("POST","/update");x.send(fd);};</script></body></html>)rawliteral";

static void renderOTAStatus(const char* title, const char* line1, const char* line2 = nullptr, const char* line3 = nullptr, const char* line4 = nullptr) {
#ifdef DISPLAY_CLASS
  if (!display.isOn()) {
    display.turnOn();
  }
  display.startFrame();
  display.setTextSize(1);
  display.setColor(UIColor::title_txt);
  display.drawTextCentered(display.width() / 2, 0, title);
  display.drawRect(0, 11, display.width(), 1);
  display.setColor(UIColor::primary_txt);
  if (line1) display.drawTextCentered(display.width() / 2, 15, line1);
  if (line2) display.drawTextCentered(display.width() / 2, 27, line2);
  if (line3) display.drawTextCentered(display.width() / 2, 40, line3);
  if (line4) display.drawTextCentered(display.width() / 2, 53, line4);
  display.endFrame();
#endif
}

static void beginCompanionOTA() {
  the_mesh.flushContactsBeforeReboot();
  board.setInhibitSleep(true);
  PowerSaving::disableCompanionPowerSaving();

  renderOTAStatus("OTA Update", "Stopping BLE...", "Please wait");

#if defined(BLE_PIN_CODE)
  interface_manager.removeInterface(&bluetooth_interface);
  bluetooth_interface.deinit();
  delay(200);
#endif

  renderOTAStatus("OTA Update", "Starting WiFi...", "AP: MeshCore-OTA");

  WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  if (!WiFi.softAP("MeshCore-OTA", NULL)) {
    Serial.println("OTA start failed: WiFi AP error");
    renderOTAStatus("OTA Failed", "WiFi AP error", "Rebooting...");
    Serial.flush();
    delay(2500);
    board.reboot();
  }

  ota_server = new WebServer(80);
  ota_server->on("/", HTTP_GET, []() {
    ota_server->sendHeader("Location", "/update", true);
    ota_server->send(302, "text/plain", "");
  });
  ota_server->on("/update", HTTP_GET, []() {
    ota_server->send_P(200, "text/html", OTA_HTML);
  });
  ota_server->on(
    "/update", HTTP_POST,
    []() {
      bool ok = !Update.hasError() && ota_bytes_written > 0;
      ota_server->sendHeader("Connection", "close");
      ota_server->send(ok ? 200 : 500, "text/plain", ok ? "OK - Rebooting..." : "Update failed");
      if (ok) {
        renderOTAStatus("OTA Complete!", "Firmware updated", "Rebooting...");
        ota_reboot_pending = true;
        ota_reboot_at = millis() + 1000;
      }
    },
    []() {
      HTTPUpload& upload = ota_server->upload();
      if (upload.status == UPLOAD_FILE_START) {
        ota_uploading = true;
        ota_bytes_written = 0;
        ota_last_ui_update = 0;
        Serial.printf("OTA Update Start: %s\n", upload.filename.c_str());
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
          Update.printError(Serial);
          ota_uploading = false;
        }
      } else if (upload.status == UPLOAD_FILE_WRITE) {
        if (Update.isRunning()) {
          if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
            Update.printError(Serial);
            ota_uploading = false;
          } else {
            ota_bytes_written += upload.currentSize;
          }
        }
      } else if (upload.status == UPLOAD_FILE_END) {
        if (Update.isRunning()) {
          if (Update.end(true)) {
            Serial.printf("OTA Update Success: %u bytes\n", (unsigned int)upload.totalSize);
            ota_bytes_written = upload.totalSize;
          } else {
            Update.printError(Serial);
          }
        }
        ota_uploading = false;
      } else if (upload.status == UPLOAD_FILE_ABORTED) {
        Update.abort();
        ota_uploading = false;
        Serial.println("OTA Update Aborted");
      }
    }
  );
  ota_server->begin();

  String ap_ip = WiFi.softAPIP().toString();
  snprintf(ota_url, sizeof(ota_url), "http://%s/update", ap_ip.c_str());
  snprintf(ota_short_url, sizeof(ota_short_url), "%s/update", ap_ip.c_str());
  Serial.printf("WiFi OTA Ready: %s (timeout %ds)\n", ota_url, OTA_TIMEOUT_SECS);

  ota_started_at = millis();
  ota_last_ui_update = 0;
  ota_state = OTA_ACTIVE;
}
#endif

void loop() {
#if defined(ESP32_PLATFORM) && defined(ENABLE_COMPANION_WIFI_OTA)
  if (ota_state == OTA_IDLE && the_mesh.isOTARequested()) {
    the_mesh.clearOTARequest();
    ota_state = OTA_PENDING;
    ota_pending_since = millis();
    board.setInhibitSleep(true);
  }
  if (ota_state == OTA_PENDING) {
    unsigned long wait_ms = 150;
  #if defined(BLE_PIN_CODE)
    if (bluetooth_interface.isConnected()) {
      wait_ms = 600;
    }
  #endif
    if ((millis() - ota_pending_since) >= wait_ms) {
      beginCompanionOTA();
      return;
    }
  }
  if (ota_state == OTA_ACTIVE) {
    if (ota_server) {
      ota_server->handleClient();
    }
    if (ota_reboot_pending) {
      if ((int32_t)(millis() - ota_reboot_at) >= 0) {
        Serial.flush();
        board.reboot();
      }
      delay(5);
      return;
    }

    bool uploading = ota_uploading || Update.isRunning();
    unsigned long now = millis();
    unsigned long elapsed = now - ota_started_at;
    const unsigned long timeout_ms = (unsigned long)OTA_TIMEOUT_SECS * 1000UL;

    if (!uploading && elapsed >= timeout_ms) {
      Serial.println("OTA timeout, rebooting...");
      renderOTAStatus("OTA Timeout", "No update started", "Rebooting...");
      Serial.flush();
      delay(1500);
      board.reboot();
    }

    if (ota_last_ui_update == 0 || (now - ota_last_ui_update) >= 1000) {
      ota_last_ui_update = now;
      const char* url_line = ota_short_url;
    #ifdef DISPLAY_CLASS
      if (display.getTextWidth(ota_url) <= display.width()) {
        url_line = ota_url;
      }
    #endif
      if (uploading) {
        char prog_buf[24];
        snprintf(prog_buf, sizeof(prog_buf), "Written: %u KB", (unsigned int)(ota_bytes_written / 1024));
        renderOTAStatus("WiFi OTA", "AP: MeshCore-OTA", url_line, "Status: Uploading", prog_buf);
      } else {
        unsigned long rem = (elapsed < timeout_ms) ? ((timeout_ms - elapsed + 999UL) / 1000UL) : 0;
        char timeout_buf[24];
        snprintf(timeout_buf, sizeof(timeout_buf), "Timeout: %lus", rem);
        renderOTAStatus("WiFi OTA Ready", "AP: MeshCore-OTA", url_line, "Status: WiFi Ready", timeout_buf);
      }
    }
    delay(5);
    return;
  }
#endif

  the_mesh.loop();
  interface_manager.loop();
  sensors.loop();
#ifdef DISPLAY_CLASS
  ui_task.loop();
#endif
  rtc_clock.tick();
  board.loop();
#ifdef HAS_EXTERNAL_WATCHDOG
  external_watchdog.loop();
#endif

  if (the_mesh.getNodePrefs()->powersaving_enabled && !the_mesh.hasPendingWork()
#if defined(ESP32_PLATFORM) && defined(ENABLE_COMPANION_WIFI_OTA)
      && ota_state == OTA_IDLE
#endif
  ) {
#if defined(NRF52_PLATFORM)
    board.sleep(0); // nrf ignores seconds param, sleeps whenever possible
#elif defined(ESP32_PLATFORM)
  #if defined(BLE_PIN_CODE) && defined(POWERSAVING_BLE_SLEEP) && defined(PIN_USER_BTN) && (PIN_USER_BTN >= 0)
      static unsigned long ble_keep_awake_until = POWERSAVING_FIRSTSLEEP_SECS * 1000UL;
      static bool was_ble_enabled = true;

      if (bluetooth_interface.isEnabled()) {
        if (!was_ble_enabled || bluetooth_interface.isConnected()
    #ifdef DISPLAY_CLASS
            || ui_task.isButtonPressed()
    #endif
        ) {
          ble_keep_awake_until = millis() + (POWERSAVING_FIRSTSLEEP_SECS * 1000UL);
        }
        was_ble_enabled = true;

        bool can_disable_ble = !bluetooth_interface.isConnected()
            && (int32_t)(millis() - ble_keep_awake_until) >= 0
    #ifdef DISPLAY_CLASS
            && !display.isOn()
    #endif
            ;

        if (can_disable_ble) {
          interface_manager.disableBluetooth();
          was_ble_enabled = false;
        } else if (!bluetooth_interface.isReadBusy() && !bluetooth_interface.isWriteBusy()) { // BLE is not busy
          vTaskDelay(pdMS_TO_TICKS(10));                                                      // attempt to sleep
        }
      }

      if (!bluetooth_interface.isEnabled()) {
        was_ble_enabled = false;
        board.sleep(30);
        if (digitalRead(PIN_USER_BTN) == USER_BTN_PRESSED
      #ifdef DISPLAY_CLASS
            || display.isOn() || ui_task.isButtonPressed()
      #endif
        ) {
          interface_manager.enableBluetooth();
          ble_keep_awake_until = millis() + (POWERSAVING_FIRSTSLEEP_SECS * 1000UL);
          was_ble_enabled = true;
        }
      }
  #elif defined(BLE_PIN_CODE)
      if (!bluetooth_interface.isReadBusy() && !bluetooth_interface.isWriteBusy()) { // BLE is not busy
        vTaskDelay(pdMS_TO_TICKS(10));                                               // attempt to sleep
      }
  #elif defined(ENABLE_USB_INTERFACE)
    if (!PowerSaving::hasUsbPendingWork() && 
        !usb_serial_interface.isReadBusy() && !usb_serial_interface.isWriteBusy()) {
      vTaskDelay(pdMS_TO_TICKS(10)); // attempt to sleep
    }
#endif
#endif
  }

#if defined(ESP32_PLATFORM)
  static uint8_t applied_powersaving = the_mesh.getNodePrefs()->powersaving_enabled;
  if (the_mesh.getNodePrefs()->powersaving_enabled != applied_powersaving) { // changed via CLI
    applied_powersaving = the_mesh.getNodePrefs()->powersaving_enabled;
    PowerSaving::applyCompanionPowerSaving(applied_powersaving);
  #if defined(BLE_PIN_CODE)
    if (!applied_powersaving && !bluetooth_interface.isEnabled()) {
      interface_manager.enableBluetooth();
    }
  #endif
  }

  // no auto light sleep while connected to USB host
  PowerSaving::updateUsbPowerLocks();
#endif

#ifdef ENABLE_WIFI_INTERFACE
  if (wifi_enabled) {
    // RP2040 has no WiFi event callbacks, so poll the link state instead
  #if defined(RP2040_PLATFORM)
      wifi_needs_reconnect = (WiFi.status() != WL_CONNECTED);
      if (wifi_was_connected == wifi_needs_reconnect) {   // link state changed
        wifi_was_connected = !wifi_needs_reconnect;
        if (wifi_was_connected) {
          WIFI_DEBUG_PRINTLN("connected, listening on %s:%d", WiFi.localIP().toString().c_str(), TCP_PORT);
        } else {
          WIFI_DEBUG_PRINTLN("link lost");
        }
      }
  #endif

    // Safely attempt to reconnect if flagged. On RP2040 each attempt blocks the mesh loop
    // for up to WIFI_RETRY_TIMEOUT, so retry less often and cap how long a join may stall.
    if (wifi_needs_reconnect && (millis() - last_wifi_reconnect_attempt > WIFI_RETRY_INTERVAL)) {
      WIFI_DEBUG_PRINTLN("Attempting manual WiFi reconnect to %s (status %d)...", wifi_ssid, WiFi.status());
    #if defined(RP2040_PLATFORM)
        WiFi.setTimeout(WIFI_RETRY_TIMEOUT);
        WiFi.beginNoBlock(wifi_ssid, wifi_pwd);   // no reconnect() on this platform
    #else
        WiFi.disconnect();
        WiFi.reconnect();
    #endif
      last_wifi_reconnect_attempt = millis();
    }
  }
#endif
}
