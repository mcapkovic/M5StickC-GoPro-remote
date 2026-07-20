#include <Arduino.h>
#include <M5Unified.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEClient.h>
#include <BLERemoteCharacteristic.h>
#include <BLESecurity.h>

// Open GoPro BLE UUIDs
static BLEUUID GOPRO_SERVICE((uint16_t)0xFEA6);
static BLEUUID COMMAND_REQ("b5f90072-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID COMMAND_RSP("b5f90073-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID QUERY_REQ("b5f90076-aa8d-11e3-9046-0002a5d5c51b");
static BLEUUID QUERY_RSP("b5f90077-aa8d-11e3-9046-0002a5d5c51b");

// Open GoPro Set Shutter: length, command ID 0x01, parameter length, value.
static uint8_t SHUTTER_ON[]  = {0x03, 0x01, 0x01, 0x01};
static uint8_t SHUTTER_OFF[] = {0x03, 0x01, 0x01, 0x00};

// Query status 10 (encoding), 13 (recording duration), and 70 (battery percentage).
static uint8_t QUERY_STATUS[]    = {0x04, 0x13, 0x0A, 0x0D, 0x46};
static uint8_t REGISTER_STATUS[] = {0x04, 0x53, 0x0A, 0x0D, 0x46};

BLEClient* client = nullptr;
BLERemoteCharacteristic* commandReq = nullptr;
BLERemoteCharacteristic* queryReq = nullptr;
BLEAdvertisedDevice* foundCamera = nullptr;

volatile bool connected = false;
volatile bool recordingKnown = false;
volatile bool recording = false;
volatile uint32_t recordingDurationSeconds = 0;
volatile uint32_t recordingDurationUpdatedAt = 0;
volatile int cameraBattery = -1;
volatile bool commandReplyReceived = false;
volatile uint8_t commandError = 0xFF;
volatile bool statusChanged = false;
volatile bool connectionLost = false;
bool connectingInProgress = false;

String cameraName = "GoPro";
String currentTitle;
String currentDetail;
uint32_t lastStatusQuery = 0;
uint32_t lastKeepAlive = 0;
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
  String shortName = cameraName.length() > 10 ? cameraName.substring(0, 10) : cameraName;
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
  if (currentDetail.length()) {
    M5.Display.setTextSize(1);
    M5.Display.drawString(currentDetail, M5.Display.width()/2, M5.Display.height() - 12);
  }
  lastScreenRefresh = millis();
}

void drawScreen(const char* title, const char* detail = nullptr) {
  currentTitle = title;
  currentDetail = detail ? detail : "";
  renderScreen();
}

void drawCurrentState() {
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
    if (cameraBattery >= 0) {
      snprintf(footer, sizeof(footer), "%02lu:%02lu:%02lu | GP %d%%",
               (unsigned long)hours, (unsigned long)minutes,
               (unsigned long)seconds, cameraBattery);
    } else {
      snprintf(footer, sizeof(footer), "%02lu:%02lu:%02lu",
               (unsigned long)hours, (unsigned long)minutes,
               (unsigned long)seconds);
    }
    drawScreen("REC", footer);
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
    queryReq = nullptr;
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

// Defensive parser for status-value response/notification TLVs.
// Typical payload: frame-length, query-id, error, status-id, value-length, value...
void queryNotify(BLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  Serial.print("Query response: ");
  for (size_t i=0; i<len; ++i) Serial.printf("%02X ", data[i]);
  Serial.println();
  if (len < 5) return;

  size_t i = 3; // skip frame length, response/query ID, error
  while (i + 2 <= len) {
    uint8_t statusId = data[i++];
    uint8_t valueLen = data[i++];
    if (i + valueLen > len) break;
    if (valueLen > 0) {
      if (statusId == 10) {
        bool wasRecording = recording;
        recording = data[i] != 0;
        if (recording && !wasRecording) {
          recordingDurationSeconds = 0;
          recordingDurationUpdatedAt = millis();
        } else if (!recording) {
          recordingDurationSeconds = 0;
          recordingDurationUpdatedAt = 0;
        }
        recordingKnown = true;
        statusChanged = true;
      } else if (statusId == 13) {
        // Open GoPro encodes integer status values most-significant byte first.
        uint32_t duration = 0;
        size_t bytes = valueLen > 4 ? 4 : valueLen;
        for (size_t j = 0; j < bytes; ++j) {
          duration = (duration << 8) | data[i + j];
        }
        recordingDurationSeconds = duration;
        recordingDurationUpdatedAt = millis();
        statusChanged = true;
      } else if (statusId == 70) {
        cameraBattery = data[i];
        statusChanged = true;
      }
    }
    i += valueLen;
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

bool scanForCamera(uint32_t seconds = 8) {
  if (foundCamera) { delete foundCamera; foundCamera = nullptr; }
  drawScreen("SEARCHING...");
  BLEScan* scan = BLEDevice::getScan();
  scan->setAdvertisedDeviceCallbacks(new AdvertisedCallbacks(), true);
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
  drawScreen("CONNECTING", "opening GoPro service");
  client->setMTU(517);

  BLERemoteService* service = client->getService(GOPRO_SERVICE);
  if (!service) {
    client->disconnect();
    drawScreen("SERVICE ERROR", "GoPro rejected BLE");
    connectingInProgress = false;
    return false;
  }

  commandReq = service->getCharacteristic(COMMAND_REQ);
  auto* commandRsp = service->getCharacteristic(COMMAND_RSP);
  queryReq = service->getCharacteristic(QUERY_REQ);
  auto* queryRsp = service->getCharacteristic(QUERY_RSP);
  if (!commandReq || !commandRsp || !queryReq || !queryRsp) {
    client->disconnect();
    drawScreen("GATT ERROR", "unsupported GoPro service");
    connectingInProgress = false;
    return false;
  }

  if (commandRsp->canNotify()) commandRsp->registerForNotify(commandNotify);
  if (queryRsp->canNotify()) queryRsp->registerForNotify(queryNotify);
  connected = true;

  // Give the GoPro time to make its status service ready after BLE connects.
  drawScreen("GETTING READY", "syncing camera status");
  delay(3000);
  if (!connected || !queryReq) {
    connectingInProgress = false;
    drawScreen("PAIRING LOST", "pair GoPro, then retry");
    return false;
  }
  queryReq->writeValue(REGISTER_STATUS, sizeof(REGISTER_STATUS), true);
  delay(300);
  queryReq->writeValue(QUERY_STATUS, sizeof(QUERY_STATUS), true);
  delay(500);
  connectingInProgress = false;
  drawCurrentState();
  return true;
}

bool sendShutter(bool on) {
  if (!connectCamera()) return false;
  commandReplyReceived = false;
  commandError = 0xFF;
  drawScreen(on ? "STARTING..." : "STOPPING...");
  uint8_t* packet = on ? SHUTTER_ON : SHUTTER_OFF;
  size_t size = on ? sizeof(SHUTTER_ON) : sizeof(SHUTTER_OFF);
  commandReq->writeValue(packet, size, true);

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

  delay(400);
  if (!connected || !queryReq) {
    drawScreen("CONNECTION LOST", "press A to reconnect");
    return false;
  }
  queryReq->writeValue(QUERY_STATUS, sizeof(QUERY_STATUS), true);
  delay(500);
  drawCurrentState();
  return true;
}

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);
  M5.Display.setRotation(3);
  M5.Display.setBrightness(80);
  Serial.begin(115200);

  drawScreen("GOPRO BLE", "Button A = record");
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
    drawScreen("CONNECTION LOST", "press A to reconnect");
  } else if (statusChanged) {
    statusChanged = false;
    drawCurrentState();
  }

  if (M5.BtnA.wasPressed()) {
    if (!connected) {
      // First press connects/wakes and starts recording.
      if (connectCamera()) {
        bool desired = recordingKnown ? !recording : true;
        sendShutter(desired);
      }
    } else {
      // Use confirmed state where available; otherwise default to start.
      bool desired = recordingKnown ? !recording : true;
      sendShutter(desired);
    }
  }

  // Side button: force reconnect / rescan.
  if (M5.BtnB.wasPressed()) {
    connectingInProgress = true;
    if (client && client->isConnected()) client->disconnect();
    connected = false;
    recordingKnown = false;
    bool found = scanForCamera();
    connectingInProgress = false;
    if (found) drawScreen("CAMERA FOUND", "press A to connect");
    else drawScreen("NO GOPRO", "enable GoPro pairing");
  }

  if (connected && millis() - lastStatusQuery > 5000) {
    lastStatusQuery = millis();
    if (queryReq) queryReq->writeValue(QUERY_STATUS, sizeof(QUERY_STATUS), true);
  }

  // Update the M5 battery/USB indicator without replacing the current message.
  if (millis() - lastScreenRefresh >= 1000) {
    if (connected && recordingKnown && recording) drawCurrentState();
    else renderScreen();
  }
  delay(30);
}
