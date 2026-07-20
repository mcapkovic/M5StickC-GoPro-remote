#include <Arduino.h>
#include <M5Unified.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEClient.h>
#include <BLERemoteCharacteristic.h>
#include <BLESecurity.h>

static constexpr const char* FW_VERSION = "1.1.1";

// Open GoPro BLE UUIDs
static BLEUUID GOPRO_SERVICE((uint16_t)0xFEA6);
static BLEUUID COMMAND_REQ("b5f90072-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID COMMAND_RSP("b5f90073-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID QUERY_REQ("b5f90076-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID QUERY_RSP("b5f90077-aa8d-11e3-9046-0002a5d5c51b");

// Open GoPro Set Shutter: length, command ID 0x01, parameter length, value.
static uint8_t SHUTTER_ON[]  = {0x03, 0x01, 0x01, 0x01};
static uint8_t SHUTTER_OFF[] = {0x03, 0x01, 0x01, 0x00};

// Query encoding, duration, battery, and active preset group (camera mode).
static uint8_t QUERY_STATUS[]    = {0x05, 0x13, 0x0A, 0x0D, 0x46, 0x60};
static uint8_t REGISTER_STATUS[] = {0x05, 0x53, 0x0A, 0x0D, 0x46, 0x60};
// Query setting 2 (resolution), 3 (FPS), and 108 (video aspect ratio).
static uint8_t QUERY_VIDEO_SETTINGS[] = {0x04, 0x12, 0x02, 0x03, 0x6C};

BLEClient* client = nullptr;
BLERemoteCharacteristic* commandReq = nullptr;
BLERemoteCharacteristic* commandRsp = nullptr;
BLERemoteCharacteristic* queryReq = nullptr;
BLERemoteCharacteristic* queryRsp = nullptr;
BLEAdvertisedDevice* foundCamera = nullptr;

volatile bool connected = false;
volatile bool recordingKnown = false;
volatile bool recording = false;
volatile uint32_t recordingDurationSeconds = 0;
volatile uint32_t recordingDurationUpdatedAt = 0;
volatile int cameraBattery = -1;
volatile int cameraMode = -1;
volatile int videoResolution = -1;
volatile int videoFps = -1;
volatile int videoAspectRatio = -1;
volatile bool commandReplyReceived = false;
volatile uint8_t commandError = 0xFF;
volatile bool statusChanged = false;
volatile bool connectionLost = false;
bool connectingInProgress = false;
bool statusRegistered = false;
volatile bool notificationsReady = false;
volatile bool notificationsStarting = false;
volatile bool syncPending = false;

enum InfoPage : uint8_t { PAGE_MAIN, PAGE_CAMERA, PAGE_BATTERIES, PAGE_CONNECTION, PAGE_COUNT };
InfoPage currentPage = PAGE_MAIN;

String cameraName = "GoPro";
char currentTitle[32] = "";
char currentDetail[64] = "";
uint32_t lastStatusQuery = 0;
uint32_t lastPowerUpdate = 0;
uint32_t lastScreenRefresh = 0;
int m5Battery = -1;
bool externalPower = false;

void updatePowerStatus() {
  if (m5Battery >= 0 && millis() - lastPowerUpdate < 1000) return;

  lastPowerUpdate = millis();
  m5Battery = M5.Power.getBatteryLevel();

  // The original M5StickC uses an AXP192, which can directly measure USB VBUS.
  // Fall back to the charging state on boards where VBUS voltage is unavailable.
  int vbusMv = M5.Power.getVBUSVoltage();
  externalPower = vbusMv >= 4000;
  if (vbusMv < 0) {
    externalPower = M5.Power.isCharging() == m5::Power_Class::is_charging;
  }
}

void renderScreen() {
  updatePowerStatus();
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextSize(1);
  M5.Display.setTextDatum(top_left);
  char shortName[11];
  snprintf(shortName, sizeof(shortName), "%.10s", cameraName.c_str());
  M5.Display.drawString(shortName, 2, 3);

  char power[20];
  if (m5Battery >= 0) {
    snprintf(power, sizeof(power), "M5 %d%% %s", m5Battery, externalPower ? "USB" : "BAT");
  } else {
    snprintf(power, sizeof(power), "M5 -- %s", externalPower ? "USB" : "BAT");
  }
  M5.Display.setTextDatum(top_right);
  M5.Display.drawString(power, M5.Display.width() - 2, 3);

  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(2);
  M5.Display.drawString(currentTitle, M5.Display.width()/2, M5.Display.height()/2 - 5);
  if (currentDetail[0]) {
    M5.Display.setTextSize(1);
    M5.Display.drawString(currentDetail, M5.Display.width()/2, M5.Display.height() - 12);
  }
  lastScreenRefresh = millis();
}

void drawScreen(const char* title, const char* detail = nullptr) {
  snprintf(currentTitle, sizeof(currentTitle), "%s", title ? title : "");
  snprintf(currentDetail, sizeof(currentDetail), "%s", detail ? detail : "");
  renderScreen();
}

const char* modeLabel(int value) {
  switch (value) {
    case 1000: return "VIDEO";
    case 1001: return "PHOTO";
    case 1002: return "TIMELAPSE";
    default: return "CAMERA";
  }
}

const char* resolutionLabel(int value) {
  switch (value) {
    case 1: return "4K";
    case 4: return "2.7K";
    case 6: return "2.7K";
    case 7: return "1440";
    case 9: return "1080";
    case 12: return "720";
    case 18: return "4K";
    case 21: return "5.6K";
    case 24: return "5K";
    case 25: return "5K";
    case 26: return "5.3K";
    case 27: return "5.3K";
    case 28: return "4K";
    case 31: return "8K";
    case 35: return "5.3K";
    case 36: return "4K";
    case 37: return "4K";
    case 38: return "900";
    case 100: return "5.3K";
    case 101: return "5.3K";
    case 107: return "5.3K";
    case 108: return "4K";
    case 109: return "4K";
    case 110: return "1080";
    case 111: return "2.7K";
    case 112: return "4K";
    case 113: return "5.3K";
    default: return "--";
  }
}

const char* fpsLabel(int value) {
  switch (value) {
    case 0: return "240";
    case 1: return "120";
    case 2: return "100";
    case 3: return "90";
    case 5: return "60";
    case 6: return "50";
    case 8: return "30";
    case 9: return "25";
    case 10: return "24";
    case 13: return "200";
    case 15: return "400";
    case 16: return "360";
    case 17: return "300";
    default: return "--";
  }
}

const char* aspectLabel(int value) {
  switch (value) {
    case 0: return "4:3";
    case 1: return "16:9";
    case 3: return "8:7";
    case 4: return "9:16";
    case 5: return "21:9";
    case 6: return "1:1";
    default: return "--";
  }
}

void drawCurrentState() {
  if (currentPage == PAGE_CAMERA) {
    if (!connected) {
      drawScreen("CAMERA", "not connected");
      return;
    }
    char footer[40];
    snprintf(footer, sizeof(footer), "%s | %s | %sfps",
             aspectLabel(videoAspectRatio), resolutionLabel(videoResolution),
             fpsLabel(videoFps));
    drawScreen(modeLabel(cameraMode), footer);
    return;
  }

  if (currentPage == PAGE_BATTERIES) {
    updatePowerStatus();
    char title[24];
    char footer[40];
    if (connected && cameraBattery >= 0) snprintf(title, sizeof(title), "GP %d%%", cameraBattery);
    else snprintf(title, sizeof(title), "GP --");
    if (m5Battery >= 0) {
      snprintf(footer, sizeof(footer), "M5 %d%% | %s power", m5Battery,
               externalPower ? "USB" : "battery");
    } else {
      snprintf(footer, sizeof(footer), "M5 -- | %s power",
               externalPower ? "USB" : "battery");
    }
    drawScreen(title, footer);
    return;
  }

  if (currentPage == PAGE_CONNECTION) {
    char footer[40];
    if (connected) snprintf(footer, sizeof(footer), "%s | FW v%s", cameraName.c_str(), FW_VERSION);
    else snprintf(footer, sizeof(footer), "FW v%s | hold B", FW_VERSION);
    drawScreen(connected ? "CONNECTED" : "DISCONNECTED", footer);
    return;
  }

  if (!connected) {
    drawScreen("PRESS A", "camera disconnected");
    return;
  }
  char footer[40];
  if (cameraBattery >= 0) snprintf(footer, sizeof(footer), "Connected | GP %d%%", cameraBattery);
  else snprintf(footer, sizeof(footer), "Connected");

  if (recordingKnown && recording) {
    uint32_t elapsed = recordingDurationSeconds;
    if (recordingDurationUpdatedAt) {
      elapsed += (millis() - recordingDurationUpdatedAt) / 1000;
    }
    uint32_t hours = elapsed / 3600;
    uint32_t minutes = (elapsed / 60) % 60;
    uint32_t seconds = elapsed % 60;
    char timer[16];
    snprintf(timer, sizeof(timer), "%02lu:%02lu:%02lu",
             (unsigned long)hours, (unsigned long)minutes,
             (unsigned long)seconds);
    if (cameraBattery >= 0) snprintf(footer, sizeof(footer), "REC | GP %d%%", cameraBattery);
    else snprintf(footer, sizeof(footer), "REC");
    drawScreen(timer, footer);
  }
  else if (recordingKnown) drawScreen("READY", footer);
  else drawScreen("CONNECTED", "status unknown");
}

class ClientCallbacks : public BLEClientCallbacks {
  void onConnect(BLEClient*) override { connected = true; }
  void onDisconnect(BLEClient*) override {
    connected = false;
    recordingKnown = false;
    commandReq = nullptr;
    commandRsp = nullptr;
    queryReq = nullptr;
    queryRsp = nullptr;
    statusRegistered = false;
    notificationsReady = false;
    notificationsStarting = false;
    syncPending = false;
    if (!connectingInProgress) connectionLost = true;
  }
};

// Command response normally starts: framing length, command ID, error code.
void commandNotify(BLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  Serial.print("Command response: ");
  for (size_t i=0; i<len; ++i) Serial.printf("%02X ", data[i]);
  Serial.println();
  if (len >= 3) {
    commandError = data[2];
    commandReplyReceived = true;
  }
}

// Parse a complete Open GoPro query payload after BLE packet reassembly.
// Payload: query-id, error, then repeated item-id, value-length, value TLVs.
void parseQueryPayload(const uint8_t* payload, size_t len) {
  if (len < 4 || payload[1] != 0) return;

  bool settingsResponse = (payload[0] & 0x7F) == 0x12;
  size_t i = 2;
  while (i + 2 <= len) {
    uint8_t itemId = payload[i++];
    uint8_t valueLen = payload[i++];
    if (i + valueLen > len) return;
    if (valueLen > 0) {
      uint32_t integerValue = 0;
      size_t integerBytes = valueLen > 4 ? 4 : valueLen;
      for (size_t j = 0; j < integerBytes; ++j) {
        integerValue = (integerValue << 8) | payload[i + j];
      }

      if (settingsResponse) {
        if (itemId == 2) videoResolution = integerValue;
        else if (itemId == 3) videoFps = integerValue;
        else if (itemId == 108) videoAspectRatio = integerValue;
        statusChanged = true;
      } else if (itemId == 10) {
        bool wasRecording = recording;
        recording = payload[i] != 0;
        if (recording && !wasRecording) {
          currentPage = PAGE_MAIN;
          recordingDurationSeconds = 0;
          recordingDurationUpdatedAt = millis();
        } else if (!recording) {
          recordingDurationSeconds = 0;
          recordingDurationUpdatedAt = 0;
        }
        recordingKnown = true;
        statusChanged = true;
      } else if (itemId == 13) {
        // Open GoPro encodes integer status values most-significant byte first.
        recordingDurationSeconds = integerValue;
        recordingDurationUpdatedAt = millis();
        statusChanged = true;
      } else if (itemId == 70) {
        cameraBattery = payload[i];
        statusChanged = true;
      } else if (itemId == 96) {
        cameraMode = integerValue;
        statusChanged = true;
      }
    }
    i += valueLen;
  }
}

// Reassemble short and segmented Open GoPro BLE messages before parsing them.
void queryNotify(BLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  Serial.print("Query response: ");
  for (size_t i=0; i<len; ++i) Serial.printf("%02X ", data[i]);
  Serial.println();
  if (!len) return;

  static uint8_t message[128];
  static size_t messageLen = 0;
  static size_t expectedLen = 0;

  if (data[0] & 0x80) {
    // Continuation packet: one-byte header followed by more payload bytes.
    if (!expectedLen || len <= 1) return;
    size_t bytes = len - 1;
    if (messageLen + bytes > sizeof(message)) {
      messageLen = expectedLen = 0;
      return;
    }
    memcpy(message + messageLen, data + 1, bytes);
    messageLen += bytes;
  } else {
    // A short message has a one-byte length header. Bit 5 indicates the
    // two-byte extended header used by longer, segmented responses.
    size_t headerLen = (data[0] & 0x20) ? 2 : 1;
    if (len < headerLen) return;
    expectedLen = (headerLen == 2)
                    ? (((size_t)(data[0] & 0x0F) << 8) | data[1])
                    : (data[0] & 0x1F);
    messageLen = len - headerLen;
    if (expectedLen > sizeof(message) || messageLen > sizeof(message)) {
      messageLen = expectedLen = 0;
      return;
    }
    memcpy(message, data + headerLen, messageLen);
  }

  if (expectedLen && messageLen >= expectedLen) {
    parseQueryPayload(message, expectedLen);
    messageLen = expectedLen = 0;
  }
}

class AdvertisedCallbacks : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice device) override {
    if (device.haveServiceUUID() && device.isAdvertisingService(GOPRO_SERVICE)) {
      cameraName = device.haveName() ? String(device.getName().c_str()) : "GoPro";
      foundCamera = new BLEAdvertisedDevice(device);
      BLEDevice::getScan()->stop();
    }
  }
};

AdvertisedCallbacks advertisedCallbacks;

bool scanForCamera(uint32_t seconds = 8) {
  if (foundCamera) { delete foundCamera; foundCamera = nullptr; }
  drawScreen("SEARCHING...");
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(&advertisedCallbacks, true);
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(80);
  scan->start(seconds, false);
  scan->clearResults();
  return foundCamera != nullptr;
}

bool connectCamera() {
  if (connected && client && client->isConnected()) return true;
  connectingInProgress = true;
  connectionLost = false;
  if (!foundCamera && !scanForCamera()) {
    drawScreen("NO GOPRO", "enable GoPro pairing");
    connectingInProgress = false;
    return false;
  }

  // Connecting can take a while when BLE is waking a powered-off GoPro.
  drawScreen("WAKING UP", "waiting for GoPro");
  if (!client) {
    client = BLEDevice::createClient();
    client->setClientCallbacks(new ClientCallbacks());
  }

  BLEDevice::setEncryptionLevel(ESP_BLE_SEC_ENCRYPT);
  if (!client->connect(foundCamera)) {
    drawScreen("CONNECT FAIL", "press A to retry");
    connectingInProgress = false;
    return false;
  }
  // Service discovery also gives a sleeping GoPro time to finish waking.
  // It must begin immediately because an awake GoPro may close an idle link.
  drawScreen("WAKING UP", "opening GoPro service");
  client->setMTU(517);

  BLERemoteService* service = client->getService(GOPRO_SERVICE);
  if (!service) {
    client->disconnect();
    drawScreen("SERVICE ERROR", "GoPro rejected BLE");
    connectingInProgress = false;
    return false;
  }

  commandReq = service->getCharacteristic(COMMAND_REQ);
  commandRsp = service->getCharacteristic(COMMAND_RSP);
  queryReq = service->getCharacteristic(QUERY_REQ);
  queryRsp = service->getCharacteristic(QUERY_RSP);
  if (!commandReq || !commandRsp || !queryReq || !queryRsp) {
    client->disconnect();
    drawScreen("GATT ERROR", "unsupported GoPro service");
    connectingInProgress = false;
    return false;
  }

  connected = true;

  connectingInProgress = false;
  drawScreen("CONNECTED", "ready for command");
  return true;
}

void notificationSetupTask(void* clientArg) {
  BLEClient* setupClient = static_cast<BLEClient*>(clientArg);
  BLERemoteCharacteristic* localCommandRsp = commandRsp;
  BLERemoteCharacteristic* localQueryRsp = queryRsp;

  if (localCommandRsp && localCommandRsp->canNotify()) {
    localCommandRsp->registerForNotify(commandNotify);
  }
  if (localQueryRsp && localQueryRsp->canNotify()) {
    localQueryRsp->registerForNotify(queryNotify);
  }

  bool stillCurrent = connected && client == setupClient && setupClient->isConnected();
  notificationsReady = stillCurrent;
  notificationsStarting = false;
  if (stillCurrent) syncPending = true;
  vTaskDelete(nullptr);
}

bool startNotificationSetup(const char* detail = "subscribing to updates") {
  if (notificationsReady || notificationsStarting) return true;
  if (!connected || !client || !commandRsp || !queryRsp) return false;

  drawScreen("GETTING READY", detail);
  notificationsStarting = true;
  BaseType_t created = xTaskCreatePinnedToCore(
      notificationSetupTask, "gopro_notify", 4096, client, 1, nullptr, 1);
  if (created != pdPASS) {
    notificationsStarting = false;
    drawScreen("SYNC FAILED", "could not start task");
    return false;
  }
  return true;
}

void syncCameraStatus(bool includeSettings = false) {
  if (!connected || !queryReq || !notificationsReady) return;
  if (!statusRegistered) {
    queryReq->writeValue(REGISTER_STATUS, sizeof(REGISTER_STATUS), true);
    statusRegistered = true;
    delay(100);
  }
  queryReq->writeValue(QUERY_STATUS, sizeof(QUERY_STATUS), true);
  if (includeSettings) {
    delay(50);
    queryReq->writeValue(QUERY_VIDEO_SETTINGS, sizeof(QUERY_VIDEO_SETTINGS), true);
  }
}

bool sendShutter(bool on) {
  if (!connectCamera()) return false;
  bool canWaitForReply = notificationsReady;
  currentPage = PAGE_MAIN;
  commandReplyReceived = false;
  commandError = 0xFF;
  drawScreen(on ? "STARTING..." : "STOPPING...");
  uint8_t* packet = on ? SHUTTER_ON : SHUTTER_OFF;
  size_t size = on ? sizeof(SHUTTER_ON) : sizeof(SHUTTER_OFF);
  commandReq->writeValue(packet, size, true);

  if (canWaitForReply) {
    uint32_t deadline = millis() + 2500;
    while (!commandReplyReceived && (int32_t)(deadline - millis()) > 0) {
      M5.update();
      delay(10);
    }
    if (commandReplyReceived && commandError != 0) {
      char msg[24]; snprintf(msg, sizeof(msg), "GoPro error %u", commandError);
      drawScreen("COMMAND FAIL", msg);
      return false;
    }
  } else {
    // The first shutter write has already been sent. Slow notification setup
    // happens afterward so it cannot delay the actual start of recording.
    drawScreen(on ? "RECORDING" : "STOP SENT", "syncing display");
    if (!startNotificationSetup("recording already sent")) {
      drawScreen("SYNC FAILED", "record command was sent");
      return false;
    }
    return true;
  }

  delay(100);
  if (!connected || !queryReq) {
    drawScreen("LINK LOST", "press A to reconnect");
    return false;
  }
  syncCameraStatus(false);
  delay(500);
  drawCurrentState();
  return true;
}

bool disconnectCameraAndWait() {
  if (!client || !client->isConnected()) return true;

  connectingInProgress = true;
  client->disconnect();
  uint32_t deadline = millis() + 2000;
  while (client->isConnected() && (int32_t)(deadline - millis()) > 0) {
    M5.update();
    delay(10);
  }
  connectingInProgress = false;
  return !client->isConnected();
}

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(3);
  M5.Display.setBrightness(80);
  M5.BtnB.setHoldThresh(1000);
  Serial.begin(115200);

  char startup[32];
  snprintf(startup, sizeof(startup), "FW v%s | A = record", FW_VERSION);
  drawScreen("GOPRO BLE", startup);
  delay(1000);

  BLEDevice::init("M5 GoPro Remote");
  BLESecurity* security = new BLESecurity();
  security->setAuthenticationMode(ESP_LE_AUTH_REQ_SC_BOND);
  security->setCapability(ESP_IO_CAP_NONE);
  drawCurrentState();
}

void loop() {
  M5.update();

  if (connectionLost) {
    connectionLost = false;
    drawScreen("LINK LOST", "press A to reconnect");
  } else if (statusChanged) {
    statusChanged = false;
    drawCurrentState();
  }

  if (M5.BtnA.wasPressed()) {
    bool wasConnected = connected && client && client->isConnected();
    if (connectCamera()) {
      if (!wasConnected) {
        // A press that wakes/connects the camera means "record now". Send the
        // shutter command before nonessential status and settings queries.
        sendShutter(true);
      } else if (!recordingKnown && queryReq) {
        if (!notificationsReady) {
          startNotificationSetup("wait for camera status");
        } else {
          syncCameraStatus(false);
          drawScreen("SYNCING", "press A again shortly");
        }
      } else {
        sendShutter(!recording);
      }
    }
  }

  // Side button long press: force a full disconnect, rescan, and reconnect.
  if (M5.BtnB.wasHold()) {
    if (notificationsStarting) {
      drawScreen("PLEASE WAIT", "sync still in progress");
    } else if (!disconnectCameraAndWait()) {
      drawScreen("DISCONNECT FAIL", "hold B to retry");
    } else {
      recordingKnown = false;
      currentPage = PAGE_MAIN;
      bool found = scanForCamera();
      if (!found) {
        drawScreen("NO GOPRO", "enable GoPro pairing");
      } else if (!connectCamera()) {
        drawScreen("CONNECT FAIL", "press A to retry");
      } else {
        startNotificationSetup();
      }
    }
  } else if (M5.BtnB.wasClicked()) {
    // Side button short press: cycle through the information pages.
    currentPage = static_cast<InfoPage>((currentPage + 1) % PAGE_COUNT);
    drawCurrentState();
    if (currentPage == PAGE_CAMERA && notificationsReady) {
      syncCameraStatus(true);
    }
  }

  if (notificationsReady && syncPending) {
    syncPending = false;
    drawScreen("SYNCING", "reading camera status");
    syncCameraStatus(true);
  }

  if (connected && notificationsReady && millis() - lastStatusQuery > 5000) {
    lastStatusQuery = millis();
    syncCameraStatus(false);
  }

  // Update the M5 battery/USB indicator without replacing the current message.
  if (millis() - lastScreenRefresh >= 1000) {
    if (currentPage == PAGE_BATTERIES ||
        (connected && recordingKnown && recording)) drawCurrentState();
    else renderScreen();
  }
  delay(30);
}
