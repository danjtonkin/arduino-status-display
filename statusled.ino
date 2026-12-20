#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

// WiFi credentials and root CA certificates
#include "secrets.h"

// The list of services to monitor, and the timing settings
#include "config.h"

// ============================================================
// WiFi & monitor state
// ============================================================
const char* WIFI_SSID = SECRET_WIFI_SSID;
const char* WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

const unsigned long WIFI_RETRY_INTERVAL = 10000;    // pause between failed WiFi attempts
const int REQUEST_TIMEOUT = 10000;                  // per connection / response, in ms
const unsigned long BODY_TIMEOUT = 30000;           // for reading a whole response body

const size_t MONITOR_COUNT = sizeof(MONITORS) / sizeof(MONITORS[0]);

enum NetState : uint8_t { NET_CONNECTING, NET_OFFLINE, NET_ONLINE };

// Networking runs on its own task so a slow request never freezes the display.
// The network task writes `statuses` and `netState`; loop() only reads them.
MonitorStatus statuses[MONITOR_COUNT];
SemaphoreHandle_t statusLock;
volatile uint32_t statusVersion = 0;    // bumped after every completed check
volatile NetState netState = NET_CONNECTING;

// ============================================================
// Display configuration
// ============================================================
class LGFX : public lgfx::LGFX_Device
{
    lgfx::Panel_GC9A01 _panel_instance;
    lgfx::Bus_SPI _bus_instance;

public:
    LGFX(void)
    {
        {
            auto cfg = _bus_instance.config();
            cfg.spi_host = SPI2_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = 40000000;
            cfg.freq_read  = 16000000;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;

            // ESP32-C3 Super Mini
            cfg.pin_sclk = 4;
            cfg.pin_mosi = 6;
            cfg.pin_miso = -1;
            cfg.pin_dc   = 3;

            _bus_instance.config(cfg);
            _panel_instance.setBus(&_bus_instance);
        }

        {
            auto cfg = _panel_instance.config();
            cfg.pin_cs   = 7;
            cfg.pin_rst  = 2;
            cfg.pin_busy = -1;

            cfg.panel_width  = 240;
            cfg.panel_height = 240;
            cfg.memory_width  = 240;
            cfg.memory_height = 240;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            cfg.offset_rotation = 0;
            cfg.dummy_read_pixel = 8;
            cfg.dummy_read_bits = 1;
            cfg.readable = false;
            cfg.invert = false;
            cfg.rgb_order = 1;
            cfg.dlen_16bit = false;
            cfg.bus_shared = false;

            _panel_instance.config(cfg);
        }

        setPanel(&_panel_instance);
    }
};

LGFX display;

// ============================================================
// HTTP response body as a plain stream
// ============================================================
// Lets a response be parsed as it arrives, without holding it all in memory, however the
// server frames it: with a Content-Length, chunked, or simply ending when it disconnects.
// Reads wait for data up to REQUEST_TIMEOUT and return -1 at the end of the body. The
// whole body must arrive within BODY_TIMEOUT, so a server that trickles data or never
// stops can't hold up the other monitors for long.
//
// Asking for HTTP/1.0 (HTTPClient::useHTTP10) would avoid chunked responses, but some
// status page hosts (status.hashicorp.com, for one) then deliver an empty body, so the
// chunks are decoded here instead.
class BodyStream : public Stream
{
    WiFiClient& _client;
    bool _chunked;
    bool _untilClose;   // no Content-Length and not chunked: the body ends at disconnect
    long _remaining;    // bytes left in the body, or in the current chunk
    bool _ended = false;
    bool _complete = false;
    bool _disconnected = false;
    unsigned long _started = millis();

    int readRaw()
    {
        unsigned long start = millis();
        while (millis() - start < (unsigned long)REQUEST_TIMEOUT &&
               millis() - _started < BODY_TIMEOUT)
        {
            int c = _client.read();
            if (c >= 0)
                return c;
            if (!_client.connected() && !_client.available())
            {
                _disconnected = true;
                break;
            }
            delay(1);
        }
        return -1;
    }

    // Reads the "<hex size>\r\n" line that starts each chunk. A size of 0 ends the body.
    bool nextChunk()
    {
        char line[20];
        size_t length = 0;

        for (;;)
        {
            int c = readRaw();
            if (c < 0)
                return false;
            if (c == '\n')
            {
                if (length == 0)
                    continue;       // the blank line that closes the previous chunk
                break;
            }
            if (c != '\r' && length < sizeof(line) - 1)
                line[length++] = (char)c;
        }

        line[length] = '\0';
        _remaining = strtol(line, nullptr, 16);
        if (_remaining == 0 && length > 0)
            _complete = true;       // the zero-size chunk that ends the body
        return _remaining > 0;
    }

public:
    BodyStream(WiFiClient& client, bool chunked, int contentLength)
        : _client(client), _chunked(chunked), _untilClose(!chunked && contentLength < 0),
          _remaining(chunked ? 0 : (contentLength >= 0 ? contentLength : LONG_MAX))
    {
        setTimeout(0);  // read() does its own waiting, so Stream's retry loop isn't needed
    }

    int read() override
    {
        if (_ended)
            return -1;

        if (_remaining == 0)
        {
            if (!_chunked)
                _complete = true;   // all Content-Length bytes have been read
            if (!_chunked || !nextChunk())
            {
                _ended = true;
                return -1;
            }
        }

        int c = readRaw();
        if (c < 0)
        {
            _ended = true;
            if (_untilClose && _disconnected)
                _complete = true;   // for this framing, the disconnect is the end
        }
        else
        {
            _remaining--;
        }
        return c;
    }

    // True once the body has been read to its proper end. False if reading stopped
    // early (a timeout or a dropped connection) or hasn't reached the end yet.
    bool complete() const { return _complete; }

    int available() override { return _ended ? 0 : 1; }
    int peek() override { return -1; }
    size_t write(uint8_t) override { return 0; }
};

// ============================================================
// Colors (0xRRGGBB)
// ============================================================
const uint32_t COLOR_HEALTHY = 0x00BE46;
const uint32_t COLOR_WARNING = 0xEBB400;
const uint32_t COLOR_DOWN    = 0xD21E1E;
const uint32_t COLOR_MAINT   = 0x0A6EC8;
const uint32_t COLOR_BLACK   = 0x000000;
const uint32_t COLOR_WHITE   = 0xFFFFFF;

// Mixes `whitePct` percent of white into a color and returns it in the display's format.
uint16_t tint(uint32_t rgb, uint8_t whitePct)
{
    uint8_t r = rgb >> 16, g = rgb >> 8, b = rgb;
    r += (255 - r) * whitePct / 100;
    g += (255 - g) * whitePct / 100;
    b += (255 - b) * whitePct / 100;
    return display.color565(r, g, b);
}

const char* stateLabel(ServiceState state)
{
    switch (state)
    {
        case STATE_PENDING:     return "CHECKING";
        case STATE_HEALTHY:     return "HEALTHY";
        case STATE_DOWN:        return "DOWN";
        case STATE_MAINTENANCE: return "MAINT";
        default:                return "WARNING";   // STATE_WARNING and STATE_UNKNOWN
    }
}

uint32_t stateColor(ServiceState state)
{
    switch (state)
    {
        case STATE_PENDING:     return COLOR_BLACK;
        case STATE_HEALTHY:     return COLOR_HEALTHY;
        case STATE_DOWN:        return COLOR_DOWN;
        case STATE_MAINTENANCE: return COLOR_MAINT;
        default:                return COLOR_WARNING;
    }
}

const char* defaultDescription(ServiceState state)
{
    switch (state)
    {
        case STATE_HEALTHY:     return "All Systems Operational";
        case STATE_WARNING:     return "Degraded Service";
        case STATE_DOWN:        return "Major Service Outage";
        case STATE_MAINTENANCE: return "Under Maintenance";
        default:                return "";
    }
}

// ============================================================
// Activity ring: a comet that orbits the rim to show the device is alive.
// It makes one lap per ROTATE_INTERVAL, starting from 12 o'clock when a service
// comes on screen and arriving back there as the display moves to the next one.
// ============================================================
const int RING_INNER = 114;
const int RING_OUTER = 119;
const int RING_SEGMENTS = 60;       // 6 degrees each
const int RING_TOP_SEGMENT = 45;    // 12 o'clock (angles start at 3 o'clock, clockwise)
const int COMET_TAIL = 12;          // segments, fading from head to track
const uint8_t TRACK_TINT = 10;      // percent white mixed into the background
const uint8_t COMET_TINT = 75;

uint32_t screenColor = COLOR_BLACK; // background of whatever is on screen now
unsigned long lapStart = 0;         // when the current lap (and screen) began
int cometHead = RING_TOP_SEGMENT;
bool ringNeedsRepaint = false;

void paintRingSegment(int segment, uint8_t whitePct)
{
    segment = ((segment % RING_SEGMENTS) + RING_SEGMENTS) % RING_SEGMENTS;
    float angle = segment * (360.0f / RING_SEGMENTS);
    display.fillArc(120, 120, RING_INNER, RING_OUTER,
                    angle, angle + 360.0f / RING_SEGMENTS, tint(screenColor, whitePct));
}

// Each segment is painted once, in its final color, so the ring never flickers.
void paintComet()
{
    for (int k = 0; k < COMET_TAIL; k++)
        paintRingSegment(cometHead - k, COMET_TINT - (COMET_TINT - TRACK_TINT) * k / COMET_TAIL);
    paintRingSegment(cometHead - COMET_TAIL, TRACK_TINT);
}

void animateRing()
{
    if (!ACTIVITY_RING)
        return;

    unsigned long elapsed = (millis() - lapStart) % ROTATE_INTERVAL;
    int target = (RING_TOP_SEGMENT + elapsed * RING_SEGMENTS / ROTATE_INTERVAL) % RING_SEGMENTS;

    // After a full-screen redraw the ring is blank, so the comet can start wherever it belongs.
    if (ringNeedsRepaint)
    {
        ringNeedsRepaint = false;
        cometHead = target;
        paintComet();
    }

    // Step one segment at a time so a late frame can't leave a piece of the tail behind.
    while (cometHead != target)
    {
        cometHead = (cometHead + 1) % RING_SEGMENTS;
        paintComet();
    }
}

// ============================================================
// Change ripple: played when a service's screen comes up with a different status from
// the one it showed last time. The new color spreads out from the center like a drop
// landing in water: three soft-edged waves, each fainter than the one before. The text
// is drawn once the waves have passed.
//
// The screen is treated as rings one pixel wide around the center. Every frame works out
// the color of each ring and repaints only the rings whose color changed, a row of pixels
// at a time. (The library's fillArc tests every pixel with floating-point math, which is
// far too slow on an ESP32-C3 to animate with.)
// ============================================================
const int RIPPLE_WAVES = 3;
const unsigned long RIPPLE_TRAVEL = 900;    // ms for one wave to go from center to rim
const unsigned long RIPPLE_GAP = 200;       // ms between one wave starting and the next
const int RIPPLE_RISE = 3;                  // pixels from a wave's front up to its crest
const int RIPPLE_FALL = 16;                 // pixels from the crest back down to nothing
const uint8_t RIPPLE_PEAK[RIPPLE_WAVES] = { 70, 45, 28 };   // percent white at the crest
const int RIPPLE_FADE = 35;                 // percent of its height a wave loses on the way

const int RIPPLE_RINGS = 120;               // ring 120 is the edge of the panel
const int RIPPLE_REACH = RIPPLE_RINGS + RIPPLE_RISE + RIPPLE_FALL;  // a front ends off the rim

// rippleEdge[r][y]: on a row y pixels above or below the center, ring r and the rings
// inside it cover this many pixels from the center outwards (the center one included).
uint8_t rippleEdge[RIPPLE_RINGS + 1][RIPPLE_RINGS + 1];

void buildRippleEdges()
{
    static bool built = false;
    if (built)
        return;
    built = true;

    for (int r = 0; r <= RIPPLE_RINGS; r++)
    {
        int x = r + 1;
        for (int y = 0; y <= RIPPLE_RINGS; y++)
        {
            while (x > 0 && (x - 1) * (x - 1) + y * y >= r * (r + 1))
                x--;
            rippleEdge[r][y] = x;
        }
    }
}

// Paints rings `first` to `last` (first >= 1), ring r in colors[r].
void paintRings(int first, int last, const int32_t* colors)
{
    static uint16_t line[2 * RIPPLE_RINGS + 1];     // one row of pixels; the center is in the middle

    for (int y = -last; y <= last; y++)
    {
        int row = 120 + y;
        const int ay = abs(y);
        int outer = rippleEdge[last][ay];
        int inner = rippleEdge[first - 1][ay];
        if (row < 0 || row > 239 || outer == inner)
            continue;

        int x = inner;
        for (int r = first; r <= last; r++)
            for (int edge = rippleEdge[r][ay]; x < edge; x++)
                line[RIPPLE_RINGS + x] = line[RIPPLE_RINGS - x] = colors[r];

        if (inner == 0)
        {
            // The rings cross this row in one piece.
            int left = 120 - (outer - 1);
            int width = min(2 * outer - 1, 240 - left);
            display.pushImage(left, row, width, 1, &line[RIPPLE_RINGS - (outer - 1)]);
        }
        else
        {
            // One piece on each side of the rings inside `first`.
            int width = outer - inner;
            display.pushImage(120 - (outer - 1), row, width, 1, &line[RIPPLE_RINGS - (outer - 1)]);
            display.pushImage(120 + inner, row, min(width, 120 - inner), 1, &line[RIPPLE_RINGS + inner]);
        }
    }
}

// How much of its crest height a wave has at `behind` pixels behind its front:
// 0 to 1, a quick rise and then a longer, curved fall.
float rippleHeight(float behind)
{
    if (behind <= 0 || behind >= RIPPLE_RISE + RIPPLE_FALL)
        return 0;
    if (behind < RIPPLE_RISE)
        return behind / RIPPLE_RISE;

    float left = 1.0f - (behind - RIPPLE_RISE) / RIPPLE_FALL;
    return left * left;
}

// Takes a little over a second and returns with the screen filled in `color`.
void playRipple(uint32_t color)
{
    const unsigned long total = RIPPLE_TRAVEL + RIPPLE_GAP * (RIPPLE_WAVES - 1);
    int32_t shown[RIPPLE_RINGS + 1];    // color each ring has now; -1 while it still shows the old screen
    int32_t wanted[RIPPLE_RINGS + 1];

    buildRippleEdges();
    for (int r = 0; r <= RIPPLE_RINGS; r++)
        shown[r] = -1;

    display.setSwapBytes(true);     // the row buffer holds colors as tint() returns them
    unsigned long start = millis();

    for (bool done = false; !done; )
    {
        unsigned long now = millis() - start;
        done = (now >= total);

        // Where each wave's front is, and how high its crest is by now.
        float front[RIPPLE_WAVES];
        float peak[RIPPLE_WAVES];
        for (int k = 0; k < RIPPLE_WAVES; k++)
        {
            float progress = 0;
            if (now > k * RIPPLE_GAP)
                progress = min(1.0f, (float)(now - k * RIPPLE_GAP) / RIPPLE_TRAVEL);

            // Fast at the center, slowing towards the rim.
            front[k] = RIPPLE_REACH * (1.0f - (1.0f - progress) * (1.0f - progress));
            peak[k] = RIPPLE_PEAK[k] * (1.0f - progress * RIPPLE_FADE / 100);
        }

        for (int r = 1; r <= RIPPLE_RINGS; r++)
        {
            wanted[r] = shown[r];
            if (r > front[0])
                continue;           // the first wave hasn't got here yet

            float white = 0;
            for (int k = 0; k < RIPPLE_WAVES; k++)
                white += peak[k] * rippleHeight(front[k] - r);
            wanted[r] = tint(color, (uint8_t)min(white, 90.0f));
        }

        // Repaint each run of neighboring rings whose color changed.
        display.startWrite();
        for (int r = 1; r <= RIPPLE_RINGS; r++)
        {
            if (wanted[r] == shown[r])
                continue;

            int first = r;
            while (r < RIPPLE_RINGS && wanted[r + 1] != shown[r + 1])
                r++;
            paintRings(first, r, wanted);
        }
        display.endWrite();

        memcpy(shown, wanted, sizeof(shown));
        delay(1);   // lets the network task run
    }

    display.setSwapBytes(false);
}

// ============================================================
// Screens
// ============================================================
// With `ripple`, the new background spreads over the old screen instead of replacing it.
void clearScreen(uint32_t color, bool ripple)
{
    screenColor = color;

    if (ripple)
        playRipple(color);
    else
        display.fillScreen(tint(color, 0));

    if (ACTIVITY_RING)
    {
        display.fillArc(120, 120, RING_INNER, RING_OUTER, 0, 360, tint(color, TRACK_TINT));
        ringNeedsRepaint = true;
    }

    display.setTextDatum(middle_center);
    display.setTextColor(tint(COLOR_WHITE, 0));
}

// One dot per monitor along the bottom, each filled with that service's latest status
// color and outlined in white. The dot for the service on screen is larger.
const size_t MAX_DOTS = 10;     // more than this won't fit inside the ring

void drawDots(const MonitorStatus* view, size_t current)
{
    if (MONITOR_COUNT < 2 || MONITOR_COUNT > MAX_DOTS)
        return;

    const int spacing = 16;
    int x = 120 - (int)(MONITOR_COUNT - 1) * spacing / 2;

    for (size_t i = 0; i < MONITOR_COUNT; i++, x += spacing)
    {
        int radius = (i == current) ? 6 : 4;
        display.fillCircle(x, 200, radius + 1, tint(COLOR_WHITE, 0));
        display.fillCircle(x, 200, radius, tint(stateColor(view[i].state), 0));
    }
}

void drawMonitor(const MonitorStatus* view, size_t current, bool ripple)
{
    const MonitorStatus& status = view[current];
    const char* name = MONITORS[current].name;

    clearScreen(stateColor(status.state), ripple);

    display.setTextSize(strlen(name) <= 16 ? 2 : 1);
    display.drawString(name, 120, 66);

    display.setTextSize(4);
    display.drawString(stateLabel(status.state), 120, 115);

    display.setTextSize(1);
    display.drawString(status.description, 120, 155);

    drawDots(view, current);
}

void showConnecting()
{
    clearScreen(COLOR_BLACK, false);

    display.setTextSize(2);
    display.drawString("CONNECTING", 120, 110);

    display.setTextSize(1);
    display.drawString("WiFi", 120, 140);
}

void showError(const char* message)
{
    clearScreen(COLOR_WARNING, false);

    display.setTextSize(3);
    display.drawString("WARNING", 120, 105);

    display.setTextSize(1);
    display.drawString(message, 120, 140);
}

// ============================================================
// WiFi
// ============================================================
const char* wifiReason(uint8_t r)
{
    switch (r)
    {
        case 2:   return "auth expired";
        case 15:  return "handshake timeout (usually wrong password)";
        case 201: return "network not found";
        case 202: return "authentication failed (wrong password?)";
        case 203: return "association failed (router rejected it)";
        case 204: return "handshake timeout (usually wrong password)";
        default:  return "other";
    }
}

void onWiFiEvent(WiFiEvent_t event, WiFiEventInfo_t info)
{
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    {
        uint8_t r = info.wifi_sta_disconnected.reason;
        Serial.printf("\nDisconnected, reason %u: %s\n", r, wifiReason(r));
    }
}

void scanWiFi()
{
    Serial.printf("Looking for SSID '%s' (%d chars), password %d chars\n",
                  WIFI_SSID, strlen(WIFI_SSID), strlen(WIFI_PASSWORD));
    int n = WiFi.scanNetworks();
    bool found = false;
    for (int i = 0; i < n; i++)
    {
        bool mine = (WiFi.SSID(i) == WIFI_SSID);
        found |= mine;
        Serial.printf("  %-32s %4d dBm  ch %2d%s\n", WiFi.SSID(i).c_str(),
                      WiFi.RSSI(i), WiFi.channel(i), mine ? "  <-- yours" : "");
    }
    if (!found)
        Serial.println("Your network was NOT seen. Check the name (case-sensitive) and that it's 2.4 GHz.");
    WiFi.scanDelete();
}

bool connectWiFi()
{
    if (WiFi.status() == WL_CONNECTED)
        return true;

    WiFi.mode(WIFI_STA);

    static bool scanned = false;
    if (!scanned) { scanWiFi(); scanned = true; }

    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
    WiFi.setTxPower(WIFI_POWER_8_5dBm);   // Super Mini antenna fix
    Serial.print("Connecting to WiFi");

    unsigned long start = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - start < 15000)
    {
        delay(500);
        Serial.print(".");
    }

    Serial.println();

    if (WiFi.status() == WL_CONNECTED)
    {
        Serial.print("Connected. IP: ");
        Serial.println(WiFi.localIP());
        return true;
    }

    Serial.println("WiFi connection failed.");
    return false;
}

// ============================================================
// Checks
// ============================================================
void setResult(MonitorStatus& result, ServiceState state, const char* description)
{
    result.state = state;
    strlcpy(result.description, description ? description : "", sizeof(result.description));
}

// True if `value` is one of the comma-separated entries in `list` (case-insensitive).
bool listContains(const char* list, const char* value)
{
    size_t length = strlen(value);
    if (list == nullptr || length == 0)
        return false;

    for (const char* entry = list; *entry != '\0'; )
    {
        const char* comma = strchr(entry, ',');
        size_t entryLength = comma ? (size_t)(comma - entry) : strlen(entry);

        if (entryLength == length && strncasecmp(entry, value, length) == 0)
            return true;
        if (comma == nullptr)
            break;
        entry = comma + 1;
    }
    return false;
}

// Walks a dot-separated path ("status.indicator") inside an ArduinoJson filter, creating
// objects as needed. Returns the object that holds the last key, and that key in `lastKey`.
JsonObject filterParent(JsonObject node, const char* path, String& lastKey)
{
    lastKey = path;

    for (int dot = lastKey.indexOf('.'); dot >= 0; dot = lastKey.indexOf('.'))
    {
        String key = lastKey.substring(0, dot);
        lastKey = lastKey.substring(dot + 1);
        node = node[key].is<JsonObject>() ? node[key].as<JsonObject>() : node[key].to<JsonObject>();
    }
    return node;
}

// Marks a path as wanted in the filter.
void addFilterPath(JsonObject root, const char* path)
{
    String key;
    JsonObject parent = filterParent(root, path, key);
    parent[key] = true;
}

JsonVariantConst lookupPath(JsonVariantConst node, const char* path)
{
    String rest(path);

    for (int dot = rest.indexOf('.'); dot >= 0; dot = rest.indexOf('.'))
    {
        node = node[rest.substring(0, dot)];
        rest = rest.substring(dot + 1);
    }
    return node[rest];
}

// Reads the status out of an open HTTP response using the monitor's JSON rule.
// `component` is only used by rules that have a listPath.
void readJsonStatus(const JsonRule& rule, const char* component, Stream& body, MonitorStatus& result)
{
    // Only the fields the rule names are kept, so large documents still fit in memory.
    JsonDocument filter;
    JsonObject wanted = filter.to<JsonObject>();

    if (rule.listPath)
    {
        // A filter with one array element applies to every element of the real array.
        String key;
        JsonObject parent = filterParent(wanted, rule.listPath, key);
        wanted = parent[key].to<JsonArray>().add<JsonObject>();
        addFilterPath(wanted, rule.matchKey);
    }

    addFilterPath(wanted, rule.statusPath);
    if (rule.descriptionPath)
        addFilterPath(wanted, rule.descriptionPath);

    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, body, DeserializationOption::Filter(filter));

    if (error)
    {
        Serial.printf("  JSON error: %s\n", error.c_str());
        setResult(result, STATE_UNKNOWN, "Invalid API response");
        return;
    }

    // Where the status is read from: the whole document, or one element of a list.
    JsonVariantConst scope = doc.as<JsonVariantConst>();

    if (rule.listPath)
    {
        JsonArrayConst list = lookupPath(scope, rule.listPath).as<JsonArrayConst>();
        scope = JsonVariantConst();

        for (JsonVariantConst element : list)
        {
            const char* key = lookupPath(element, rule.matchKey).as<const char*>();
            if (key && component && strcasecmp(key, component) == 0)
            {
                scope = element;
                break;
            }
        }

        if (scope.isNull())
        {
            Serial.printf("  No '%s' in %s\n", component ? component : "", rule.listPath);
            setResult(result, STATE_UNKNOWN, "Component not found");
            return;
        }
    }

    JsonVariantConst status = lookupPath(scope, rule.statusPath);
    if (status.isNull())
    {
        setResult(result, STATE_UNKNOWN, "No status returned");
        return;
    }

    char value[32];
    if (status.is<const char*>())
        strlcpy(value, status.as<const char*>(), sizeof(value));
    else
        serializeJson(status, value, sizeof(value));

    Serial.printf("  %s = %s\n", rule.statusPath, value);

    ServiceState state;
    if (listContains(rule.healthy, value))          state = STATE_HEALTHY;
    else if (listContains(rule.warning, value))     state = STATE_WARNING;
    else if (listContains(rule.down, value))        state = STATE_DOWN;
    else if (listContains(rule.maintenance, value)) state = STATE_MAINTENANCE;
    else
    {
        char message[sizeof(result.description)];
        snprintf(message, sizeof(message), "Unknown status: %s", value);
        setResult(result, STATE_UNKNOWN, message);
        return;
    }

    const char* description = nullptr;
    if (rule.descriptionPath)
        description = lookupPath(scope, rule.descriptionPath).as<const char*>();

    setResult(result, state, description ? description : defaultDescription(state));
}

// Reads an open HTTP response as an RSS feed of current incidents.
void readFeedStatus(Stream& body, MonitorStatus& result)
{
    // An error page must not pass for an empty feed, so insist on the RSS channel first.
    if (!body.find("<channel"))
    {
        setResult(result, STATE_UNKNOWN, "Invalid feed");
        return;
    }

    if (!body.find("<item"))
    {
        setResult(result, STATE_HEALTHY, "No active incidents");
        return;
    }

    // The newest incident's title: everything up to </title>, which may be wrapped
    // in <![CDATA[ ... ]]>.
    String title;
    if (body.find("<title>"))
    {
        const char* closing = "</title>";
        for (int c = body.read(); c >= 0 && title.length() < 200; c = body.read())
        {
            title += (char)c;
            if (title.endsWith(closing))
            {
                title = title.substring(0, title.length() - strlen(closing));
                break;
            }
        }
        title.trim();

        if (title.startsWith("<![CDATA["))
        {
            title = title.substring(9);
            int end = title.indexOf("]]>");
            if (end >= 0)
                title = title.substring(0, end);
            title.trim();
        }
    }

    Serial.printf("  Incident: %s\n", title.c_str());
    setResult(result, STATE_WARNING, title.length() ? title.c_str() : "Active incident");
}

void checkOverHttp(const Monitor& monitor, MonitorStatus& result)
{
    bool isJson = (monitor.type == MONITOR_JSON);
    bool isHttp = (monitor.type == MONITOR_HTTP);
    bool secure = (strncmp(monitor.target, "https://", 8) == 0);

    // What it means when the request itself fails: for a status page that's "can't tell",
    // for a direct check of a service that's the service being down.
    bool failedIsDown = isHttp || (isJson && monitor.rule->unreachableIsDown);
    ServiceState failed = failedIsDown ? STATE_DOWN : STATE_UNKNOWN;

    if (secure && monitor.rootCa == nullptr)
    {
        // The connection is never left unverified, so there is no fallback here.
        setResult(result, STATE_UNKNOWN, "No root CA configured");
        return;
    }

    WiFiClient plainClient;
    WiFiClientSecure secureClient;
    HTTPClient http;

    bool begun;
    if (secure)
    {
        secureClient.setCACert(monitor.rootCa);
        secureClient.setHandshakeTimeout(REQUEST_TIMEOUT / 1000);   // seconds
        begun = http.begin(secureClient, monitor.target);
    }
    else
    {
        begun = http.begin(plainClient, monitor.target);
    }

    if (!begun)
    {
        setResult(result, STATE_UNKNOWN, "Invalid URL");
        return;
    }

    http.setConnectTimeout(REQUEST_TIMEOUT);
    http.setTimeout(REQUEST_TIMEOUT);
    http.setUserAgent("statusled");

    // Needed afterwards to know how the body is framed (see BodyStream).
    const char* wantedHeaders[] = { "Transfer-Encoding" };
    http.collectHeaders(wantedHeaders, 1);

    unsigned long start = millis();
    int httpCode = http.GET();
    unsigned long elapsed = millis() - start;

    Serial.printf("  HTTP response: %d (%lu ms)\n", httpCode, elapsed);

    char message[sizeof(result.description)];

    if (httpCode < 0)
    {
        Serial.printf("  %s\n", HTTPClient::errorToString(httpCode).c_str());
        setResult(result, failed, secure ? "Connection or TLS failed" : "Connection failed");
    }
    else if (!isHttp)
    {
        if (httpCode != HTTP_CODE_OK)
        {
            snprintf(message, sizeof(message), "HTTP %d", httpCode);
            setResult(result, failed, message);
        }
        else
        {
            bool chunked = http.header("Transfer-Encoding").equalsIgnoreCase("chunked");
            BodyStream body(http.getStream(), chunked, http.getSize());

            if (isJson)
                readJsonStatus(*monitor.rule, monitor.component, body, result);
            else
                readFeedStatus(body, result);

            // "No incidents" is only true of a whole feed. If the body was cut short,
            // the incidents may be in the part that never arrived. (JSON doesn't need
            // this: a cut-off document fails to parse.)
            if (!isJson && result.state == STATE_HEALTHY && !body.complete())
                setResult(result, STATE_UNKNOWN, "Incomplete response");
        }
    }
    else
    {
        bool ok = monitor.expectCode ? (httpCode == monitor.expectCode)
                                     : (httpCode >= 200 && httpCode < 400);
        bool slow = (monitor.slowMs != 0 && elapsed > monitor.slowMs);

        snprintf(message, sizeof(message), "HTTP %d in %lu ms", httpCode, elapsed);
        setResult(result, !ok ? STATE_DOWN : slow ? STATE_WARNING : STATE_HEALTHY, message);
    }

    http.end();
}

void checkTcp(const Monitor& monitor, MonitorStatus& result)
{
    WiFiClient client;
    char message[sizeof(result.description)];

    unsigned long start = millis();
    bool connected = client.connect(monitor.target, monitor.port, REQUEST_TIMEOUT);
    unsigned long elapsed = millis() - start;
    client.stop();

    if (connected)
        snprintf(message, sizeof(message), "Port %u open in %lu ms", monitor.port, elapsed);
    else
        snprintf(message, sizeof(message), "Port %u unreachable", monitor.port);

    setResult(result, connected ? STATE_HEALTHY : STATE_DOWN, message);
}

void checkMonitor(size_t index)
{
    const Monitor& monitor = MONITORS[index];
    MonitorStatus result;

    Serial.printf("Checking %s (%s)\n", monitor.name, monitor.target);

    if (monitor.type == MONITOR_TCP)
        checkTcp(monitor, result);
    else
        checkOverHttp(monitor, result);

    // If the device's own WiFi dropped during the check, the result says nothing about
    // the service. Keep the previous one; the monitor stays due and is retried on reconnect.
    if (WiFi.status() != WL_CONNECTED)
    {
        Serial.printf("  %s: WiFi dropped during the check, result discarded\n", monitor.name);
        return;
    }

    result.lastCheck = millis();
    Serial.printf("  %s: %s - %s\n", monitor.name, stateLabel(result.state), result.description);

    xSemaphoreTake(statusLock, portMAX_DELAY);
    statuses[index] = result;
    statusVersion = statusVersion + 1;
    xSemaphoreGive(statusLock);
}

// The monitor that most needs a check: never-checked ones first, then the most overdue.
// Returns -1 if nothing is due yet.
int nextDueMonitor()
{
    int due = -1;
    unsigned long oldest = 0;

    for (size_t i = 0; i < MONITOR_COUNT; i++)
    {
        if (statuses[i].state == STATE_PENDING)
            return i;

        unsigned long age = millis() - statuses[i].lastCheck;
        if (age >= CHECK_INTERVAL && age >= oldest)
        {
            oldest = age;
            due = i;
        }
    }
    return due;
}

void networkTask(void*)
{
    for (;;)
    {
        if (WiFi.status() != WL_CONNECTED)
        {
            netState = NET_CONNECTING;
            if (!connectWiFi())
            {
                netState = NET_OFFLINE;
                delay(WIFI_RETRY_INTERVAL);
                continue;
            }
        }
        netState = NET_ONLINE;

        int due = nextDueMonitor();
        if (due >= 0)
            checkMonitor(due);

        delay(100);
    }
}

// ============================================================
// Setup
// ============================================================
void setup()
{
    Serial.begin(115200);
    delay(500);

    Serial.println();
    Serial.println("==============================");
    Serial.println(" Status Monitor");
    Serial.println("==============================");
    Serial.printf("%u monitor(s) configured\n", (unsigned)MONITOR_COUNT);

    display.init();
    display.setRotation(0);
    showConnecting();

    for (size_t i = 0; i < MONITOR_COUNT; i++)
        setResult(statuses[i], STATE_PENDING, "");

    statusLock = xSemaphoreCreateMutex();
    WiFi.onEvent(onWiFiEvent);

    // TLS handshakes need a generous stack.
    xTaskCreate(networkTask, "network", 12288, nullptr, 1, nullptr);
}

// ============================================================
// Main loop: display only. All networking happens in networkTask.
// ============================================================
void loop()
{
    static MonitorStatus view[MONITOR_COUNT];   // the display's own copy of the statuses
    static NetState shownNet = NET_CONNECTING;  // matches the screen drawn in setup()
    static uint32_t shownVersion = 0;
    static size_t current = 0;

    // The status each service had when its screen was last drawn. A service that hasn't
    // been checked yet counts as CHECKING, so its first result is a change too.
    static ServiceState lastShown[MONITOR_COUNT];   // zero-initialized: STATE_PENDING

    NetState net = netState;
    bool redraw = false;

    if (net != shownNet)
    {
        shownNet = net;
        redraw = true;
        lapStart = millis();
    }

    if (net == NET_ONLINE)
    {
        if (MONITOR_COUNT > 1 && millis() - lapStart >= ROTATE_INTERVAL)
        {
            current = (current + 1) % MONITOR_COUNT;
            lapStart += ROTATE_INTERVAL;    // keeps the comet's lap exactly in step
            redraw = true;
        }

        if (statusVersion != shownVersion)
        {
            MonitorStatus before = view[current];

            xSemaphoreTake(statusLock, portMAX_DELAY);
            shownVersion = statusVersion;
            memcpy(view, statuses, sizeof(view));
            xSemaphoreGive(statusLock);

            // Repaint the whole screen only if what it shows actually changed.
            if (before.state != view[current].state ||
                strcmp(before.description, view[current].description) != 0)
                redraw = true;
            else
                drawDots(view, current);
        }

        if (redraw)
        {
            ServiceState state = view[current].state;
            bool changed = (state != lastShown[current]);

            if (changed)
                Serial.printf("%s changed: %s -> %s\n", MONITORS[current].name,
                              stateLabel(lastShown[current]), stateLabel(state));
            lastShown[current] = state;

            drawMonitor(view, current, changed && CHANGE_RIPPLE);

            // The ripple used up some of this screen's time. Start its lap again so the
            // new status stays up for the full interval.
            if (changed && CHANGE_RIPPLE)
                lapStart = millis();
        }
    }
    else if (redraw)
    {
        if (net == NET_CONNECTING)
            showConnecting();
        else
            showError("WiFi unavailable");
    }

    animateRing();
    delay(10);
}
