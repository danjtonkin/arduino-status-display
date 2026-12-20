# statusled: Service Status Monitor

An ESP32-C3 sketch that checks the health of one or more services once a minute and shows the result on a 240×240 round GC9A01 display. Out of the box it monitors [GitHub](https://www.githubstatus.com/), [Cloudflare](https://www.cloudflarestatus.com/), [Terraform Cloud](https://status.hashicorp.com/) (HCP Terraform) and [Microsoft Azure](https://azure.status.microsoft/). Add more services, such as other status pages, your own health endpoints, or anything reachable over HTTP or TCP, by editing one list in `config.h`.

Each screen shows the service name, its status, and a one-line description. With more than one service, the display moves to the next every 10 seconds.

| Screen | Meaning |
|---|---|
| 🟩 **HEALTHY** | The service reports that it is operational |
| 🟨 **WARNING** | Minor incident, degraded service, or a slow response |
| 🟥 **DOWN** | Major or critical outage, or the service didn't answer |
| 🟦 **MAINT** | The service reports planned maintenance |
| 🟨 **WARNING** + message | The device couldn't get a status: no WiFi, an API error, or a bad response |
| ⬛ **CHECKING** | The service hasn't been checked yet (only just after boot) |

Two things are always on screen besides the status:

- **Activity ring.** A light "comet" circles the rim of the display, one lap for each service's time on screen. It starts at 12 o'clock when a service appears, and the display moves to the next service as it gets back there. It also shows that the device is still running: if it stops, the device has hung.
- **Status dots** (two or more services). A row of dots along the bottom, one per service in list order, each filled with that service's latest status color. The larger dot is the service on screen. A red dot tells you something else is down before the display gets to it.

When a service's status has changed since its screen was last shown, the screen arrives with a **ripple**: the new color spreads out from the center like a drop landing in water, followed by two fainter waves, and then the text appears. It takes about a second, and that service then gets its full time on screen. A service's first result after boot counts as a change, so every service ripples once at startup. If the change happens to the service that's on screen, the ripple plays straight away.

Requests to `https://` URLs check the server's certificate against a pinned root CA. The connection is never left unverified (no `setInsecure()`).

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
3. Edit `secrets.h` and fill in your WiFi SSID and password, plus the root CA certificate for each service (see below).
4. Select the board and port, then upload.

`secrets.h` is in `.gitignore`. Never commit it.

### Upgrading from the GitHub-only version

Your existing `secrets.h` isn't touched by a pull, and it only has `GITHUB_ROOT_CA`. The default service list now needs three more constants, so the sketch won't compile until you do one of these:

- Copy the `CLOUDFLARE_ROOT_CA`, `HASHICORP_ROOT_CA` and `AZURE_ROOT_CA` definitions from `secrets.h.example` into your `secrets.h` and paste in the certificates (the table below says which).
- Or delete the Cloudflare, Terraform Cloud and Azure lines from `MONITORS` in `config.h` to keep monitoring GitHub only.

### Getting the root CA certificate

Every `https://` service needs the **root** certificate of the chain that serves it. `secrets.h` has a constant for each of the default services. At the time of writing they use these roots:

| Constant | Host | Root CA | Download |
|---|---|---|---|
| `GITHUB_ROOT_CA` | `www.githubstatus.com` | ISRG Root X1 | [letsencrypt.org/certificates](https://letsencrypt.org/certificates/) |
| `CLOUDFLARE_ROOT_CA` | `www.cloudflarestatus.com` | GTS Root R1 | [pki.goog/repo/certs/gtsr1.pem](https://pki.goog/repo/certs/gtsr1.pem) |
| `HASHICORP_ROOT_CA` | `status.hashicorp.com` | ISRG Root X1 (reuses `GITHUB_ROOT_CA`) | — |
| `AZURE_ROOT_CA` | `azure.status.microsoft` | DigiCert Global Root G2 | [cacerts.digicert.com/DigiCertGlobalRootG2.crt.pem](https://cacerts.digicert.com/DigiCertGlobalRootG2.crt.pem) |

If you don't want one of the default services, delete its line from `MONITORS` in `config.h` and you can leave its certificate out.

Providers do change CA, so check rather than trust the table. To see the chain a host serves:

```sh
openssl s_client -showcerts -connect www.githubstatus.com:443 -servername www.githubstatus.com </dev/null
```

The last certificate's `i:` (issuer) line names the root CA, for example an Amazon, DigiCert or ISRG root. Download that root's PEM from the CA's own site and paste it into `GITHUB_ROOT_CA`. You can also export it from your browser's padlock → certificate viewer.

Root certificates last for years, but if the provider changes CA, HTTPS will fail and the screen will show **Connection or TLS failed**. When that happens, repeat the steps above.

## Adding services

The services are the `MONITORS` list in `config.h`. Each line is one service, and they're shown in list order:

```cpp
const Monitor MONITORS[] = {
    statusPage("GitHub", "https://www.githubstatus.com/api/v2/status.json", GITHUB_ROOT_CA),
    statusPage("Cloudflare", "https://www.cloudflarestatus.com/api/v2/status.json", CLOUDFLARE_ROOT_CA),
    jsonMonitor("My API", "http://192.168.1.20:8080/actuator/health", nullptr, RULE_HEALTH),
    httpMonitor("Home Assistant", "http://192.168.1.10:8123/", nullptr),
    tcpMonitor("Postgres", "192.168.1.30", 5432),
};
```

The first argument is the name shown on the display. Names of 16 characters or fewer get the larger font.

For each `https://` service, add its root CA to `secrets.h` as another constant like `GITHUB_ROOT_CA` and pass it in. Services whose chains end at the same root can share one constant. Plain `http://` URLs and TCP checks take `nullptr`.

There are four kinds of monitor.

### JSON status: `statusPage` and `jsonMonitor`

Fetches a URL, reads one field from the JSON response, and maps its value to a status. This covers hosted status pages and health endpoints. A rule says which field to read and what its values mean. These rules are built in:

| Rule | Service type | URL to use |
|---|---|---|
| `RULE_STATUSPAGE` | Atlassian Statuspage and compatible pages: GitHub, Cloudflare, OpenAI, Claude, Discord and many others | `https://<status page>/api/v2/status.json` |
| `RULE_INSTATUS` | Instatus pages | `https://<status page>/summary.json` |
| `RULE_BETTERSTACK` | Better Stack status pages | `https://<status page>/index.json` |
| `RULE_STATUSIO` | Status.io pages | `https://api.status.io/1.0/status/<page id>` |
| `RULE_SLACK` | Slack | `https://slack-status.com/api/v2.0.0/current` |
| `RULE_HEALTH` | A health endpoint on a service you run, with a top-level `status` field: Spring Boot Actuator, ASP.NET health checks, the `health+json` format | Your endpoint, e.g. `/actuator/health` |

`statusPage(name, url, ca)` is shorthand for `jsonMonitor(name, url, ca, RULE_STATUSPAGE)`.

To check whether a status page is Statuspage-compatible, open `<status page>/api/v2/status.json` in a browser. If you get JSON with a `status.indicator` field, `statusPage` will work.

For anything else, define your own rule in `config.h`, above the `MONITORS` list:

```cpp
const JsonRule RULE_MINE = {
    "health.state",     // where the status is: object keys separated by dots
    "green",            // values that mean HEALTHY
    "yellow",           // WARNING
    "red,offline",      // DOWN
    "",                 // MAINT
    "health.message",   // where to find a description to show, or nullptr
    true                // if the request fails: true = DOWN, false = WARNING ("can't tell")
};
```

Value lists are comma-separated with no spaces and ignore case. Numbers match as text (`"100"`). A value in none of the lists shows as **WARNING** with "Unknown status". The path can only step through objects, not into arrays.

Only the fields the rule names are kept in memory, so large responses are fine. Use the final URL: redirects aren't followed.

#### One component of a status page: `statusPageComponent`

Some status pages cover far more than the part you use. HashiCorp's page, for example, covers every HashiCorp product in every region. `statusPageComponent` reads the status of a single named component instead of the page's overall status:

```cpp
statusPageComponent("Terraform Cloud", "https://status.hashicorp.com/api/v2/components.json",
                    HASHICORP_ROOT_CA, "HCP Terraform"),
```

The URL ends in `components.json` rather than `status.json`, and the last argument is the component's name as the status page shows it. If several components share a name, the first in the list is used. A name that isn't on the page shows as **WARNING** with "Component not found".

A custom rule can do the same for other formats by setting its last two fields: the path of the array to search, and the key in each element to compare with the component name. See `RULE_STATUSPAGE_COMPONENT` in `monitor.h`.

### Incident feed: `feedMonitor`

For services that publish only an RSS feed of current incidents. Microsoft Azure is one: it has no status API.

```cpp
feedMonitor("Azure", "https://azure.status.microsoft/en-us/status/feed/", AZURE_ROOT_CA),
```

- **HEALTHY** while the feed has no items.
- **WARNING** when it has any, with the newest item's title as the description.

A feed can't say how severe an incident is, so this never shows **DOWN**. Only use it with feeds that list current incidents. Most "incident history" feeds keep resolved incidents too, and would show a warning permanently.

### HTTP reachability: `httpMonitor`

For services with no status API. It requests the URL and looks only at the response:

- **HEALTHY** if the status code is 2xx or 3xx.
- **DOWN** for any other code, or no response.

Two optional arguments tighten this: `httpMonitor(name, url, ca, 200, 4000)` requires exactly `200`, and shows **WARNING** if the response took longer than 4000 ms. The time includes the TLS handshake, which takes a second or two on an ESP32-C3, so set the threshold for `https://` URLs with that in mind.

### TCP port: `tcpMonitor`

For services that don't speak HTTP, such as databases, MQTT brokers, or SSH. **HEALTHY** if the port accepts a connection, **DOWN** if not.

## Troubleshooting

At boot the sketch scans for WiFi and logs the results to the Serial Monitor at 115200 baud, marking your network with `<-- yours`. Every check is logged too, with the HTTP code, the value read, and the resulting status.

- **Network not seen:** the SSID is case-sensitive, and the network must be 2.4 GHz.
- **"handshake timeout" / "authentication failed":** the password is probably wrong.
- **Weak or unreliable WiFi on a Super Mini:** the sketch already lowers TX power (`WIFI_POWER_8_5dBm`), which works around a known antenna issue on these boards.
- **Connection or TLS failed:** the request never got an HTTP response. For an `https://` URL the usual cause is the wrong root CA.
- **No root CA configured:** an `https://` monitor was given `nullptr` instead of a certificate.
- **HTTP 301 / 302 on a JSON monitor:** the URL redirects. Use the address it redirects to.
- **Component not found:** the name given to `statusPageComponent` doesn't match any component. Open the `components.json` URL in a browser to see the exact names.
- **Invalid feed:** a `feedMonitor` URL returned something that isn't an RSS feed.
- **Unknown status: …:** the service returned a value the rule doesn't list. Add it to the rule.
- **Sketch too big:** the sketch uses about 92% of the default 1.2 MB app partition. If you add much code, pick a larger one under **Tools → Partition Scheme**.

## Configuration

| Setting | Location | Default |
|---|---|---|
| Services to monitor | `MONITORS` in `config.h` | GitHub, Cloudflare, Terraform Cloud, Azure |
| Time between checks of each service | `CHECK_INTERVAL` in `config.h` | 60 s |
| Time each service stays on screen | `ROTATE_INTERVAL` in `config.h` | 10 s |
| Activity ring | `ACTIVITY_RING` in `config.h` | on; laps once per `ROTATE_INTERVAL` |
| Ripple when a status changes | `CHANGE_RIPPLE` in `config.h` | on |
| Colors | `COLOR_*` constants in `statusled.ino` | green / amber / red / blue |
