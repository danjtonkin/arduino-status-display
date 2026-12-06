// Monitor definitions: the types and presets used to describe a service in config.h.
// You normally don't need to edit this file. Add your services in config.h instead.

#ifndef MONITOR_H
#define MONITOR_H

#include <Arduino.h>

// How a monitor decides whether its service is up.
enum MonitorType : uint8_t
{
    MONITOR_JSON,   // GET a URL, read one field from the JSON body, map its value to a state
    MONITOR_FEED,   // GET an RSS feed of active incidents; any item in it means trouble
    MONITOR_HTTP,   // GET a URL, judge by the HTTP status code (and optionally response time)
    MONITOR_TCP     // open a TCP connection to host:port
};

enum ServiceState : uint8_t
{
    STATE_PENDING,      // not checked yet
    STATE_HEALTHY,
    STATE_WARNING,
    STATE_DOWN,
    STATE_MAINTENANCE,
    STATE_UNKNOWN       // the check itself failed, so the service's state isn't known
};

// Describes how to read a status out of a JSON document.
// Paths are dot-separated object keys ("status.indicator"); array indexes aren't supported.
// Value lists are comma-separated with no spaces and match case-insensitively. Numbers and
// booleans are compared as text ("100", "true"). A value in none of the lists is STATE_UNKNOWN.
struct JsonRule
{
    const char* statusPath;
    const char* healthy;
    const char* warning;
    const char* down;
    const char* maintenance;
    const char* descriptionPath;    // optional text shown under the status, or nullptr
    bool unreachableIsDown;         // true: a failed request means DOWN (your own service)
                                    // false: it means UNKNOWN (a third-party status page)

    // Optional, for documents that list many components in an array. The monitor's
    // `component` is looked up in the array at `listPath` by comparing each element's
    // `matchKey`, and statusPath/descriptionPath are then read from that element.
    const char* listPath;
    const char* matchKey;
};

struct Monitor
{
    const char* name;       // shown on the display; 16 characters or fewer gets the larger font
    MonitorType type;
    const char* target;     // URL (JSON, HTTP) or hostname/IP (TCP)
    const char* rootCa;     // PEM root CA for https:// targets; nullptr for http:// and TCP
    const JsonRule* rule;   // JSON monitors only
    const char* component;  // JSON monitors whose rule has a listPath: which element to read
    uint16_t port;          // TCP monitors only
    uint16_t expectCode;    // HTTP monitors: required status code, or 0 for any 2xx/3xx
    uint16_t slowMs;        // HTTP monitors: slower than this is WARNING, or 0 to disable
};

// Runtime result of the most recent check of one monitor.
struct MonitorStatus
{
    ServiceState state;
    char description[37];   // what fits on one line of the round display
    unsigned long lastCheck;
};

// ============================================================
// JSON rules for common status providers
// ============================================================

// Atlassian Statuspage, and providers that mirror its API (incident.io):
// <page>/api/v2/status.json. Used by GitHub, Cloudflare, OpenAI, Claude, Discord and many more.
const JsonRule RULE_STATUSPAGE = {
    "status.indicator", "none", "minor", "major,critical", "maintenance",
    "status.description", false
};

// One component of a Statuspage-format page: <page>/api/v2/components.json
// If several components share a name, the first one in the document is used.
const JsonRule RULE_STATUSPAGE_COMPONENT = {
    "status", "operational", "degraded_performance,partial_outage", "major_outage",
    "under_maintenance", nullptr, false,
    "components", "name"
};

// Instatus: <page>/summary.json. HASISSUES doesn't say how severe, so it maps to WARNING.
const JsonRule RULE_INSTATUS = {
    "page.status", "UP", "HASISSUES", "", "UNDERMAINTENANCE",
    nullptr, false
};

// Better Stack status pages: <page>/index.json
const JsonRule RULE_BETTERSTACK = {
    "data.attributes.aggregate_state", "operational", "degraded", "downtime", "maintenance",
    nullptr, false
};

// Status.io: https://api.status.io/1.0/status/<page id>
const JsonRule RULE_STATUSIO = {
    "result.status_overall.status_code", "100", "300,400", "500,600", "200",
    "result.status_overall.status", false
};

// Slack: https://slack-status.com/api/v2.0.0/current
const JsonRule RULE_SLACK = {
    "status", "ok", "active", "", "",
    nullptr, false
};

// Health endpoints on a service you run: a top-level "status" field. Covers Spring Boot
// Actuator (UP/DOWN/OUT_OF_SERVICE), the health+json draft (pass/warn/fail), ASP.NET
// health checks (Healthy/Degraded/Unhealthy) and the usual home-grown ok/error.
const JsonRule RULE_HEALTH = {
    "status", "UP,pass,ok,healthy", "warn,degraded,UNKNOWN",
    "DOWN,fail,error,unhealthy,OUT_OF_SERVICE", "",
    nullptr, true
};

// ============================================================
// Helpers for building the MONITORS list in config.h
// ============================================================

// Any JSON endpoint, read with one of the rules above or one you define yourself.
inline Monitor jsonMonitor(const char* name, const char* url, const char* rootCa,
                           const JsonRule& rule)
{
    return { name, MONITOR_JSON, url, rootCa, &rule, nullptr, 0, 0, 0 };
}

// One named component of a Statuspage-format page, for when the page covers more than
// you care about. `url` is the full .../api/v2/components.json URL and `component` is
// the component's name exactly as the status page shows it.
inline Monitor statusPageComponent(const char* name, const char* url, const char* rootCa,
                                   const char* component)
{
    return { name, MONITOR_JSON, url, rootCa, &RULE_STATUSPAGE_COMPONENT, component, 0, 0, 0 };
}

// An RSS feed that lists only current incidents, such as Azure's. HEALTHY while the
// feed has no items; WARNING, with the newest item's title, when it has any.
// Not for feeds that keep resolved incidents (most "incident history" feeds do).
inline Monitor feedMonitor(const char* name, const char* url, const char* rootCa)
{
    return { name, MONITOR_FEED, url, rootCa, nullptr, nullptr, 0, 0, 0 };
}

// An Atlassian Statuspage-format page. `url` is the full .../api/v2/status.json URL.
inline Monitor statusPage(const char* name, const char* url, const char* rootCa)
{
    return jsonMonitor(name, url, rootCa, RULE_STATUSPAGE);
}

// A plain reachability check: HEALTHY if the URL answers with a 2xx/3xx (or exactly
// `expectCode` if given), DOWN otherwise. If `slowMs` is set, slower answers are WARNING.
// The time includes the TLS handshake, which takes a second or two on an ESP32-C3.
inline Monitor httpMonitor(const char* name, const char* url, const char* rootCa,
                           uint16_t expectCode = 0, uint16_t slowMs = 0)
{
    return { name, MONITOR_HTTP, url, rootCa, nullptr, nullptr, 0, expectCode, slowMs };
}

// A TCP port check for things that don't speak HTTP (databases, MQTT, SSH...).
inline Monitor tcpMonitor(const char* name, const char* host, uint16_t port)
{
    return { name, MONITOR_TCP, host, nullptr, nullptr, nullptr, port, 0, 0 };
}

#endif
