#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#define LGFX_USE_V1
#include <LovyanGFX.hpp>

// Include local secrets
#include "secrets.h"

// ============================================================
// WiFi & API
// ============================================================
const char* WIFI_SSID = SECRET_WIFI_SSID;
const char* WIFI_PASSWORD = SECRET_WIFI_PASSWORD;

const char* GITHUB_STATUS_URL = "https://www.githubstatus.com/api/v2/status.json";
const unsigned long CHECK_INTERVAL = 60000; // 60 seconds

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
// Colors
// ============================================================
#define COLOR_HEALTHY  display.color565(0, 190, 70)
#define COLOR_WARNING  display.color565(235, 180, 0)
#define COLOR_DOWN     display.color565(210, 30, 30)
#define COLOR_WHITE    display.color565(255, 255, 255)
#define COLOR_BLACK    display.color565(0, 0, 0)

// ============================================================
// Display helpers
// ============================================================
void centerText(const char* text, int y, int textSize)
{
    display.setTextSize(textSize);
    display.setTextColor(COLOR_WHITE);

    int16_t x = (240 - display.textWidth(text)) / 2;
    display.setCursor(x, y);
    display.print(text);
}

void showStatus(const char* status, uint16_t backgroundColor, const char* description)
{
    display.fillScreen(backgroundColor);

    display.setTextDatum(middle_center);
    display.setTextColor(COLOR_WHITE);

    display.setTextSize(4);
    display.drawString(status, 120, 115);

    display.setTextSize(1);
    display.drawString(description, 120, 155);

    display.setTextDatum(top_left);

    display.setTextSize(1);
    display.setTextColor(COLOR_WHITE);
    display.drawString("GITHUB STATUS", 82, 190);
}

void showConnecting()
{
    display.fillScreen(COLOR_BLACK);
    display.setTextDatum(middle_center);
    display.setTextColor(COLOR_WHITE);

    display.setTextSize(2);
    display.drawString("CONNECTING", 120, 110);

    display.setTextSize(1);
    display.drawString("WiFi", 120, 140);

    display.setTextDatum(top_left);
}

void showError(const char* message)
{
    display.fillScreen(COLOR_WARNING);
    display.setTextDatum(middle_center);
    display.setTextColor(COLOR_WHITE);

    display.setTextSize(3);
    display.drawString("WARNING", 120, 105);

    display.setTextSize(1);
    display.drawString(message, 120, 140);

    display.setTextDatum(top_left);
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

    showConnecting();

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
// GitHub Status API
// ============================================================
void checkGitHubStatus()
{
    if (!connectWiFi())
    {
        showError("WiFi unavailable");
        return;
    }

    WiFiClientSecure client;

    // Load the Root CA certificate for GitHub validation
    client.setCACert(GITHUB_ROOT_CA);

    HTTPClient http;

    Serial.println("Checking GitHub status via secure SSL...");
    WiFi.onEvent(onWiFiEvent);
    http.begin(client, GITHUB_STATUS_URL);
    http.setTimeout(10000);

    int httpCode = http.GET();

    Serial.print("HTTP response: ");
    Serial.println(httpCode);

    if (httpCode != HTTP_CODE_OK)
    {
        Serial.println("GitHub status request failed.");
        showError("GitHub API error");
        http.end();
        return;
    }

    String payload = http.getString();
    http.end();

    Serial.println(payload);

    // Dynamic JSON Buffer
    JsonDocument doc;
    DeserializationError error = deserializeJson(doc, payload);

    if (error)
    {
        Serial.print("JSON error: ");
        Serial.println(error.c_str());
        showError("Invalid API response");
        return;
    }

    const char* indicator = doc["status"]["indicator"];
    const char* description = doc["status"]["description"];

    if (indicator == nullptr)
    {
        showError("No status returned");
        return;
    }

    Serial.print("Indicator: ");
    Serial.println(indicator);

    Serial.print("Description: ");
    if (description)
        Serial.println(description);
    else
        Serial.println("Unknown");

    // UI State Rendering
    if (strcmp(indicator, "none") == 0)
    {
        showStatus(
            "HEALTHY",
            COLOR_HEALTHY,
            description ? description : "All Systems Operational"
        );
    }
    else if (strcmp(indicator, "minor") == 0)
    {
        showStatus(
            "WARNING",
            COLOR_WARNING,
            description ? description : "Degraded Service"
        );
    }
    else if (strcmp(indicator, "major") == 0 || strcmp(indicator, "critical") == 0)
    {
        showStatus(
            "DOWN",
            COLOR_DOWN,
            description ? description : "Major Service Outage"
        );
    }
    else
    {
        showError("Unknown GitHub status");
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
    Serial.println(" GitHub Status Monitor");
    Serial.println("==============================");

    display.init();
    display.setRotation(0);
    display.fillScreen(COLOR_BLACK);

    checkGitHubStatus();
}

// ============================================================
// Main loop
// ============================================================
void loop()
{
    static unsigned long lastCheck = 0;

    if (millis() - lastCheck >= CHECK_INTERVAL)
    {
        lastCheck = millis();
        checkGitHubStatus();
    }

    delay(100);
}