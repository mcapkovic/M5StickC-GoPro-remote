# M5StickC GoPro BLE Remote (experimental)

A standalone one-button BLE remote for a GoPro HERO9–HERO13 using the official Open GoPro BLE interface.

## Behaviour

- **Button A (large front button)**
  - If disconnected: scan, connect/wake the GoPro, then start recording.
  - If connected and idle: start recording.
  - If recording: stop recording.
- **Button B (small side button)**: disconnect and force a fresh scan.
- Display shows `SEARCHING`, `WAKING`, `READY`, `REC`, or an error.

## Important status note

The firmware queries GoPro status **10 (Encoding)** and status **70 (Internal Battery Percentage)**. The parser follows the Open GoPro TLV response layout, but this project has not been hardware-tested by the author of this generated package. The serial monitor prints every response in hexadecimal, which is useful if HERO13 firmware returns a variant that needs a small parser adjustment.

## Requirements

- Original M5StickC (ESP32-PICO), USB-C cable
- GoPro HERO13 Black with current firmware
- macOS, Windows, or Linux computer
- Visual Studio Code
- PlatformIO extension for VS Code

## Flash using PlatformIO

1. Install **Visual Studio Code**.
2. In VS Code, install the extension **PlatformIO IDE**.
3. Unzip/open this folder in VS Code: `File → Open Folder`.
4. Connect the M5StickC by USB.
5. Wait for PlatformIO to install the ESP32 platform and `M5Unified` library.
6. Click the PlatformIO **Upload** arrow in the bottom toolbar, or run:

   ```bash
   pio run --target upload
   ```

7. Open the serial monitor at 115200 baud when troubleshooting:

   ```bash
   pio device monitor
   ```

### If upload cannot find the port

List serial ports:

```bash
pio device list
```

Then add the detected port to `platformio.ini`, for example on macOS:

```ini
upload_port = /dev/cu.usbserial-xxxxxxxx
monitor_port = /dev/cu.usbserial-xxxxxxxx
```

Some M5StickC units use a CH9102, CP210x, or FTDI USB-to-serial chip. Modern macOS usually supports the required driver automatically, but an older unit may need the matching vendor driver.

## First pairing

Pair once after the first flash or after erasing ESP32 flash / factory-resetting the GoPro:

1. Turn on the GoPro.
2. On the GoPro, open the wireless/device pairing screen used for connecting a new GoPro Quik device.
3. Keep that pairing screen open.
4. Restart the M5StickC.
5. Press **Button A**.
6. The display should progress through `SEARCHING`, `WAKING`, and `BOOTING`.
7. Accept/complete any pairing prompt shown by the camera.
8. Press Button A again if the first connection only completed pairing.

The ESP32 Bluetooth stack stores the BLE bond in flash, and the GoPro stores the client pairing. Later BLE connections should wake a sleeping camera during its advertised wake window.

## Normal use

1. Make sure the GoPro is in video mode or has the video preset you want.
2. Put the GoPro to sleep/off normally.
3. Press the large M5StickC Button A.
4. Wait until the display says `REC` before assuming recording started.
5. Press Button A again to stop.

The first press from camera sleep is slower because the remote must scan, connect, wake and wait for the camera to boot. When already connected, start/stop is quicker.

## Troubleshooting

### `NO GOPRO`

- Put the camera in pairing mode for the first connection.
- Keep the M5StickC close to the camera.
- The GoPro only advertises for remote wake for roughly eight hours after sleep.
- Make sure another device, especially the Quik app or official remote, is not already connected. A GoPro accepts only one BLE control connection at a time.

### Connects but does not record

- Ensure the camera has an SD card and is not reporting an SD/temperature/battery error.
- Open the serial monitor and inspect `Command response` and `Query response` bytes.
- Try pressing Button A once more after initial pairing.
- Update the GoPro firmware.

### Display remains `CONNECTED / status unknown`

The shutter command may still work, but the status parser did not recognize the response. Copy the `Query response:` lines from the serial monitor before changing code.

## Technical details

- GoPro advertises BLE service `0xFEA6`.
- Command request characteristic: `b5f90072-aa8d-11e3-9046-0002a5d5c51b`
- Command response: `...0073...`
- Query request: `...0076...`
- Query response: `...0077...`
- Shutter ON packet: `03 01 01 01`
- Shutter OFF packet: `03 01 01 00`
- Status query packet used here: `03 13 0A 46`

## Safety and reliability

This is experimental firmware and has not been validated on the user's particular M5StickC/HERO13 hardware. For recordings that cannot be repeated, verify the red recording indicators on the camera itself and test the remote thoroughly before relying on it.
