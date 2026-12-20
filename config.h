// What to monitor and how often. This is the file to edit to add services.
// WiFi credentials and root CA certificates live in secrets.h.

#ifndef CONFIG_H
#define CONFIG_H

#include "monitor.h"

// How often each service is re-checked.
const unsigned long CHECK_INTERVAL = 60000;     // 60 seconds

// How long each service stays on screen before the display moves to the next one.
// Ignored when there is only one monitor.
const unsigned long ROTATE_INTERVAL = 10000;    // 10 seconds

// The activity ring: a comet that circles the rim once per ROTATE_INTERVAL and reaches
// 12 o'clock as the display moves to the next service. It also shows the device is
// still running. Set to false to turn it off.
const bool ACTIVITY_RING = true;

// The change ripple: when a service's status is different from the one its screen showed
// last time (including its first result after boot), the new color ripples out from the
// center of the screen to catch the eye. Set to false to turn it off.
const bool CHANGE_RIPPLE = true;

// The services to monitor, in display order. At least one is required.
// Every https:// target needs the root CA of its certificate chain (see the README).
const Monitor MONITORS[] = {
    statusPage("GitHub", "https://www.githubstatus.com/api/v2/status.json", GITHUB_ROOT_CA),

    statusPage("Cloudflare", "https://www.cloudflarestatus.com/api/v2/status.json", CLOUDFLARE_ROOT_CA),

    // HashiCorp's page covers all their products, so this reads just the "HCP Terraform"
    // component (Terraform Cloud's current name).
    statusPageComponent("Terraform Cloud", "https://status.hashicorp.com/api/v2/components.json",
                        HASHICORP_ROOT_CA, "HCP Terraform"),

    // Azure has no status API, only an RSS feed that is empty unless there is an incident.
    feedMonitor("Azure", "https://azure.status.microsoft/en-us/status/feed/", AZURE_ROOT_CA),

    // More examples. Define each *_ROOT_CA in secrets.h first.
    //
    // Other Statuspage-format pages, whole-page or one component:
    // statusPage("Claude", "https://status.claude.com/api/v2/status.json", CLAUDE_ROOT_CA),
    //
    // Other status providers (rules are in monitor.h):
    // jsonMonitor("Slack", "https://slack-status.com/api/v2.0.0/current", SLACK_ROOT_CA, RULE_SLACK),
    //
    // A health endpoint on your own service:
    // jsonMonitor("My API", "http://192.168.1.20:8080/actuator/health", nullptr, RULE_HEALTH),
    //
    // Is this URL answering? Optionally require a status code, and warn when slower than N ms:
    // httpMonitor("Home Assistant", "http://192.168.1.10:8123/", nullptr),
    // httpMonitor("My Site", "https://example.com/", EXAMPLE_ROOT_CA, 200, 4000),
    //
    // Is this TCP port open?
    // tcpMonitor("Postgres", "192.168.1.30", 5432),
};

#endif
