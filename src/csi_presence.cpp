#include "csi_presence.h"

#ifndef CSI_LINKS
#define CSI_LINKS 1
#endif
#ifndef CSI_LINK_RX
#define CSI_LINK_RX 1
#endif

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#if CSI_LINKS
#include <esp_idf_version.h>
#include <esp_now.h>
#endif
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <ping/ping_sock.h>
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <string.h>
#if __has_include(<Update.h>)
#include <Update.h>
#define CSI_HAVE_UPDATE 1
#else
#define CSI_HAVE_UPDATE 0
#endif

// Ping period in ms. Every reply is one CSI frame, so this is the sample rate.
#ifndef CSI_PING_INTERVAL_MS
#define CSI_PING_INTERVAL_MS 40
#endif
#ifndef CSI_PUBLISH_MS
#define CSI_PUBLISH_MS 500
#endif
// Minimum CSI frames in the 1 s window for a message to count as ok (and to compute
// motion/still). 8 was tuned for a good link; weak-link boards lower it via -D CSI_MIN_N=.
#ifndef CSI_MIN_N
#define CSI_MIN_N 8
#endif
#ifndef CSI_WINDOW_MS
#define CSI_WINDOW_MS 1000
#endif
#ifndef CSI_MIN_GAP_MS
#define CSI_MIN_GAP_MS 12
#endif
#ifndef CSI_RING
#define CSI_RING 64
#endif
#ifndef CSI_STILL_N
#define CSI_STILL_N 30
#endif
// Never run when the heap is tight; restart only with 8 kB of headroom.
#ifndef CSI_MIN_FREE_HEAP
#define CSI_MIN_FREE_HEAP 32000
#endif
// ESP-NOW beacon rate. It must be an OFDM rate: DSSS (1-11 Mbps 11b) frames carry no L-LTF,
// so peers would get no CSI. Legacy OFDM 6 Mbps is the default: on 2026-12-03 no peer received
// MCS0 beacons sent by ESP32-C3 boards (Arduino 2.0.17 / IDF 4.4), while 6 Mbps beacons from
// the same boards were received with CSI. MCS0 from a classic ESP32 was received.
#ifndef CSI_LINK_RATE
#define CSI_LINK_RATE WIFI_PHY_RATE_6M
#endif
#ifndef CSI_LINK_TX_MS
#define CSI_LINK_TX_MS 100
#endif
#ifndef CSI_MAX_PEERS
#define CSI_MAX_PEERS 3
#endif
#ifndef CSI_LINK_RING
#define CSI_LINK_RING 16
#endif
#ifndef CSI_LINK_PUBLISH_MS
#define CSI_LINK_PUBLISH_MS 1000
#endif
#ifndef CSI_LINK_MIN_N
#define CSI_LINK_MIN_N 5
#endif
#ifndef CSI_RAW_RING
#define CSI_RAW_RING 128
#endif

namespace csipresence
{
namespace
{
constexpr int GROUPS = 8;
// L-LTF: bytes 38..63 are -26..-1 and bytes 2..26 are 2..26, 51 subcarriers in
// frequency order. Slots 0/1 are skipped (first_word_invalid may blank them).
constexpr int USABLE = 51;
constexpr uint32_t RETRY_MS = 5000;
#if CSI_LINKS && CSI_LINK_RX
constexpr uint32_t PEER_TIMEOUT_MS = 30000, PEER_EXPIRY_MS = 1000;
#endif
constexpr uint32_t RAW_DRAIN_MS = 200, RAW_STATUS_MS = 10000, LINK_STATUS_MS = 10000;
constexpr int RAW_BATCH = 20;
static_assert(CSI_MAX_PEERS > 0 && CSI_MAX_PEERS < 255, "raw link IDs must fit in a byte");

// m is the frame mean, gn[] the group means normalised by it.
struct Sample { uint32_t t; float m, gn[GROUPS]; int8_t rssi; };
struct StillRow { float gn[GROUPS]; }; // one row per second
template<int N> struct Ring
{
    Sample samples[N];
    int head = 0, count = 0;
    uint32_t last = 0;

    void push(const Sample &s)
    {
        samples[head] = s;
        head = (head + 1) % N;
        if (count < N) count++;
        last = s.t;
    }
};
struct StillHistory
{
    StillRow rows[CSI_STILL_N];
    int head = 0, count = 0;
    uint32_t updates = 0;
};
#if CSI_LINKS && CSI_LINK_RX
struct PeerCounts { uint8_t mac[6]; uint32_t rx, csi; };
struct Peer
{
    uint8_t mac[6];
    char node[16];
    bool used;
    uint32_t lastSeen;
    PeerCounts *counts;
    Ring<CSI_LINK_RING> ring;
    StillHistory still;
};
#endif
#if CSI_LINKS
struct __attribute__((packed)) Beacon { char magic[4]; uint8_t ver; char node[16]; uint16_t seq; };
#endif
struct __attribute__((packed)) RawRecord { uint32_t t_ms; uint8_t link; int8_t rssi; uint8_t amp[USABLE]; };
struct __attribute__((packed)) RawHeader
{
    char magic[4];
    uint8_t ver;
    char node[16];
    uint8_t nlinks;
    char names[1 + CSI_MAX_PEERS][16];
};
struct __attribute__((packed)) RawPacket { RawHeader header; RawRecord records[RAW_BATCH]; };
static_assert(sizeof(RawPacket) <= 1460, "raw CSI batch must fit in one UDP datagram");
struct RawRequest { IPAddress ip; uint16_t port = 0; uint32_t seconds = 0; };

CsiPublishFn g_publish = nullptr;
SemaphoreHandle_t g_mux = nullptr;
char g_node[24], g_topic[48], g_cmdTopic[48];
const char *g_rr = "UNKNOWN";
volatile bool g_running = false, g_paused = false, g_otaHold = false, g_enabled = true;
bool g_crash = false, g_heapOk = true, g_bssidSet = false; // crash: off for this boot
uint8_t g_bssid[6];
uint32_t g_lastTry = 0, g_lastPub = 0, g_pingTarget = 0;
esp_ping_handle_t g_ping = nullptr;
esp_timer_handle_t g_guard = nullptr;
Ring<CSI_RING> g_ring;
StillHistory g_still;
#if CSI_LINKS && CSI_LINK_RX
Peer g_peers[CSI_MAX_PEERS];
// Keep boot totals across slot reuse, with bounded storage and no callback allocation.
PeerCounts g_peerCounts[CSI_MAX_PEERS + 16];
size_t g_peerCount = 0;
uint32_t g_lastLinkPub = 0, g_lastExpiry = 0;
#endif
#if CSI_LINKS
std::atomic<bool> g_linksEnabled{true};
bool g_nowReady = false;
const uint8_t BROADCAST[6] = {255, 255, 255, 255, 255, 255};
uint16_t g_seq = 0;
std::atomic<uint32_t> g_linkTxMs{CSI_LINK_TX_MS};
uint32_t g_lastBeacon = 0, g_linkTx = 0;
#endif
uint32_t g_lastLinkStatus = 0;

RawRequest g_rawRequest;
std::atomic<bool> g_rawPending{false};
WiFiUDP g_udp;
IPAddress g_rawIp;
uint16_t g_rawPort = 0;
RawRecord *g_raw = nullptr;
int g_rawHead = 0, g_rawCount = 0;
uint32_t g_rawUntil = 0, g_rawSent = 0, g_lastDrain = 0, g_lastRawStatus = 0;
std::atomic<uint32_t> g_rawDrop{0}; // writers hold g_mux; status can read without taking it
bool g_rawStatusDirty = false;

void addRawDrop(uint32_t n)
{
    g_rawDrop.store(g_rawDrop.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}

const struct { esp_reset_reason_t r; const char *n; } RESETS[] = {
    {ESP_RST_POWERON, "POWERON"}, {ESP_RST_EXT, "EXT"}, {ESP_RST_SW, "SW"},
    {ESP_RST_PANIC, "PANIC"}, {ESP_RST_INT_WDT, "INT_WDT"}, {ESP_RST_TASK_WDT, "TASK_WDT"},
    {ESP_RST_WDT, "WDT"}, {ESP_RST_DEEPSLEEP, "DEEPSLEEP"}, {ESP_RST_BROWNOUT, "BROWNOUT"},
    {ESP_RST_SDIO, "SDIO"}};

const char *resetName(esp_reset_reason_t r)
{
    for (const auto &e : RESETS) if (e.r == r) return e.n;
    return "UNKNOWN";
}

// %.1f prints "nan" / "inf" for those, which no JSON parser takes.
float finiteOr(float v, float fallback) { return isfinite(v) ? v : fallback; }

// One subcarrier slot: buf holds [imag, real] as two int8; p is 0..USABLE-1.
void accum(const int8_t *buf, int i, int p, float *ga, uint8_t *cnt, float &sum, uint8_t *amp)
{
    const float im = buf[2 * i], re = buf[2 * i + 1], a = sqrtf(re * re + im * im);
    const int g = (p * GROUPS) / USABLE;
    ga[g] += a, cnt[g]++, sum += a;
    if (amp)
    {
        const long v = lroundf(a);
        amp[p] = (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
    }
}

bool frameSample(const wifi_csi_info_t *info, uint32_t now, Sample &s, uint8_t *amp)
{
    float sum = 0, ga[GROUPS] = {0};
    uint8_t cnt[GROUPS] = {0};
    int p = 0;
    for (int i = 38; i <= 63; i++, p++) accum(info->buf, i, p, ga, cnt, sum, amp);
    for (int i = 2; i <= 26; i++, p++) accum(info->buf, i, p, ga, cnt, sum, amp);
    const float m = sum / (float)USABLE;
    if (m < 1.0f) return false; // too weak to say anything about the channel

    s.t = now, s.m = m, s.rssi = info->rx_ctrl.rssi;
    for (int g = 0; g < GROUPS; g++)
        s.gn[g] = (ga[g] / (float)cnt[g]) / m; // cancels AGC and tx power
    return true;
}

#if CSI_LINKS && CSI_LINK_RX
int peerIndex(const uint8_t *mac)
{
    for (int i = 0; i < CSI_MAX_PEERS; i++)
        if (g_peers[i].used && memcmp(g_peers[i].mac, mac, 6) == 0) return i;
    return -1;
}

// Caller holds g_mux. Do not admit a new identity if its totals cannot be retained.
PeerCounts *peerCounts(const uint8_t *mac)
{
    for (size_t i = 0; i < g_peerCount; i++)
        if (memcmp(g_peerCounts[i].mac, mac, 6) == 0) return &g_peerCounts[i];
    if (g_peerCount == sizeof(g_peerCounts) / sizeof(g_peerCounts[0])) return nullptr;
    PeerCounts &counts = g_peerCounts[g_peerCount++];
    memcpy(counts.mac, mac, sizeof(counts.mac));
    return &counts;
}
#endif

template<int N> bool acceptFrame(Ring<N> &ring, const wifi_csi_info_t *info, uint8_t link)
{
    const uint32_t now = millis();
    if (ring.last && now - ring.last < CSI_MIN_GAP_MS) return false;
    Sample s;
    RawRecord raw;
    const bool room = g_raw && g_rawCount < CSI_RAW_RING;
    if (!frameSample(info, now, s, room ? raw.amp : nullptr)) return false;
    ring.push(s);
    if (room)
    {
        raw.t_ms = now, raw.link = link, raw.rssi = s.rssi;
        g_raw[(g_rawHead + g_rawCount) % CSI_RAW_RING] = raw;
        g_rawCount++;
    }
    else if (g_raw) addRawDrop(1);
    return true;
}

// WiFi task context: fast only, no allocation, no Serial, no MQTT, no delay.
void csiCb(void *, wifi_csi_info_t *info)
{
    if (!g_running || info == nullptr || info->buf == nullptr || info->len < 128) return;
    if (xSemaphoreTake(g_mux, 0) != pdTRUE) return;
    if (g_running && (!g_bssidSet || memcmp(info->mac, g_bssid, 6) == 0))
        acceptFrame(g_ring, info, 0);
#if CSI_LINKS && CSI_LINK_RX
    else if (g_running && g_linksEnabled.load(std::memory_order_relaxed))
    {
        const int i = peerIndex(info->mac);
        if (i >= 0 && acceptFrame(g_peers[i].ring, info, i + 1)) g_peers[i].counts->csi++;
    }
#endif
    xSemaphoreGive(g_mux);
}

#if CSI_LINKS && CSI_LINK_RX
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
void beaconCb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    const uint8_t *mac = info ? info->src_addr : nullptr;
#else
void beaconCb(const uint8_t *mac, const uint8_t *data, int len)
{
#endif
    if (!g_running || !mac || !data || len != (int)sizeof(Beacon) || memcmp(data, "RPL1", 4) != 0 || data[4] != 1)
        return;
    if (xSemaphoreTake(g_mux, 0) != pdTRUE) return;
    if (g_running && g_linksEnabled.load(std::memory_order_relaxed))
    {
        int i = peerIndex(mac);
        if (i < 0)
            for (int k = 0; k < CSI_MAX_PEERS; k++)
                if (!g_peers[k].used) { i = k; break; }
        if (i >= 0)
        {
            Peer &peer = g_peers[i];
            PeerCounts *counts = peer.used ? peer.counts : peerCounts(mac);
            if (counts)
            {
                peer.counts = counts;
                memcpy(peer.mac, mac, sizeof(peer.mac));
                memcpy(peer.node, data + 5, sizeof(peer.node));
                peer.used = true, peer.lastSeen = millis();
                counts->rx++;
            }
        }
    }
    xSemaphoreGive(g_mux);
}
#endif

#if CSI_LINKS
void initLinks()
{
    static bool tried = false;
    if (tried) return;
    tried = true;
    const uint32_t heap = ESP.getFreeHeap();
    if (heap < CSI_MIN_FREE_HEAP + 12000)
    {
        Serial.printf("[CSI] links off: low heap %u\n", (unsigned)heap);
        return;
    }
    if (esp_now_init() != ESP_OK)
    {
        Serial.printf("[CSI] ESP-NOW init failed\n");
        return;
    }
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, BROADCAST, sizeof(BROADCAST));
    peer.ifidx = WIFI_IF_STA;
    const esp_err_t added = esp_now_add_peer(&peer);
    if (added != ESP_OK && added != ESP_ERR_ESPNOW_EXIST)
    {
        Serial.printf("[CSI] ESP-NOW broadcast peer failed\n");
        return;
    }
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
    esp_now_rate_config_t rate = {};
    rate.phymode = CSI_LINK_RATE >= WIFI_PHY_RATE_MCS0_LGI ? WIFI_PHY_MODE_HT20 : WIFI_PHY_MODE_11G;
    rate.rate = CSI_LINK_RATE;
    const esp_err_t configured = esp_now_set_peer_rate_config(BROADCAST, &rate);
#else
    const esp_err_t configured = esp_wifi_config_espnow_rate(WIFI_IF_STA, CSI_LINK_RATE);
#endif
    if (configured != ESP_OK)
    {
        Serial.printf("[CSI] ESP-NOW rate config failed\n");
        return;
    }
#if CSI_LINKS && CSI_LINK_RX
    g_nowReady = esp_now_register_recv_cb(beaconCb) == ESP_OK;
    if (!g_nowReady) Serial.printf("[CSI] ESP-NOW receive callback failed\n");
#else
    g_nowReady = true;
#endif
}
#endif

// esp_timer context. ArduinoOTA blocks loop() while it writes flash, so this is
// the only place that can still stop CSI during a transfer.
void guardCb(void *)
{
#if CSI_HAVE_UPDATE
    if (!g_running || !Update.isRunning()) return;
    g_running = false;
    esp_wifi_set_csi(false);
    if (g_ping) esp_ping_stop(g_ping);
    g_otaHold = true;
#endif
}

void stopCsi(const char *why)
{
    g_running = false, esp_wifi_set_csi(false);
    if (g_ping) esp_ping_stop(g_ping);
    Serial.printf("[CSI] stopped (%s)\n", why);
}

bool startFailed(const char *msg)
{
    g_running = false;
    Serial.printf("[CSI] %s\n", msg);
    esp_wifi_set_csi(false);
    return false;
}

bool startCsi()
{
    // Frames from our AP go to the gateway ring, separately from peers.
    uint8_t *bssid = WiFi.BSSID();
    g_bssidSet = bssid != nullptr;
    if (bssid) memcpy(g_bssid, bssid, 6);

    wifi_csi_config_t cfg = {};
    cfg.lltf_en = true; // LLTF only: 51 usable subcarriers, no HT
    cfg.htltf_en = cfg.stbc_htltf2_en = cfg.ltf_merge_en = false;
    cfg.channel_filter_en = false; // keep adjacent subcarriers independent
    cfg.manu_scale = false;        // AGC scaling is fine, gn cancels it
    esp_wifi_set_csi_config(&cfg), esp_wifi_set_csi_rx_cb(csiCb, nullptr);
    if (esp_wifi_set_csi(true) != ESP_OK)
        return startFailed("esp_wifi_set_csi failed, is CONFIG_ESP_WIFI_CSI_ENABLED set?");

    // Pings make the AP answer; the replies (and any other frame the AP sends us) are the CSI frames.
    const IPAddress gw = WiFi.gatewayIP();
    const uint32_t target = (uint32_t)gw;
    if (g_ping && g_pingTarget != target) // DHCP moved us
    {
        esp_ping_stop(g_ping), esp_ping_delete_session(g_ping);
        g_ping = nullptr;
    }
    if (g_ping == nullptr)
    {
        esp_ping_config_t ping = ESP_PING_DEFAULT_CONFIG();
        ping.count = ESP_PING_COUNT_INFINITE, ping.interval_ms = CSI_PING_INTERVAL_MS;
        ping.timeout_ms = 500, ping.data_size = 8;
        ping.task_stack_size = 2560, ping.task_prio = 2;
        IP_ADDR4(&ping.target_addr, gw[0], gw[1], gw[2], gw[3]);
        esp_ping_callbacks_t cbs = {}; // no callbacks needed
        if (esp_ping_new_session(&ping, &cbs, &g_ping) != ESP_OK)
            return startFailed("ping session failed");
        g_pingTarget = target;
    }
    if (esp_ping_start(g_ping) != ESP_OK)
    {
        // A session that cannot be restarted is rebuilt on the next try.
        esp_ping_delete_session(g_ping);
        g_ping = nullptr;
        return startFailed("ping start failed");
    }

    xSemaphoreTake(g_mux, portMAX_DELAY);
    g_ring.head = g_ring.count = 0;
    g_still.head = g_still.count = g_still.updates = 0;
    xSemaphoreGive(g_mux);
    g_running = true;
#if CSI_LINKS
    initLinks();
#endif
    static bool firstStart = true;
    if (firstStart && g_running) firstStart = false, g_rawStatusDirty = true;
    return g_running;
}

struct Features
{
    int n = 0, stillN = 0, gstd[GROUPS] = {0}, gm[GROUPS] = {0};
    float mean = 0, mstd = 0, motion = 0, rssiMean = 0, rssiSd = 0, still = -1.0f;
};

// Caller holds g_mux, and takes now after locking so no sample is in the future.
template<int N> Features windowFeatures(const Ring<N> &ring, StillHistory &history,
                                       uint32_t now, int minN, uint32_t stillEvery)
{
    Features f;
    float sm = 0, sm2 = 0, sr = 0, sr2 = 0, sg[GROUPS] = {0}, sg2[GROUPS] = {0};
    int &n = f.n;
    for (int k = 0; k < ring.count; k++) // newest first, stop at the first stale
    {
        const Sample &s = ring.samples[(ring.head - 1 - k + N) % N];
        if ((int32_t)(now - s.t) > (int32_t)CSI_WINDOW_MS) break;
        n++, sm += s.m, sm2 += s.m * s.m, sr += s.rssi, sr2 += (float)s.rssi * s.rssi;
        for (int g = 0; g < GROUPS; g++) sg[g] += s.gn[g], sg2[g] += s.gn[g] * s.gn[g];
    }
    if (n >= minN && n > 0)
    {
        f.mean = sm / n, f.rssiMean = sr / n;
        const float vm = sm2 / n - f.mean * f.mean, vr = sr2 / n - f.rssiMean * f.rssiMean;
        f.mstd = f.mean > 0 ? sqrtf(vm > 0 ? vm : 0) / f.mean * 1000.0f : 0;
        f.rssiSd = sqrtf(vr > 0 ? vr : 0);
        float tot = 0;
        for (int g = 0; g < GROUPS; g++)
        {
            const float gm = sg[g] / n, v = sg2[g] / n - gm * gm;
            f.gstd[g] = (int)lroundf(sqrtf(v > 0 ? v : 0) * 1000.0f);
            f.gm[g] = (int)lroundf(gm * 1000.0f); // channel shape: what a still body changes
            tot += f.gstd[g];
        }
        f.motion = tot / GROUPS;
        // Keep the slow drift in the channel shape, normally one row per second.
        if (g_running && (++history.updates % stillEvery) == 0)
        {
            for (int g = 0; g < GROUPS; g++) history.rows[history.head].gn[g] = sg[g] / n;
            history.head = (history.head + 1) % CSI_STILL_N;
            if (history.count < CSI_STILL_N) history.count++;
        }
    }
    f.stillN = history.count;
    if (n >= minN && f.stillN >= 10)
    {
        f.still = 0;
        for (int g = 0; g < GROUPS; g++)
        {
            float m1 = 0, m2 = 0;
            for (int k = 0; k < f.stillN; k++)
                m1 += history.rows[k].gn[g], m2 += history.rows[k].gn[g] * history.rows[k].gn[g];
            m1 /= f.stillN;
            const float v = m2 / f.stillN - m1 * m1;
            f.still += sqrtf(v > 0 ? v : 0) / GROUPS * 1000.0f;
        }
    }
    return f;
}

void publish()
{
    uint32_t now = millis();
    Features f;
    if (xSemaphoreTake(g_mux, portMAX_DELAY) == pdTRUE)
    {
        now = millis();
        f = windowFeatures(g_ring, g_still, now, CSI_MIN_N, 2);
        xSemaphoreGive(g_mux);
    }

    const int ok = (g_running && f.n >= CSI_MIN_N) ? 1 : 0;
    if (!ok)
        f.mean = f.mstd = f.motion = f.rssiMean = f.rssiSd = 0, f.still = -1.0f,
        memset(f.gstd, 0, sizeof(f.gstd)), memset(f.gm, 0, sizeof(f.gm));
    char buf[448];
    int len = snprintf(buf, sizeof(buf),
                       "{\"on\":%d,\"ok\":%d,\"n\":%d,\"mean\":%.1f,\"motion\":%.1f,\"mstd\":%.1f,"
                       "\"still\":%.1f,\"still_n\":%d,\"gstd\":[",
                        g_running ? 1 : 0, ok, f.n, finiteOr(f.mean, 0), finiteOr(f.motion, 0), finiteOr(f.mstd, 0),
                        finiteOr(f.still, -1), f.stillN);
    for (int g = 0; g < GROUPS && len > 0 && len < (int)sizeof(buf); g++)
        len += snprintf(buf + len, sizeof(buf) - len, "%s%d", g ? "," : "", f.gstd[g]);
    // v2: gm = mean normalised group amplitude x1000 over the window (1000 = flat channel).
    if (len > 0 && len < (int)sizeof(buf)) len += snprintf(buf + len, sizeof(buf) - len, "],\"v\":2,\"gm\":[");
    for (int g = 0; g < GROUPS && len > 0 && len < (int)sizeof(buf); g++)
        len += snprintf(buf + len, sizeof(buf) - len, "%s%d", g ? "," : "", f.gm[g]);
    if (len < 0 || len >= (int)sizeof(buf)) return; // never publish broken JSON
    const int tail = snprintf(buf + len, sizeof(buf) - len,
             "],\"rssi\":%.1f,\"rssi_sd\":%.1f,\"heap\":%u,\"up\":%lu,\"rr\":\"%s\"}",
              finiteOr(f.rssiMean, 0), finiteOr(f.rssiSd, 0), (unsigned)ESP.getFreeHeap(),
             (unsigned long)(now / 1000), g_rr);
    if (tail < 0 || tail >= (int)sizeof(buf) - len) return; // truncated: never publish broken JSON
    g_publish(g_topic, buf, false);
}

#if CSI_LINKS && CSI_LINK_RX
void peerName(const Peer &peer, char (&name)[17])
{
    size_t n = 0;
    for (; n < sizeof(peer.node) && peer.node[n]; n++)
    {
        const char c = peer.node[n];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) break;
    }
    if (n && n < sizeof(peer.node) && !peer.node[n])
        memcpy(name, peer.node, n + 1);
    else
    {
        const char hex[] = "0123456789abcdef";
        memcpy(name, "mac-", 4);
        for (int i = 0; i < 6; i++)
            name[4 + 2 * i] = hex[peer.mac[i] >> 4], name[5 + 2 * i] = hex[peer.mac[i] & 15];
        name[16] = 0;
    }
}

void publishLinks()
{
    for (int i = 0; i < CSI_MAX_PEERS && g_running; i++)
    {
        Features f;
        char name[17] = {};
        xSemaphoreTake(g_mux, portMAX_DELAY);
        Peer &peer = g_peers[i];
        const bool used = peer.used && g_linksEnabled.load(std::memory_order_relaxed);
        if (used)
        {
            peerName(peer, name);
            f = windowFeatures(peer.ring, peer.still, millis(), CSI_LINK_MIN_N, 1);
        }
        xSemaphoreGive(g_mux);
        if (!used || !g_running) continue;

        char topic[64], buf[192];
        const int topicLen = snprintf(topic, sizeof(topic), "presence/%s/link/%s", g_node, name);
        const int len = snprintf(buf, sizeof(buf),
            "{\"ok\":%d,\"n\":%d,\"mean\":%.1f,\"motion\":%.1f,\"mstd\":%.1f,\"still\":%.1f,"
            "\"rssi\":%.1f,\"rssi_sd\":%.1f,\"v\":1}", f.n >= CSI_LINK_MIN_N ? 1 : 0, f.n,
            finiteOr(f.mean, 0), finiteOr(f.motion, 0), finiteOr(f.mstd, 0), finiteOr(f.still, -1),
            finiteOr(f.rssiMean, 0), finiteOr(f.rssiSd, 0));
        if (topicLen > 0 && topicLen < (int)sizeof(topic) && len > 0 && len < (int)sizeof(buf))
            g_publish(topic, buf, false);
    }
}
#endif

void linkStatus(bool on, bool ready, uint32_t txMs, uint32_t tx)
{
    char topic[48], buf[256];
    const int topicLen = snprintf(topic, sizeof(topic), "presence/%s/csi/link", g_node);
    int len = snprintf(buf, sizeof(buf), "{\"on\":%d,\"ready\":%d,\"tx_ms\":%lu,\"tx\":%lu,\"peers\":{",
                       on ? 1 : 0, ready ? 1 : 0, (unsigned long)txMs, (unsigned long)tx);
    if (topicLen <= 0 || topicLen >= (int)sizeof(topic) || len <= 0 || len >= (int)sizeof(buf) - 2)
        return;
#if CSI_LINKS && CSI_LINK_RX
    bool first = true;
    for (int i = 0; i < CSI_MAX_PEERS && ready; i++)
    {
        char name[17];
        uint32_t rx = 0, csi = 0;
        xSemaphoreTake(g_mux, portMAX_DELAY);
        const Peer &peer = g_peers[i];
        const bool used = peer.used;
        if (used) peerName(peer, name), rx = peer.counts->rx, csi = peer.counts->csi;
        xSemaphoreGive(g_mux);
        if (!used) continue;

        const int remaining = sizeof(buf) - len;
        const int n = snprintf(buf + len, remaining, "%s\"%s\":{\"rx\":%lu,\"csi\":%lu}",
                               first ? "" : ",", name, (unsigned long)rx, (unsigned long)csi);
        if (n <= 0 || n >= remaining - 2) continue; // reserve space for both closing braces and NUL
        len += n;
        first = false;
    }
#endif
    memcpy(buf + len, "}}", 3);
    g_publish(topic, buf, true);
}

#if CSI_LINKS && CSI_LINK_RX
// Caller holds g_mux. Remove queued records before a slot can change identity.
void expirePeers(uint32_t now)
{
    bool expired = false;
    for (Peer &peer : g_peers)
    {
        if (!peer.used || now - peer.lastSeen < PEER_TIMEOUT_MS) continue;
        peer.used = false;
        peer.ring.head = peer.ring.count = peer.ring.last = 0;
        peer.still.head = peer.still.count = peer.still.updates = 0;
        expired = true;
    }
    if (!expired) return;
    int kept = 0;
    for (int i = 0; i < g_rawCount; i++)
    {
        const RawRecord &r = g_raw[(g_rawHead + i) % CSI_RAW_RING];
        if (!r.link || g_peers[r.link - 1].used)
            g_raw[(g_rawHead + kept++) % CSI_RAW_RING] = r;
    }
    addRawDrop(g_rawCount - kept);
    g_rawCount = kept;
}
#endif

void rawStatus(uint32_t now)
{
    g_lastRawStatus = now;
    const uint32_t drop = g_rawDrop.load(std::memory_order_relaxed);
    const int32_t left = g_raw ? (int32_t)(g_rawUntil - now) : 0;
    char topic[48], buf[96];
    const int topicLen = snprintf(topic, sizeof(topic), "presence/%s/csi/raw", g_node);
    const int len = snprintf(buf, sizeof(buf), "{\"on\":%d,\"left_s\":%lu,\"sent\":%lu,\"drop\":%lu}",
                             g_raw ? 1 : 0, (unsigned long)(left > 0 ? (left + 999) / 1000 : 0),
                             (unsigned long)g_rawSent, (unsigned long)drop);
    if (topicLen > 0 && topicLen < (int)sizeof(topic) && len > 0 && len < (int)sizeof(buf))
        g_rawStatusDirty = !g_publish(topic, buf, true);
}

void stopRaw()
{
    if (!g_raw) return;
    xSemaphoreTake(g_mux, portMAX_DELAY);
    RawRecord *old = g_raw;
    g_raw = nullptr;
    addRawDrop(g_rawCount);
    g_rawHead = g_rawCount = 0;
    xSemaphoreGive(g_mux);
    free(old);
    g_udp.stop();
    g_rawStatusDirty = true;
}

void startRaw(const RawRequest &request, uint32_t now)
{
    if (ESP.getFreeHeap() < CSI_MIN_FREE_HEAP + 16000)
    {
        Serial.printf("[CSI] raw stream refused (heap)\n");
        return;
    }
    RawRecord *ring = (RawRecord *)malloc(sizeof(RawRecord) * CSI_RAW_RING);
    if (!ring)
    {
        Serial.printf("[CSI] raw stream allocation failed\n");
        return;
    }
    stopRaw();
    g_rawIp = request.ip, g_rawPort = request.port;
    g_rawUntil = now + request.seconds * 1000, g_lastDrain = now;
    xSemaphoreTake(g_mux, portMAX_DELAY);
    g_rawSent = 0;
    g_rawDrop.store(0, std::memory_order_relaxed);
    g_raw = ring;
    xSemaphoreGive(g_mux);
    g_rawStatusDirty = true;
}

void drainRaw()
{
    RawPacket packet;
    xSemaphoreTake(g_mux, portMAX_DELAY);
    int left = g_rawCount;
    xSemaphoreGive(g_mux);
    while (left > 0 && g_running)
    {
        memset(&packet.header, 0, sizeof(packet.header));
        memcpy(packet.header.magic, "RPR1", 4);
        packet.header.ver = 1;
        packet.header.nlinks = 1 + CSI_MAX_PEERS;
        memcpy(packet.header.names[0], "ap", 2);
        strncpy(packet.header.node, g_node, sizeof(packet.header.node) - 1);
        const int n = left < RAW_BATCH ? left : RAW_BATCH;
        xSemaphoreTake(g_mux, portMAX_DELAY);
#if CSI_LINKS && CSI_LINK_RX
        for (int i = 0; i < CSI_MAX_PEERS; i++)
        {
            if (!g_peers[i].used) continue;
            memcpy(packet.header.names[i + 1], g_peers[i].node, sizeof(packet.header.names[0]));
        }
#endif
        for (int i = 0; i < n; i++) packet.records[i] = g_raw[(g_rawHead + i) % CSI_RAW_RING];
        g_rawHead = (g_rawHead + n) % CSI_RAW_RING;
        g_rawCount -= n;
        xSemaphoreGive(g_mux);

        const size_t bytes = sizeof(RawHeader) + n * sizeof(RawRecord);
        if (g_running && g_udp.beginPacket(g_rawIp, g_rawPort))
        {
            if (g_udp.write((const uint8_t *)&packet, bytes) == bytes && g_udp.endPacket())
            {
                g_rawSent += n;
                left -= n;
                continue;
            }
        }
        xSemaphoreTake(g_mux, portMAX_DELAY);
        addRawDrop(n);
        xSemaphoreGive(g_mux);
        left -= n;
    }
}

void serviceLinksAndRaw()
{
    const uint32_t now = millis();
#if CSI_LINKS && CSI_LINK_RX
    if (g_nowReady && now - g_lastExpiry >= PEER_EXPIRY_MS)
    {
        g_lastExpiry = now;
        xSemaphoreTake(g_mux, portMAX_DELAY);
        expirePeers(millis());
        xSemaphoreGive(g_mux);
    }
#endif

    RawRequest request;
    const bool pending = g_rawPending.load(std::memory_order_relaxed);
    if (pending)
    {
        xSemaphoreTake(g_mux, portMAX_DELAY);
        request = g_rawRequest;
        g_rawPending.store(false, std::memory_order_relaxed);
        xSemaphoreGive(g_mux);
    }
    if (!g_running || (g_raw && (int32_t)(now - g_rawUntil) >= 0) || (pending && !request.seconds))
        stopRaw();
    if (!g_raw && g_rawStatusDirty) rawStatus(now);
    if (g_running && pending && request.seconds) startRaw(request, now);

#if CSI_LINKS
    const bool links = g_nowReady && g_running && g_linksEnabled.load(std::memory_order_relaxed);
    const uint32_t txMs = g_linkTxMs.load(std::memory_order_relaxed);
    if (links && now - g_lastBeacon >= txMs)
    {
        g_lastBeacon = now;
        Beacon b = {{'R', 'P', 'L', '1'}, 1, {}, g_seq++};
        strncpy(b.node, g_node, sizeof(b.node) - 1);
        if (esp_now_send(BROADCAST, (const uint8_t *)&b, sizeof(b)) == ESP_OK) g_linkTx++;
    }
#endif
#if CSI_LINKS && CSI_LINK_RX
    if (links && now - g_lastLinkPub >= CSI_LINK_PUBLISH_MS)
    {
        g_lastLinkPub = now;
        publishLinks();
    }
#endif
    if (now - g_lastLinkStatus >= LINK_STATUS_MS)
    {
        g_lastLinkStatus = now;
#if CSI_LINKS
        linkStatus(links, g_nowReady, txMs, g_linkTx);
#else
        linkStatus(false, false, 0, 0);
#endif
    }
    if (g_raw && g_running)
    {
        if (now - g_lastDrain >= RAW_DRAIN_MS) g_lastDrain = now, drainRaw();
        if (g_rawStatusDirty || now - g_lastRawStatus >= RAW_STATUS_MS) rawStatus(now);
    }
}

// Parse bounded unsigned decimal values without overflowing on long inputs.
bool decimal(const char *first, const char *last, uint32_t limit, uint32_t &value)
{
    value = 0;
    if (first == last) return false;
    for (; first != last; first++)
    {
        if (*first < '0' || *first > '9') return false;
        value = value * 10 + (*first - '0');
        if (value > limit) value = limit;
    }
    return true;
}

bool parseRaw(const char *cmd, RawRequest &request)
{
    int s = 0, se = 0, ip = 0, ipe = 0, p = 0, pe = 0;
    sscanf(cmd, "csi_raw%*[ \t\r\n]%n%*s%n %n%*s%n %n%*s%n", &s, &se, &ip, &ipe, &p, &pe);
    if (!pe || cmd[pe] || ipe - ip > 15) return false;
    const bool negative = cmd[s] == '-';
    if (negative || cmd[s] == '+') s++;
    uint32_t seconds, port;
    if (!decimal(cmd + s, cmd + se, 43200, seconds) ||
        !decimal(cmd + p, cmd + pe, 65536, port) || port == 0 || port > 65535) return false;
    for (int i = ip; i < ipe; i++)
        if (cmd[i] != '.' && (cmd[i] < '0' || cmd[i] > '9')) return false;
    unsigned a, b, c, d;
    int span = 0;
    if (sscanf(cmd + ip, "%3u.%3u.%3u.%3u%n", &a, &b, &c, &d, &span) != 4 ||
        span != ipe - ip || a > 255 || b > 255 || c > 255 || d > 255) return false;
    request.ip = IPAddress(a, b, c, d);
    request.port = port, request.seconds = negative || !seconds ? 1 : seconds;
    return true;
}
} // namespace

void setup(const char *node, CsiPublishFn publish)
{
    g_publish = publish;
    snprintf(g_node, sizeof(g_node), "%s", node ? node : "node");
    snprintf(g_topic, sizeof(g_topic), "presence/%s/csi", g_node);
    snprintf(g_cmdTopic, sizeof(g_cmdTopic), "presence/%s/cmd", g_node);
    if (g_mux == nullptr) g_mux = xSemaphoreCreateMutex();

    const esp_reset_reason_t why = esp_reset_reason();
    g_rr = resetName(why);
    // Never let CSI put the board in a boot loop: after a panic or watchdog
    // reset the module stays off until the next clean boot.
    g_crash = why == ESP_RST_PANIC || why == ESP_RST_TASK_WDT || why == ESP_RST_INT_WDT || why == ESP_RST_WDT;
    if (g_crash) Serial.printf("[CSI] previous reset was a crash, disabled this boot\n");
    if (g_guard == nullptr)
    {
        esp_timer_create_args_t args = {};
        args.callback = guardCb, args.name = "csi_guard";
        if (esp_timer_create(&args, &g_guard) == ESP_OK)
            esp_timer_start_periodic(g_guard, 250 * 1000);
    }
    Serial.printf("[CSI] node %s, reset %s, %s\n", g_node, g_rr, g_crash ? "disabled" : "armed");
}

void loop()
{
    if (g_publish == nullptr || g_mux == nullptr) return;
    const uint32_t now = millis();
    if (!g_running) stopRaw(); // includes the timer's OTA stop, before a possible restart

#if CSI_HAVE_UPDATE
    if (g_otaHold && !Update.isRunning()) g_otaHold = false, Serial.printf("[CSI] OTA finished\n");
#endif

    // Stop below CSI_MIN_FREE_HEAP, restart only above it plus 8 kB: no flap.
    const uint32_t heap = ESP.getFreeHeap();
    if (heap < CSI_MIN_FREE_HEAP) g_heapOk = false;
    else if (heap > CSI_MIN_FREE_HEAP + 8000) g_heapOk = true;

    const IPAddress gw = WiFi.gatewayIP();
    const bool linked = WiFi.status() == WL_CONNECTED;
    const bool desired = !g_crash && g_enabled && !g_paused && !g_otaHold && linked &&
                         (uint32_t)gw != 0 && g_heapOk;
    if (desired && !g_running)
    {
        if (g_lastTry == 0 || now - g_lastTry >= RETRY_MS)
            g_lastTry = now, startCsi() &&
                Serial.printf("[CSI] running, %d subcarriers, ping %d ms\n", USABLE, CSI_PING_INTERVAL_MS);
    }
    else if (!desired && g_running)
        stopCsi(g_crash ? "crash" : g_otaHold ? "ota" : !g_enabled ? "off" : g_paused ? "paused"
                : !linked ? "wifi" : (uint32_t)gw == 0 ? "gateway" : "heap");
    else if (g_running && (uint32_t)gw != g_pingTarget)
        stopCsi("gateway");

    // While stopped a slow status keeps Home Assistant aware of the state.
    if (now - g_lastPub >= (uint32_t)(g_running ? CSI_PUBLISH_MS : 10000))
    {
        g_lastPub = now;
        publish();
    }
    serviceLinksAndRaw();
}

void subscribe(void (*sub)(const char *topic))
{
    if (sub && g_cmdTopic[0]) sub(g_cmdTopic);
}

bool onMessage(const char *topic, const uint8_t *payload, unsigned int length)
{
    if (topic == nullptr || g_cmdTopic[0] == 0 || strcmp(topic, g_cmdTopic) != 0) return false;
    String cmd;
    for (unsigned int i = 0; i < length; i++) cmd += (char)payload[i];
    cmd.trim();
    cmd.toLowerCase();
    // A BLE module shares this topic but ignores non-lightbar payloads, so
    // "csi_" payloads are ours even when malformed.
    if (!cmd.startsWith("csi_")) return false;
    if (cmd == "csi_on") g_enabled = true;
    else if (cmd == "csi_off") g_enabled = false;
#if CSI_LINKS
    else if ((cmd == "csi_link_on" || cmd == "csi_link_off") && g_mux)
    {
        xSemaphoreTake(g_mux, portMAX_DELAY);
        g_linksEnabled.store(cmd == "csi_link_on", std::memory_order_relaxed);
        xSemaphoreGive(g_mux);
    }
#endif
    else if (cmd.startsWith("csi_link_tx"))
    {
#if CSI_LINKS
        int first = 0, last = 0;
        const char *text = cmd.c_str();
        sscanf(text, "csi_link_tx%*[ \t\r\n]%n%*s%n", &first, &last);
        if (!last || text[last]) return true;
        const bool negative = text[first] == '-';
        if (negative || text[first] == '+') first++;
        uint32_t ms;
        if (decimal(text + first, text + last, 1000, ms))
            g_linkTxMs.store(negative || ms < 20 ? 20 : ms, std::memory_order_relaxed);
#else
        Serial.printf("[CSI] links disabled\n");
#endif
    }
    else if (cmd.startsWith("csi_raw") && g_mux)
    {
        RawRequest request;
        if (cmd != "csi_raw_off" && !parseRaw(cmd.c_str(), request)) return true;
        xSemaphoreTake(g_mux, portMAX_DELAY);
        g_rawRequest = request;
        g_rawPending.store(true, std::memory_order_relaxed);
        xSemaphoreGive(g_mux);
    }
    return true;
}

void setPaused(bool p) { g_paused = p; }

bool running() { return g_running; }
} // namespace csipresence
