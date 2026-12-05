# statusled: GitHub Status Monitor

An ESP32-C3 sketch that checks [GitHub Status](https://www.githubstatus.com/) once a minute and shows the result on a 240×240 round GC9A01 display.

| Screen | Meaning |
|---|---|
| 🟩 **HEALTHY** | All systems operational (`indicator: none`) |
| 🟨 **WARNING** | Minor incident or degraded service (`indicator: minor`) |
| 🟥 **DOWN** | Major or critical outage (`indicator: major` / `critical`) |
| 🟨 **WARNING** + message | The device couldn't get a status: no WiFi, an API error, or a bad response |

Requests go over HTTPS and the server's certificate is checked against a pinned root CA. The connection is never left unverified (no `setInsecure()`).

## Hardware

| Part | Notes |
|---|---|
| **ESP32-C3 Super Mini** | Any ESP32-C3 board should work; adjust the pins below if yours differs |
| **GC9A01 1.28" round TFT display** | 240×240, SPI |
| **3D-printed case** | [Case model on MakerWorld](https://makerworld.com/models/2872376) |
| USB-C cable | Power and programming |

Both boards came from AliExpress. They're about **$5 per unit** for the electronics, but they're usually sold in packs of 5, so expect to spend about $25 up front.

### Wiring

```
ESP32-C3 Super Mini        GC9A01

3V3  --------------------- VCC
GND  --------------------- GND

GPIO4 -------------------- SCL / CLK
GPIO6 -------------------- SDA / DIN
GPIO7 -------------------- CS
GPIO3 -------------------- DC
GPIO2 -------------------- RST

3V3  --------------------- BL
```

The backlight (BL) is wired straight to 3V3, so it's always on at full brightness. The pins are set in the `LGFX` class in `statusled.ino`.

## Software

- [Arduino IDE 2](https://www.arduino.cc/en/software) (or `arduino-cli`)
- **esp32** board package by Espressif (Boards Manager)
- Libraries (Library Manager):
  - **LovyanGFX**
  - **ArduinoJson** v7 or later

### Board settings

- **Board:** ESP32C3 Dev Module
- **USB CDC On Boot:** Enabled (otherwise Serial Monitor output won't show over the Super Mini's native USB)
- **Serial Monitor baud:** 115200

## Setup

1. Clone the repo into your Arduino sketchbook folder. The folder must be named `statusled` to match the `.ino` file.
2. Copy the secrets template:
   ```sh
   cp secrets.h.example secrets.h
   ```
3. Edit `secrets.h` and fill in your WiFi SSID and password, plus the root CA certificate (see below).
4. Select the board and port, then upload.

`secrets.h` is in `.gitignore`. Never commit it.

### Getting the root CA certificate

The sketch needs the **root** certificate for the chain that serves `www.githubstatus.com`. To see the chain:

```sh
openssl s_client -showcerts -connect www.githubstatus.com:443 -servername www.githubstatus.com </dev/null
```

The last certificate's `i:` (issuer) line names the root CA, for example an Amazon, DigiCert or ISRG root. Download that root's PEM from the CA's own site and paste it into `GITHUB_ROOT_CA`. You can also export it from your browser's padlock → certificate viewer.

Root certificates last for years, but if the provider changes CA, HTTPS will fail and the screen will show **GitHub API error**. When that happens, repeat the steps above.

## Troubleshooting

At boot the sketch scans for WiFi and logs the results to the Serial Monitor at 115200 baud, marking your network with `<-- yours`.

- **Network not seen:** the SSID is case-sensitive, and the network must be 2.4 GHz.
- **"handshake timeout" / "authentication failed":** the password is probably wrong.
- **Weak or unreliable WiFi on a Super Mini:** the sketch already lowers TX power (`WIFI_POWER_8_5dBm`), which works around a known antenna issue on these boards.
- **GitHub API error:** check the HTTP code in the serial log. A negative code usually means the TLS handshake failed, so check the root CA.

## Configuration

| Setting | Location | Default |
|---|---|---|
| Poll interval | `CHECK_INTERVAL` | 60 s |
| Status URL | `GITHUB_STATUS_URL` | `https://www.githubstatus.com/api/v2/status.json` |
| Colors | `COLOR_*` defines | green / amber / red |
