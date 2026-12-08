// web_ws.h - the WebSocket hub at /ws (docs/web-api.md, "WebSocket") and the state providers.
//
// A client subscribes to topics (state, log, job, toast, rfid). The hub task (core 1, priority 2)
// polls the state providers every 250 ms and sends only those whose JSON changed; it forwards
// new log-ring lines every 100 ms in frames of at most 8 KB. Console commands sent over the
// socket run in a web worker. A client may also `watch` providers that have a faster rate for
// whoever is looking: only that client then gets them that often. Every frame is sent by the
// server task (httpd_queue_work), never
// from the hub or a worker directly. The server pings every 20 s and closes a client silent for
// 60 s. At most MAX_CLIENTS; another is closed with code 1013 ("try again later").
#pragma once
#include <ArduinoJson.h>
#include "JsonAlloc.h"
#include <esp_http_server.h>
#include <stdint.h>

#include <functional>
#include <string>

namespace state {

// Fills `out` with the provider's current state. Runs in the hub task (and for GET /api/state
// in the server task): quick, no I/O, no printing, and no side effects: it runs only while a
// client subscribes to state.
using Provider = std::function<void(JsonObject out)>;

// Registers a provider: its state is sent to subscribers whenever it changes (checked every
// periodMs, at least 250). New features get live data on the web page this way, with no hub
// changes. watchedMs (0: none; at least 50): the rate for clients that watch this provider
// (WebSocket {"t":"watch","names":[...]}), for a live meter. At most 32 providers can be watched.
void provide(const char *name, Provider fn, uint32_t periodMs = 250, uint32_t watchedMs = 0);

// Every provider's current state, as {"<name>": {...}, ...}.
void snapshot(JsonObject out);

}  // namespace state

namespace webws {

constexpr int MAX_CLIENTS = 4;

// Registers /ws on the server (before the catch-all routes) and starts the hub task.
void begin(httpd_handle_t server);

// Sends to every client subscribed to the topic: {"t":"toast","level":level,"text":text}.
void toast(const char *level, const std::string &text);
// A raw message (a complete JSON object) for subscribers of `topic`.
void broadcast(const char *topic, const std::string &json);

// From the server's close callback: the socket is closing.
void closed(int fd);
int clients();

}  // namespace webws
