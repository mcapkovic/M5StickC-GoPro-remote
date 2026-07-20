# Handover: M5StickC GoPro BLE Remote

## Objective

Build a standalone remote for an **original M5StickC** controlling a **GoPro HERO13 Black** over Bluetooth Low Energy.

Desired UX:

- The large front **Button A** behaves like the GoPro shutter button.
- When the GoPro is asleep/disconnected, one press should scan, connect/wake it, then start recording.
- When connected and idle, Button A starts recording.
- When recording, Button A stops recording.
- The M5StickC display should show connection and recording states such as `SEARCHING`, `WAKING`, `READY`, `REC`, and errors.
- No Home Assistant or Wi-Fi is involved.

## Repository layout

- `platformio.ini` — PlatformIO configuration for the original M5StickC.
- `src/main.cpp` — current experimental firmware.
- `README.md` — user flashing, pairing, and troubleshooting guide.
- `HANDOVER.md` — this file.

## Target hardware

- Original M5StickC, not Plus/Plus2.
- PlatformIO board: `m5stick-c`.
- ESP32 Arduino framework.
- GoPro HERO13 Black with recent firmware.

## Current PlatformIO environment

The user successfully started a PlatformIO upload/build on macOS. PlatformIO detected:

- Platform: `espressif32 7.0.1`
- Board: `M5Stick-C`
- Framework package: `framework-arduinoespressif32 3.20017.241212`
- ESP32 BLE Arduino: `2.0.0`
- M5Unified: `0.2.18`

The first build failed because the code had been written against a different BLE API variant. The source was then patched for this exact stack:

- `BLERemoteCharacteristic::writeValue()` accepts `uint8_t*`, not `const uint8_t*`.
- `writeValue()` returns `void`, not `bool`.
- Security is configured through `BLESecurity`; `BLEDevice::setSecurityAuth()` is unavailable.

The patched code has **not yet been confirmed to compile or run on hardware**. First task is to run a clean build and upload.

Recommended commands:

```bash
pio run --target clean
pio run
pio run --target upload
pio device monitor -b 115200
```

## Current implementation

`src/main.cpp` currently:

- Initializes M5Unified and rotates the display.
- Scans for the GoPro BLE service `0xFEA6`.
- Connects as a BLE GATT client.
- Resolves these Open GoPro characteristics:
  - Command request: `b5f90072-aa8d-11e3-9046-0002a5d5c51b`
  - Command response: `b5f90073-aa8d-11e3-9046-0002a5d5c51b`
  - Query request: `b5f90076-aa8d-11e3-9046-0002a5d5c51b`
  - Query response: `b5f90077-aa8d-11e3-9046-0002a5d5c51b`
- Subscribes to command and query notifications.
- Sends shutter commands:
  - Start: `03 01 01 01`
  - Stop: `03 01 01 00`
- Attempts to register/query status IDs:
  - `10` — encoding/recording state
  - `70` — internal battery percentage
- Prints all BLE command/query responses as hexadecimal to Serial.
- Uses Button B to disconnect and force a new scan.

## Highest-priority tasks

### 1. Confirm compilation with the installed PlatformIO stack

Run a clean build. Fix any remaining API mismatches without changing libraries unless necessary.

Pay particular attention to:

- `BLESecurity` enum/method compatibility.
- BLE scan callback ownership and lifetime.
- `BLEAdvertisedDevice` copying.
- `registerForNotify()` signature.
- M5Unified Button A/Button B mappings on the original M5StickC.

### 2. Verify Open GoPro packet correctness against current official documentation

Do not assume the generated packets or parser are fully correct. Confirm:

- Command and query UUIDs.
- Shutter ON/OFF packet framing.
- Status query command framing.
- Status registration command framing.
- Response framing and error-byte location.
- Status ID 10 recording semantics on HERO13.
- Status ID 70 battery semantics.

The current parser assumes a simple payload:

```text
frame length, response/query ID, error, status ID, value length, value...
```

This is the most likely part to require correction, especially if Open GoPro uses protobuf/TLV framing, multi-byte lengths, or segmented responses.

### 3. Test BLE pairing and bonding

Expected first-use flow:

1. Put HERO13 into the device/Quik pairing screen.
2. Press Button A on M5StickC.
3. Scan for service `0xFEA6`.
4. Connect and bond.
5. Store the bond in ESP32 NVS.
6. Reconnect later without pairing mode.

Validate whether `ESP_LE_AUTH_REQ_SC_BOND` with `ESP_IO_CAP_NONE` works with HERO13. If not, use the authentication mode recommended by Open GoPro examples for ESP32/no-I/O devices.

### 4. Confirm wake-from-sleep behavior

Test these separately:

- Camera awake and advertising.
- Camera recently powered off/asleep.
- Camera asleep for several hours.
- Camera outside its BLE wake advertising window.

The display must distinguish:

- no advertisement found,
- BLE connection failure,
- connected but camera still booting,
- command rejected,
- command sent but state not confirmed.

### 5. Make recording state authoritative

Do not use only a local Boolean toggle. The state should come from camera notifications/queries.

Required behavior:

- If the camera starts/stops recording using its physical button, the M5StickC should update.
- Do not display `REC` until the camera confirms recording.
- If a shutter command times out, show an error or `STATE UNKNOWN`.

### 6. Improve button behavior

Button A desired state machine:

```text
DISCONNECTED/ASLEEP:
  scan -> connect/wake -> wait ready -> query status -> shutter ON

CONNECTED + IDLE:
  shutter ON

CONNECTED + RECORDING:
  shutter OFF

UNKNOWN STATE:
  query state first; do not blindly toggle if avoidable
```

Add debouncing/busy-state protection so repeated presses cannot launch overlapping scans or commands.

### 7. Improve resource management

Current code has likely cleanup/lifetime issues:

- A new `AdvertisedCallbacks` is allocated on each scan and not explicitly freed.
- `foundCamera` is heap-allocated and manually deleted.
- Client/characteristic pointers need consistent reset after failure/disconnect.
- Avoid calling display redraw every 30 ms when nothing changed.
- Consider a non-blocking state machine instead of multi-second `delay()` calls.

These are not blockers for a prototype but should be addressed for reliability.

## Suggested implementation strategy

Keep the first hardware-test version minimal:

1. Compile and show a basic UI.
2. Scan and display discovered GoPro name/RSSI.
3. Connect and print discovered GATT characteristics.
4. Pair/bond successfully.
5. Send shutter ON/OFF while camera is already awake.
6. Parse command response correctly.
7. Query/subscribe to recording state.
8. Test wake after camera shutdown.
9. Add polished display and power management.

Do not implement deep sleep until BLE control is reliable.

## Expected display states

At minimum:

- `PRESS A`
- `SEARCHING`
- `PAIRING`
- `CONNECTING`
- `WAKING`
- `BOOTING`
- `READY`
- `STARTING`
- `REC`
- `STOPPING`
- `NO GOPRO`
- `CONNECT FAIL`
- `COMMAND FAIL`
- `STATE UNKNOWN`

Optional later:

- GoPro battery percentage.
- M5StickC battery percentage.
- RSSI.
- recording duration.
- current preset/mode.

## Serial logging needed

Keep or improve these logs:

- advertisement name, address, address type, RSSI, and advertised UUIDs,
- pairing/authentication events,
- connection/disconnection reason,
- GATT characteristic discovery,
- raw bytes for every command/query request,
- raw bytes for every command/query response,
- parsed command ID, error code, status ID, and value,
- timestamps for wake/connect/command latency.

## Known uncertainty

This code was generated without access to the physical M5StickC or HERO13. It should be treated as a prototype, not a validated implementation. The largest uncertainty is the exact Open GoPro response/status framing and ESP32 bonding behavior with HERO13.

For any recording that cannot be repeated, the camera's own red recording indicators remain the source of truth until the firmware has been thoroughly tested.
