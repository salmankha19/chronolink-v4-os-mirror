#include "svc_http.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "cJSON.h"
#include "svc_config.h"
#include "svc_network.h"
#include "svc_prayer_engine_service.h"
#include "svc_timetable.h"
#include "svc_time.h"   /* /debug/ntp hooks + preset TZ application (R4 #132) */
/* Night-lamp setters for POST /api/config. Same-layer dependency on purpose:
 * svc_http is the HTTP facade over the services, and going through
 * svc_led_set_*() (rather than writing svc_config directly) is what makes a
 * web write and a panel tap take the same path -- the setters persist via
 * svc_config and wake the automation task. The one exception is the manual
 * window, which has no svc_led setter because svc_led only reads it. */
#include "svc_led.h"
/* LCD backlight level for POST /api/config. Same-layer dependency on purpose,
 * and the same path as the lamp: svc_backlight_set_percent() writes the LEDC
 * duty AND persists `backlight_percent`, so a web save dims the panel inside
 * the request and a reboot comes back to the same level.
 * svc_backlight_set_auto() does the same for the AUTO (room-light) switch: it
 * persists `auto_brightness` and wakes the service's task, so turning auto on or
 * off applies without a reboot and without waiting for a poll. */
#include "svc_backlight.h"
#include "esp_system.h"
#include "esp_random.h"
#include "nvs.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"  /* heap_caps_get_free_size() / heap_caps_get_largest_free_block():
                               the two `html start` / `html end` lines in get_html_handler()
                               and the /debug/bw start line -- test-hook builds only
                               (HTTP_TRACE_ENABLED, below) */
#include "esp_timer.h"     /* esp_timer_get_time(): the microsecond clock behind the
                              `req ... build_us/send_us` trace lines -- test-hook builds
                              only (HTTP_TRACE_ENABLED, below). The RTOS tick is 100 Hz
                              (10 ms), far too coarse to split a handler's own work from
                              the socket write it hands the body to. */

/* Compile-time gate: POST /api/ota must not ship without rollback
 * enabled. CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y (PR 4.6) makes a
 * failed OTA image revert automatically. Without it, a bad image that
 * crashes before app_main marks it valid would brick the device. */
#ifndef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "POST /api/ota requires CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y."
#endif

/* OTA shared secret. Required in the X-OTA-Token header on POST /api/ota.
 * Compile-time; changing it requires a rebuild. Prevents drive-by flashing
 * from the provisioning AP (ChronoLink-<MAC4>).
 * Override via -DOTA_SHARED_TOKEN=... in build_flags or edit the default
 * below. */
#ifndef OTA_SHARED_TOKEN
#define OTA_SHARED_TOKEN "change-me-before-flashing"
#endif

#define OTA_CHUNK_SIZE 4096

/* Streaming read timeouts. Each `httpd_req_recv` blocks for the server's
   configured recv timeout (default 5 s) before returning
   HTTPD_SOCK_ERR_TIMEOUT. Fail after N consecutive timeouts. Chosen so a
   transient 5 s stall is tolerated but a dead client is not. */
#define UPLOAD_MAX_CONSECUTIVE_TIMEOUTS  2   /* ~10 s at 5 s per recv */
#define OTA_MAX_CONSECUTIVE_TIMEOUTS     6   /* ~30 s at 5 s per recv */

extern const unsigned char index_html[];
extern const size_t index_html_len;
/* Gzip form of the same page, generated at build time by tools/gzip_index.py
 * (see components/svc_http/CMakeLists.txt); the two ETags differ by a "-gz"
 * suffix so a cached compressed copy never validates against the raw one. */
extern const unsigned char index_html_gz[];
extern const size_t index_html_gz_len;
extern const char index_html_etag[];
extern const char index_html_gz_etag[];
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>   /* fsync(), fileno() for the timetable upload */
#include <errno.h>        /* errno in the TCP_NODELAY warning (httpd_sock_nodelay) */
#include "lwip/sockets.h" /* setsockopt()/TCP_NODELAY: httpd_sock_nodelay(), Phase E */

static const char *TAG = "svc_http";
static httpd_handle_t s_server = NULL;

/* -------------------------------------------------------------------------
 * Bulk-throughput diagnostics gate (branch fix/http-bulk-throughput-diag)
 *
 * The `req <uri>: ...` trace line, the two `html start` / `html end` heap
 * lines and the /debug/bw probe are bench instruments, not production
 * behaviour: Phase E (2026-12-27) closed the stall they were built to find
 * (see docs/STATUS.md, "Baseline measured" / "Phase E result"). They are compiled
 * only into the test-hook builds -- the same gate the /debug/ routes use,
 * i.e. CONFIG_CHRONOLINK_TEST_HOOKS (the single_mcu_rig_test env) or a
 * -DCHRONOLINK_TEST_HOOKS=1 build flag -- so the production image
 * (single_mcu, single_mcu_rig) prints no INFO line per served request at
 * LOG_DEFAULT_LEVEL=INFO and carries neither format string. CI greps the V4
 * ELF for `build_us=` and `largest_dma=` to prove it.
 *
 * Every esp_timer_get_time() / heap_caps_* / req_trace() call below sits in an
 * `#if HTTP_TRACE_ENABLED` block, timestamp variables included, so the
 * production build has no unused-variable warning and no dead read.
 * ------------------------------------------------------------------------- */
#if defined(CONFIG_CHRONOLINK_TEST_HOOKS) || defined(CHRONOLINK_TEST_HOOKS)
#define HTTP_TRACE_ENABLED 1
#else
#define HTTP_TRACE_ENABLED 0
#endif

/* -------------------------------------------------------------------------
 * Bulk-throughput request trace (branch fix/http-bulk-throughput-diag)
 *
 * One INFO line per served request, naming the socket, how many client
 * sockets the single httpd task has open, the live WiFi mode, and the three
 * microsecond phases of the request:
 *
 *   req <uri>: fd=<n> cli=<n> mode=<AP|STA|-> bytes=<n> \
 *              build_us=<n> send_us=<n> us=<n> err=<name>
 *
 *   fd        httpd_req_to_sockfd(req) -- which session the task is on
 *   cli       open client sockets (httpd_get_client_list). More than one
 *             while a request is in flight means the single httpd task is
 *             head-of-line blocked behind another connection, which is
 *             hypothesis H1 of the stall report
 *   mode      svc_network_is_ap_mode() / svc_network_is_connected(): AP, STA,
 *             or `-` when neither (the request arrived before the link
 *             settled). Both are cached flags, so reading them is free
 *   bytes     body bytes handed to the socket layer (0: headers-only)
 *   build_us  handler entry -> the instant before the send: the JSON build,
 *             the NVS read, the heap reads -- everything that is NOT transport
 *   send_us   the httpd_resp_send() / send_json() call itself: the whole
 *             socket write, including every retry inside httpd_send_all()
 *   us        handler entry -> after the send (build + send)
 *   err       the send's esp_err_t, esp_err_to_name()
 *
 * The split is what makes the line worth reading: a large build_us with a
 * small send_us is server CPU, a small build_us with a large send_us is the
 * transport, and cli > 1 says whether the task even had the wire to itself.
 *
 * Read-only: nothing here allocates, blocks or alters a response, and the
 * send path, timeouts and socket config are untouched.
 *
 * GATED: everything from here to the `#endif` after req_trace() is compiled
 * only when HTTP_TRACE_ENABLED is 1 (CHRONOLINK_TEST_HOOKS, above). The
 * production image therefore prints no per-request INFO line at
 * LOG_DEFAULT_LEVEL=INFO. To re-instrument a build, use the
 * single_mcu_rig_test env or add -DCHRONOLINK_TEST_HOOKS=1.
 * ------------------------------------------------------------------------- */

#if HTTP_TRACE_ENABLED

/* httpd_get_client_list() requires an array at least as large as
   config.max_open_sockets (13, set in svc_http_start()); 16 leaves room. */
#define REQ_TRACE_CLIENT_MAX 16

/* Client sockets the httpd task currently holds, or 0 when the list cannot be
   read (server not up). Does not block: the framework just walks its own
   session table, and this runs on the httpd task that owns it. */
static unsigned req_trace_open_clients(void)
{
    if (!s_server) return 0;
    int fds[REQ_TRACE_CLIENT_MAX];
    size_t n = sizeof(fds) / sizeof(fds[0]);
    if (httpd_get_client_list(s_server, &n, fds) != ESP_OK) return 0;
    return (unsigned)n;
}

static const char *req_trace_mode(void)
{
    if (svc_network_is_ap_mode()) return "AP";
    if (svc_network_is_connected()) return "STA";
    return "-";
}

/* t_entry_us / t_send_us are esp_timer_get_time() readings: the handler's
   first statement, and the instant just before its send. `bytes` is the body
   length handed to the socket layer. */
static void req_trace(const char *uri, httpd_req_t *req,
                      int64_t t_entry_us, int64_t t_send_us,
                      size_t bytes, esp_err_t err)
{
    int64_t now_us = esp_timer_get_time();
    ESP_LOGI(TAG,
             "req %.64s: fd=%d cli=%u mode=%s bytes=%u build_us=%lld send_us=%lld us=%lld err=%s",
             uri,
             req ? httpd_req_to_sockfd(req) : -1,
             req_trace_open_clients(),
             req_trace_mode(),
             (unsigned)bytes,
             (long long)(t_send_us - t_entry_us),
             (long long)(now_us - t_send_us),
             (long long)(now_us - t_entry_us),
             esp_err_to_name(err));
}

#endif /* HTTP_TRACE_ENABLED */

/* -------------------------------------------------------------------------
 * CSRF defence for state-changing endpoints.
 *
 * A browser page on the same WiFi can issue cross-origin POSTs to the
 * device: the same-origin policy does not block <form> submissions or
 * simple fetch() calls without a custom header. Requiring a custom header
 * forces a CORS preflight for any cross-origin request; the device never
 * approves a preflight, so the browser drops the request before it reaches
 * us. Requests that carry the header must also prove knowledge of the
 * device token, which is stored in NVS, printed once to serial at first
 * boot, and pasted into the web UI by the installer.
 *
 * The token protects against CSRF, not against an attacker with physical
 * access to the device or serial console. That threat model is out of
 * scope.
 *
 * Provisioning carve-out (CR #4): while the provisioning AP is up, all the
 * commissioning endpoints are accepted without the token
 * (provisioning_exempt()): /api/wifi, /api/config, /api/timetable and
 * /api/reboot. That AP is SSID "ChronoLink-<MAC4>", WPA2-PSK with a per-entry
 * random passphrase drawn on the device and shown only on its panel, so
 * joining it is proof of physical possession -- and it is isolated from the
 * internet, so the only reachable targets are this device's own endpoints.
 * The exempt requests still need a Content-Type of exactly
 * "application/json", which a <form> cannot produce, so the CSRF property
 * above holds: a cross-origin request needs a non-simple content type, i.e. a
 * CORS preflight this server never approves. Destructive paths (/api/ota,
 * /api/factory-reset, /api/config/preset, /api/timetable/regenerate) and
 * everything else still need the token.
 * ------------------------------------------------------------------------- */

#define NVS_NAMESPACE_SVC_HTTP  "svc_http"
#define NVS_KEY_API_TOKEN       "api_token"
/* 16 hex chars = 64-bit security. Adequate for local network admin
 * operations, typeable in debug mode.
 *
 * This length is load-bearing in four places; change them together:
 *   1. the NVS length check in load_or_generate_api_token() below,
 *   2. the raw-byte pool and the terminator index in the generator,
 *   3. the header length check in require_auth(),
 *   4. the JS validation in components/svc_http/www/index.html, after which
 *      src/index_html.c must be regenerated with scripts/embed_html.py.
 * A stored token of any other length (for example the 64-char token an older
 * image wrote) is treated as absent and replaced by a fresh one at boot, so a
 * change here is self-healing on upgrade -- but the installer must re-paste
 * the newly printed value once. */
#define API_TOKEN_HEX_LEN       16
#define AUTH_HEADER             "X-Chronolink-Auth"
_Static_assert((API_TOKEN_HEX_LEN % 2) == 0,
               "API token length must be even: the generator emits one hex "
               "char per nibble");
#define AUTH_SCHEME             "Bearer "

static char s_api_token[API_TOKEN_HEX_LEN + 1];

static esp_err_t load_or_generate_api_token(void)
{
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(NVS_NAMESPACE_SVC_HTTP, NVS_READWRITE, &h);
    bool nvs_open_failed = (err != ESP_OK);
    if (nvs_open_failed) {
        ESP_LOGE(TAG, "nvs_open('%s') failed: %s -- generating ephemeral token",
                 NVS_NAMESPACE_SVC_HTTP, esp_err_to_name(err));
    } else {
        size_t len = sizeof(s_api_token);
        esp_err_t rd_err = nvs_get_str(h, NVS_KEY_API_TOKEN, s_api_token, &len);
        /* Exact-length match: a token of any other size is treated as missing
           and regenerated + persisted below. That is the upgrade path when
           API_TOKEN_HEX_LEN changes (the old 64-char token stops matching);
           nvs_get_str() does not overflow s_api_token, it only reports the
           required size, and the generator overwrites the whole buffer. */
        if (rd_err == ESP_OK && len == API_TOKEN_HEX_LEN + 1) {
            nvs_close(h);
            ESP_LOGI(TAG, "API token loaded from NVS");
            /* Debug aid: print the stored token on every boot so a bench board
               can be set up without dumping NVS. Opt in with
               -DCHRONOLINK_DEBUG_PRINT_TOKEN=1 in platformio.local.ini
               (git-ignored), the same build-flag pattern as
               CHRONOLINK_TEST_HOOKS. Not in the production image: with the
               flag undefined the whole block, including the format string, is
               removed by the preprocessor. */
#if defined(CHRONOLINK_DEBUG_PRINT_TOKEN)
            ESP_LOGW(TAG, "=====================================================");
            ESP_LOGW(TAG, " API token (debug): %s", s_api_token);
            ESP_LOGW(TAG, " Paste into Setup Authentication field.");
            ESP_LOGW(TAG, "=====================================================");
#endif
            return ESP_OK;
        }
    }

    uint8_t raw[API_TOKEN_HEX_LEN / 2];
    esp_fill_random(raw, sizeof(raw));
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(raw); i++) {
        s_api_token[2 * i]     = hex[raw[i] >> 4];
        s_api_token[2 * i + 1] = hex[raw[i] & 0x0F];
    }
    s_api_token[API_TOKEN_HEX_LEN] = '\0';

    bool persisted = false;
    if (!nvs_open_failed) {
        esp_err_t w_err = nvs_set_str(h, NVS_KEY_API_TOKEN, s_api_token);
        if (w_err == ESP_OK) w_err = nvs_commit(h);
        nvs_close(h);
        if (w_err != ESP_OK) {
            ESP_LOGE(TAG, "failed to persist API token: %s",
                     esp_err_to_name(w_err));
        } else {
            persisted = true;
        }
    }

    ESP_LOGW(TAG, "=====================================================");
    ESP_LOGW(TAG, " Generated API token (store this, it is shown once):");
    ESP_LOGW(TAG, "   %s", s_api_token);
    ESP_LOGW(TAG, " Paste it into the Setup Authentication field.");
    if (!persisted) {
        ESP_LOGW(TAG, " *** TOKEN IS EPHEMERAL -- will change on reboot ***");
        ESP_LOGW(TAG, " *** NVS unavailable: config changes cannot be saved  ***");
    }
    ESP_LOGW(TAG, "=====================================================");
    return ESP_OK;
}

/* Constant-time compare. Avoids early exit on the first differing byte. */
static bool ct_str_eq(const char *a, const char *b, size_t len)
{
    volatile uint8_t diff = 0;
    for (size_t i = 0; i < len; i++) {
        diff |= (uint8_t)a[i] ^ (uint8_t)b[i];
    }
    return diff == 0;
}

/* Path-only URI compare (CR #2, design section 6.9).
 *
 * req->uri carries the query string, and the httpd normalises neither the
 * path nor its case, so compare exactly up to the end of `want` and require
 * the next byte to be the terminator or '?'. A request for "/api/wifi2"
 * therefore does not match "/api/wifi". */
static bool uri_path_equals(const char *req_uri, const char *want)
{
    size_t wl = strlen(want);
    return strncmp(req_uri, want, wl) == 0 &&
           (req_uri[wl] == '\0' || req_uri[wl] == '?');
}

/* CR #4: the only way past the API token without holding it. Returns true when
 * this request may proceed unauthenticated.
 *
 * Exempts the commissioning endpoints from API token auth during AP mode.
 * Physical possession of the WPA2 passphrase is sufficient proof of presence,
 * and the AP is isolated from the internet, so this is secure.
 *
 * Access rule: GET is waived outright, with no content-type check -- a GET must
 * be side-effect free, so it carries no CSRF surface, and no browser attaches a
 * content-type to one. POST/DELETE must present
 * Content-Type: application/json, which an HTML <form> cannot produce, so
 * form-based CSRF stays blocked.
 *
 * Auth model as it actually stands: reads are open, writes require auth. No GET
 * handler calls require_auth() at all -- "/", "/api/config", "/api/timetable",
 * "/api/prayers", "/debug/ntp" and (test-hook builds) "/debug/bw" are readable
 * without the token in every mode, not only in AP mode. This predicate
 * therefore only ever decides write traffic
 * today, and the GET guard above is defensive: it stops a future GET handler on
 * one of these paths from silently inheriting a content-type requirement that
 * would lock a browser out of reading.
 *
 * The gate keys on svc_network_is_ap_mode(), the single provisioning AP
 * (SSID "ChronoLink-<MAC4>", WIFI_AUTH_WPA2_PSK, passphrase regenerated per
 * entry and shown only on the device panel), which serves both the
 * unconfigured-boot path and the credential-lockout path. An open AP would
 * NOT qualify: never revert the AP to WIFI_AUTH_OPEN without reverting this
 * predicate in the same change.
 *
 * Closed by default for writes: only the paths below are reachable without the
 * token while the AP is up. Every other write still takes the 16-hex token
 * path, in particular:
 *   /api/ota                    -- writes the inactive OTA slot
 *   /api/factory-reset          -- erases NVS and /storage
 *   /api/config/preset          -- bulk configuration overwrite
 *   /api/timetable/regenerate   -- overwrites the calendar
 * The two sub-paths are deliberately NOT covered: uri_path_equals() requires
 * the match to end at the terminator or '?', so "/api/config" does not match
 * "/api/config/preset", nor "/api/timetable" "/api/timetable/regenerate".
 * The token path remains accepted for every exempt path as well, so an
 * installer who holds the token is unaffected by this predicate.
 *
 * Compare on path only; req->uri may carry a query string. */
static bool provisioning_exempt(httpd_req_t *req)
{
    if (!svc_network_is_ap_mode()) return false;

    if (!(uri_path_equals(req->uri, "/api/wifi") ||
          uri_path_equals(req->uri, "/api/config") ||
          uri_path_equals(req->uri, "/api/timetable") ||
          uri_path_equals(req->uri, "/api/reboot"))) return false;

    /* C7: force a CORS preflight on state-changing requests only. HTML forms
     * can only send urlencoded, multipart, or text/plain -- a JSON
     * content-type is unattainable from a <form>, so form-based CSRF is
     * blocked outright. The web UI sets this header on its POSTs, so no
     * www/index.html change is needed.
     * GET is skipped: it must be side-effect free, hence no CSRF surface, and
     * no browser sends a content-type with one. That is a guard for the future,
     * not a behaviour change -- no GET handler on these paths calls
     * require_auth() today (reads are open in every mode). A DELETE or POST
     * that omits the header simply falls through to the token path. A missing
     * header and an over-long one (truncated by the httpd) both land on
     * ESP_OK != err, i.e. fail closed. */
    if (req->method != HTTP_GET) {
        char ct[40];
        if (httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct)) != ESP_OK) {
            return false;
        }
        /* RFC 2045 is case-insensitive; we are deliberately strict (case-
         * sensitive, no charset parameter) which fails closed. The web UI
         * sends exactly "application/json". */
        if (strncmp(ct, "application/json", 16) != 0) return false;
        char boundary = ct[16];
        if (!(boundary == '\0' || boundary == ';' || boundary == ' ')) return false;
    }

    /* D7: touch the idle timer (both provisioning APs; setup-AP timeout
       parity widened this from the recovery AP only). Single-writer per E2. */
    svc_network_touch_provisioning_idle_timeout();
    return true;
}

/* Returns true on success. On failure sends a 403 JSON response and returns
   false; the caller must `return ESP_FAIL;` immediately.

   CR #4: provisioning_exempt() short-circuits the token check for the
   commissioning endpoints while the provisioning AP is up. Every other write --
   and all of these whenever no AP is up -- still requires the token. Only
   write handlers call this function; no GET handler does, so reads are open in
   every mode by design. */
static bool require_auth(httpd_req_t *req)
{
    if (provisioning_exempt(req)) return true;

    char hdr[128];
    if (httpd_req_get_hdr_value_str(req, AUTH_HEADER, hdr, sizeof(hdr)) != ESP_OK) {
        ESP_LOGW(TAG, "%s: missing %s header", req->uri, AUTH_HEADER);
        goto deny;
    }

    const size_t scheme_len = sizeof(AUTH_SCHEME) - 1;
    if (strlen(hdr) != scheme_len + API_TOKEN_HEX_LEN ||
        strncmp(hdr, AUTH_SCHEME, scheme_len) != 0) {
        ESP_LOGW(TAG, "%s: malformed %s header", req->uri, AUTH_HEADER);
        goto deny;
    }

    if (!ct_str_eq(hdr + scheme_len, s_api_token, API_TOKEN_HEX_LEN)) {
        ESP_LOGW(TAG, "%s: wrong token", req->uri);
        goto deny;
    }

    return true;

deny:
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"error\":\"forbidden\"}");
    return false;
}

/* One-shot boot request written by POST /api/factory-reset and read by
 * boot_manager_init() on the next boot. MUST stay in sync with
 * components/boot_manager/src/boot_manager.c. */
#define NVS_NAMESPACE_BOOT_REQUEST      "boot_req"
#define NVS_KEY_BOOT_REQUEST            "flag"
#define NVS_BOOT_REQUEST_FACTORY_RESET  0x02u  /* == BOOT_FLAG_FACTORY_RESET */

/* Serialise `root`, send it, and -- when `out_len` is non-NULL -- report the
   body length. The length is what the `req ... bytes=` trace field prints for
   a JSON handler; the JSON is serialised once either way (the length is the
   strlen() of the very buffer that is sent, not a second serialisation).
   Buffers of 0 bytes cannot occur: a cJSON object prints at least "{}". */
static esp_err_t send_json_len(httpd_req_t *req, cJSON *root, size_t *out_len)
{
    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    size_t body_len = strlen(json_str);
    if (out_len) *out_len = body_len;
    esp_err_t err = httpd_resp_send(req, json_str, (ssize_t)body_len);
    cJSON_free(json_str);
    return err;
}

/* The plain form every other handler uses: same call, length not reported. */
static esp_err_t send_json(httpd_req_t *req, cJSON *root)
{
    return send_json_len(req, root, NULL);
}

/* Read up to `max_len` bytes from the request body into a NUL-terminated heap buffer. */
static char *read_body(httpd_req_t *req, size_t max_len, int *out_len)
{
    int total_len = req->content_len;
    if (total_len <= 0 || total_len >= (int)max_len) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid or too-large payload");
        return NULL;
    }
    char *buf = malloc((size_t)total_len + 1);
    if (!buf) {
        httpd_resp_send_500(req);
        return NULL;
    }
    int cur_len = 0;
    while (cur_len < total_len) {
        int received = httpd_req_recv(req, buf + cur_len, (size_t)(total_len - cur_len));
        if (received <= 0) {
            free(buf);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Recv failed");
            return NULL;
        }
        cur_len += received;
    }
    buf[total_len] = '\0';
    if (out_len) *out_len = total_len;
    return buf;
}

/* Returns true and writes *out when `item` is a JSON number whose value is
   integral (no fractional part) and within [min, max]. Returns false for
   non-number items, non-integral values (1.5), NaN, or out-of-range values.
   The caller distinguishes "field absent" from "field invalid" by checking
   the item pointer itself before calling this.

   Why: casting `item->valueint` (or `(uint8_t)item->valueint`) before any
   range check lets `{"high_lat_rule": 257}` silently become 1 via uint8_t
   truncation, and lets `{"jamat": [{"round_min": 258}]}` pass a "must be in
   {0,2,5,10,15,20,30}" check. Same for `zawal_buffer_min` and jamat
   offsets: 65546 wraps to 10, 65536+N wraps to N. This helper is the single
   place that validates integral + range before any int cast. */
static bool json_get_uint_range(const cJSON *item, double min, double max, double *out)
{
    if (!cJSON_IsNumber(item)) return false;
    double v = item->valuedouble;
    if (!(v >= min && v <= max)) return false;   /* NaN-safe */
    if (v != (double)(int)v) return false;       /* reject 1.5, 1.9, ... */
    *out = v;
    return true;
}

/* -------------------------------------------------------------------------
 * TCP_NODELAY for the two bulk senders (Phase E, fix/http-bulk-throughput-diag)
 *
 * esp_http_server leaves Nagle's algorithm ON for response bodies. The only
 * TCP_NODELAY in the framework is the error path (httpd_txrx.c:500,
 * httpd_resp_send_err() / httpd_resp_send_custom_err(), behind
 * CONFIG_HTTPD_ERR_RESP_NO_DELAY, which is `y`); every other write goes
 * through httpd_send_all() -> send() on a socket whose Nagle flag is lwIP's
 * default, i.e. enabled. IDF 6 has no CONFIG_LWIP_TCP_NODELAY (lwIP opt.h
 * carries TCP_NODELAY = 0), so the flag can only be changed per socket with
 * setsockopt() -- hence this helper rather than a Kconfig line.
 *
 * Why it matters here: /debug/bw writes each chunk as THREE send() calls --
 * "<hex>\r\n", the chunk, "\r\n" -- and httpd_resp_send() writes the headers
 * and the body as two. A write that ends up as a partial segment is held by
 * Nagle until the previous data is ACKed, so a 4096 B chunk (2 x 1440 + a
 * 1216 B tail) can cost one extra round trip. At the measured 11 ms RTT that
 * is ~1 % of the 6.72 s a 24 681 B /debug/bw body took, so this is NOT the
 * 3.6 KB/s root cause -- it is the cheap part of the fix and it is what stops
 * the 4 KB chunking from adding a Nagle stall of its own. Phase E was measured
 * on the rig 2026-12-27 (`GET /` 0.195 s, ~498 KB/s, against a 506 B/s
 * baseline), so this helper stays in every build.
 *
 * Scope: the two bulk handlers only (GET / and /debug/bw). The JSON handlers
 * keep Nagle on purpose: their header+body pair coalesces into one segment,
 * which is one WiFi TX buffer instead of two for a response that is not
 * throughput-limited. The flag stays set for the life of the session --
 * the socket belongs to httpd, which never re-enables Nagle.
 * ------------------------------------------------------------------------- */
static void httpd_sock_nodelay(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0) {
        /* Invalid / already-closed request: nothing to set, do not touch
           req->uri here -- httpd_req_to_sockfd() has already rejected it. */
        ESP_LOGW(TAG, "TCP_NODELAY: no socket for this request");
        return;
    }
    int one = 1;
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0) {
        /* Not fatal: the response still goes out, just with Nagle on. */
        ESP_LOGW(TAG, "TCP_NODELAY on fd %d failed: errno %d", fd, errno);
    }
}

/* GET / (Serve HTML)
 *
 * Stall, resolved 2026-12-26: on the rig `GET /` returned its headers in
 * ~23 ms and then the body stalled -- 0 bytes in 30 s, or a ~2 KB/s trickle --
 * while `/api/config` (1 837 B, built in RAM) and the 404 page (29 B, flash)
 * answered instantly on the same link. The cause was NOT here: esp_http_server
 * is a single task serving one connection at a time, and concurrent/stale
 * browser connections starved it -- with the browsers closed the same
 * 24 681 B body is instant. An A/B that served these bytes from a RAM copy
 * instead of the flash array measured the same ~2 KB/s, so flash and RAM are
 * both exonerated (the radio already was: ping 6 ms, RSSI -40 dBm), and the A/B
 * was reverted. What bounds a stalled peer now is `config.send_wait_timeout`
 * in svc_http_start(); this handler stays one httpd_resp_send() -- no loop, no
 * lock, no retry. `httpd_sock_nodelay()` before the send is the permanent part
 * of Phase E (one setsockopt() on an already-open socket, every build); the two
 * `html start` / `html end` heap lines around that send and the
 * `req /: ... build_us send_us` line (req_trace(), top of this file) are
 * diagnostics compiled only into the test-hook builds -- HTTP_TRACE_ENABLED,
 * above -- and are read-only: they do not change the send path, the timeouts or
 * the socket config. */
static esp_err_t get_html_handler(httpd_req_t *req)
{
#if HTTP_TRACE_ENABLED
    /* Trace clock (req_trace(), top of this file): handler entry, so build_us
       covers the header scan, the ETag compare and the two heap reads. */
    int64_t t0_us = esp_timer_get_time();
#endif

    /* Accept-Encoding: gzip? The page is 94 763 B of HTML; the gzip array is
     * 24 681 B (26.0 %). A plain substring test is enough -- every browser
     * sends the token "gzip" -- and a header longer than the buffer
     * (ESP_ERR_HTTPD_RESULT_TRUNC) simply falls back to the raw array, which
     * is always a valid answer (identity is mandatory). */
    char enc[64];
    bool gz = false;
    if (httpd_req_get_hdr_value_str(req, "Accept-Encoding", enc, sizeof(enc)) == ESP_OK) {
        gz = (strstr(enc, "gzip") != NULL);
    }

    /* no-cache = "store it, but revalidate every time": an OTA that ships a
     * new page is picked up on the next load, while an unchanged page answers
     * 304 and costs one round trip instead of 24 KB. Vary stops a proxy from
     * handing the gzip body to a client that did not ask for it. */
    const char *etag = gz ? index_html_gz_etag : index_html_etag;
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    httpd_resp_set_hdr(req, "ETag", etag);

    char inm[96];
    if (httpd_req_get_hdr_value_str(req, "If-None-Match", inm, sizeof(inm)) == ESP_OK &&
        (strcmp(inm, etag) == 0 || strcmp(inm, "*") == 0)) {
        /* 304, headers only. esp_http_server always writes a Content-Length
         * header and has no API to suppress it, so this sends
         * "Content-Length: 0"; every client ignores the body of a 304. */
        httpd_resp_set_status(req, "304 Not Modified");
#if HTTP_TRACE_ENABLED
        /* Headers-only answer, traced like the body path: bytes=0 and a
           send_us of a few dozen microseconds is a cache hit, which is how a
           bench capture tells "the browser already had it" from "the body
           never arrived". */
        int64_t t_send304_us = esp_timer_get_time();
#endif
        esp_err_t err304 = httpd_resp_send(req, NULL, 0);
#if HTTP_TRACE_ENABLED
        req_trace("/", req, t0_us, t_send304_us, 0, err304);
#endif
        return err304;
    }

    httpd_resp_set_type(req, "text/html");
    const char *body;
    size_t len;
    if (!gz) {
        body = (const char *)index_html;
        len = index_html_len;
    } else {
        httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
        body = (const char *)index_html_gz;
        len = index_html_gz_len;
    }

#if HTTP_TRACE_ENABLED
    /* Bulk-throughput diagnostic (branch fix/http-bulk-throughput-diag,
       HTTP_TRACE_ENABLED = CHRONOLINK_TEST_HOOKS builds only): one line before
       and one after the single body send, so a bench capture shows whether the
       internal / internal-DMA heap collapses while the send is stalled (the
       "wifi:alloc eb len=752 type=4 fail" class of failure) or stays flat,
       which leaves 2.4 GHz airtime as the suspect. Still one
       httpd_resp_send(), no loop, no lock, no retry; the socket config and
       timeouts are untouched. The 304 branch above keeps its own early return
       -- it sends no body and answers instantly. */
    ESP_LOGI(TAG, "html %s: internal=%u dma=%u largest_dma=%u bytes=%u", "start",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)len);
#endif
    /* Nagle off for the bulk body only (Phase E, httpd_sock_nodelay() above);
       lands in the trace's build_us -- one setsockopt() on an open socket. */
    httpd_sock_nodelay(req);
#if HTTP_TRACE_ENABLED
    /* send_us starts here: everything before this point is build_us, the whole
       httpd_resp_send() is send_us, and the `html start`/`html end` pair brackets
       the same call for the heap reading. */
    int64_t t_send_us = esp_timer_get_time();
#endif
    esp_err_t err = httpd_resp_send(req, body, len);
#if HTTP_TRACE_ENABLED
    ESP_LOGI(TAG, "html %s: internal=%u dma=%u largest_dma=%u bytes=%u", "end",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA),
             (unsigned)len);
    req_trace("/", req, t0_us, t_send_us, len, err);
#endif
    return err;
}

/* GET /api/config */
static esp_err_t get_config_handler(httpd_req_t *req)
{
#if HTTP_TRACE_ENABLED
    int64_t t0_us = esp_timer_get_time();   /* req_trace(), top of this file */
#endif

    svc_config_t cfg;
    if (svc_config_get(&cfg) != ESP_OK) {
        httpd_resp_send_500(req);
#if HTTP_TRACE_ENABLED
        /* Traced on the failure path too: a config read that fails is exactly
           the kind of thing that would make the page's own fetches slow. */
        req_trace("/api/config", req, t0_us, esp_timer_get_time(), 0, ESP_FAIL);
#endif
        return ESP_FAIL;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "location_name", cfg.location_name);
    cJSON_AddBoolToObject(root, "location_valid", cfg.location_valid);
    cJSON_AddNumberToObject(root, "latitude", cfg.latitude);
    cJSON_AddNumberToObject(root, "longitude", cfg.longitude);
    cJSON_AddNumberToObject(root, "method", cfg.method);
    cJSON_AddNumberToObject(root, "madhab", cfg.madhab);
    cJSON_AddNumberToObject(root, "custom_fajr_angle", cfg.custom_fajr_angle);
    cJSON_AddNumberToObject(root, "custom_isha_angle", cfg.custom_isha_angle);
    cJSON_AddNumberToObject(root, "adhan_mode", cfg.adhan_mode);
    cJSON_AddNumberToObject(root, "adhan_volume", cfg.adhan_volume);
    cJSON_AddNumberToObject(root, "brightness_mode", cfg.brightness_mode);
    /* LCD backlight (svc_backlight): `backlight_percent` is the level the slider
       owns -- what svc_backlight_set_percent() writes and what the panel returns
       to when AUTO is off. While `auto_brightness` is true the pad is driven by
       the lux curve instead, so this number and the brightness on screen can
       differ; svc_backlight_get_percent() is the applied one. NOT the same thing
       as `brightness_mode` above -- that is a named preset
       (daylight/evening/calm) with no consumer yet. */
    cJSON_AddNumberToObject(root, "backlight_percent", cfg.backlight_percent);
    cJSON_AddNumberToObject(root, "high_lat_rule", cfg.high_lat_rule);
    cJSON_AddNumberToObject(root, "zawal_buffer_min", cfg.zawal_buffer_min);
    /* AUTO (room-light) mode, consumed by svc_backlight. Written through
       svc_backlight_set_auto(), which persists this key and wakes its task. */
    cJSON_AddBoolToObject(root, "auto_brightness", cfg.auto_brightness);
    cJSON_AddBoolToObject(root, "night_lamp_enable", cfg.night_lamp_enable);

    /* Night lamp (svc_led) -- Phase 3 web control. Eight keys mirroring the
       svc_config fields that POST /api/config writes. `led_color` is a single
       0xRRGGBB integer (never 0: black is what led_mode OFF means), and the
       manual window is minutes since **local** midnight, the same units
       svc_led computes the window in. `led_cycle_enable` is exposed as a JSON
       bool because the web form binds it to a checkbox; the stored field is a
       0/1 uint8_t. `led_palette` is the four cycle colours in loop order (the
       count is fixed at SVC_CONFIG_LED_PALETTE_COUNT) and `led_cycle_period_s`
       is one full loop in seconds. These are NOT `night_lamp_enable` above,
       which is the LCD night mode (see docs/night-lamp-design.md §8). */
    cJSON_AddNumberToObject(root, "led_mode", cfg.led_mode);
    cJSON_AddNumberToObject(root, "led_color", cfg.led_color);
    cJSON_AddNumberToObject(root, "led_brightness", cfg.led_brightness);
    cJSON_AddBoolToObject(root, "led_cycle_enable", cfg.led_cycle_enable != 0u);
    cJSON_AddNumberToObject(root, "led_manual_on_min", cfg.led_manual_on_min);
    cJSON_AddNumberToObject(root, "led_manual_off_min", cfg.led_manual_off_min);

    cJSON *led_palette = cJSON_AddArrayToObject(root, "led_palette");
    for (int i = 0; i < SVC_CONFIG_LED_PALETTE_COUNT; i++) {
        cJSON_AddItemToArray(led_palette, cJSON_CreateNumber(cfg.led_palette[i]));
    }
    cJSON_AddNumberToObject(root, "led_cycle_period_s", cfg.led_cycle_period_s);

    /* Touch panel orientation (svc_touch). `touch_rotation` is quarter turns
       clockwise (0..3), the two mirrors are JSON bools, because the web form
       binds them to checkboxes while the stored fields are 0/1 uint8_t. svc_touch
       reads them once a second, so a write here takes effect without a reboot and
       without the client knowing it re-orients the panel. See docs/hil.md. */
    cJSON_AddNumberToObject(root, "touch_rotation", cfg.touch_rotation);
    cJSON_AddBoolToObject(root, "touch_mirror_x", cfg.touch_mirror_x);
    cJSON_AddBoolToObject(root, "touch_mirror_y", cfg.touch_mirror_y);

    /* Display face (components/display_faces). `display_face` is the preview's
       name for `face_id` and carries the same value, so the JSON body
       tools/face1.html produces round-trips through this endpoint unchanged;
       `face_id` stays for every client written before the contract.

       The rest is the tools/face1.html contract (2026-12-06): the palette
       (`paper_tone` is the NAME form of `face_paper`, `brightness_pct` the
       contract's name for `face_brightness` -- one storage each), the
       typography caps, the clock/dial forms, the gates, the accent pair and the
       chip's numbers. All of them are re-read by ui_producer on its 1 Hz tick,
       so a save here re-bakes the face with no reboot.

       `temp_c` / `humidity_pct` are configuration, not a reading: no weather
       source exists in this build, and `face_weather` is the free-text override
       the chip prefers when it is not empty. The *_count values tell the client
       how many options to offer without it having to hard-code the palettes. */
    cJSON_AddNumberToObject(root, "display_face", cfg.face_id);
    cJSON_AddNumberToObject(root, "face_id", cfg.face_id);
    cJSON_AddNumberToObject(root, "face_paper", cfg.face_paper);
    cJSON_AddStringToObject(root, "paper_tone",
                            svc_config_face_paper_name(cfg.face_paper));
    cJSON_AddNumberToObject(root, "face_highlight", cfg.face_highlight);
    cJSON_AddNumberToObject(root, "face_dial", cfg.face_dial);
    cJSON_AddNumberToObject(root, "face_brightness", cfg.face_brightness);
    cJSON_AddNumberToObject(root, "brightness_pct", cfg.face_brightness);
    cJSON_AddNumberToObject(root, "hl_rgb565", cfg.face_hl_rgb565);
    cJSON_AddNumberToObject(root, "dial_rgb565", cfg.face_dial_rgb565);
    cJSON_AddNumberToObject(root, "clock_px", cfg.face_clock_px);
    cJSON_AddNumberToObject(root, "card_px", cfg.face_card_px);
    cJSON_AddStringToObject(root, "time_format",
                            (cfg.face_time_format == 24u) ? "24" : "12");
    cJSON_AddStringToObject(root, "dial_mode",
                            svc_config_face_dial_mode_name(cfg.face_dial_mode));
    cJSON_AddBoolToObject(root, "micro_labels", cfg.face_micro_labels);
    cJSON_AddBoolToObject(root, "iqamah_enable", cfg.face_iqamah_enable);
    cJSON_AddBoolToObject(root, "pills_enable", cfg.face_pills_enable);
    cJSON_AddBoolToObject(root, "jumuah_enable", cfg.face_jumuah_enable);
    cJSON_AddBoolToObject(root, "weather_enable", cfg.face_weather_enable);
    cJSON_AddBoolToObject(root, "lattice_enable", cfg.face_lattice_enable);
    cJSON_AddBoolToObject(root, "watermark_enable", cfg.face_watermark_enable);
    cJSON_AddNumberToObject(root, "temp_c", cfg.face_temp_c);
    cJSON_AddNumberToObject(root, "humidity_pct", cfg.face_humidity_pct);
    cJSON_AddStringToObject(root, "masjid_label", cfg.face_masjid_label);
    cJSON_AddStringToObject(root, "face_weather", cfg.face_weather);
    cJSON_AddNumberToObject(root, "face_count", SVC_CONFIG_FACE_COUNT);
    cJSON_AddNumberToObject(root, "face_paper_count", SVC_CONFIG_FACE_PAPER_COUNT);
    cJSON_AddNumberToObject(root, "face_highlight_count", SVC_CONFIG_FACE_HIGHLIGHT_COUNT);
    cJSON_AddNumberToObject(root, "face_dial_count", SVC_CONFIG_FACE_DIAL_COUNT);

    cJSON *iqamah = cJSON_AddArrayToObject(root, "iqamah_offsets");
    cJSON *adhan_offsets = cJSON_AddArrayToObject(root, "adhan_offsets");
    for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT; i++) {
        cJSON_AddItemToArray(iqamah, cJSON_CreateNumber(cfg.iqamah_offset_min[i]));
        cJSON_AddItemToArray(adhan_offsets, cJSON_CreateNumber(cfg.adhan_offset_min[i]));
    }

    /* 5.1a seasonal jamat config. */
    cJSON *jamat_arr = cJSON_AddArrayToObject(root, "jamat");
    for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT; i++) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddNumberToObject(p, "winter_anchor", cfg.jamat[i].winter.anchor);
        cJSON_AddNumberToObject(p, "winter_offset", cfg.jamat[i].winter.offset_min);
        cJSON_AddNumberToObject(p, "summer_anchor", cfg.jamat[i].summer.anchor);
        cJSON_AddNumberToObject(p, "summer_offset", cfg.jamat[i].summer.offset_min);
        cJSON_AddNumberToObject(p, "round_min",     cfg.jamat[i].round_min);
        cJSON_AddItemToArray(jamat_arr, p);
    }
    cJSON *season = cJSON_AddObjectToObject(root, "season");
    cJSON_AddNumberToObject(season, "summer_start_month", cfg.season.summer_start_month);
    cJSON_AddNumberToObject(season, "summer_start_day",   cfg.season.summer_start_day);
    cJSON_AddNumberToObject(season, "winter_start_month", cfg.season.winter_start_month);
    cJSON_AddNumberToObject(season, "winter_start_day",   cfg.season.winter_start_day);

    cJSON_AddNumberToObject(root, "hijri_offset_days", cfg.hijri_offset_days);
    cJSON_AddNumberToObject(root, "hijri_calc_method", cfg.hijri_calc_method);

    /* POSIX TZ string ("GMT0BST,M3.5.0/1,M10.5.0"), e.g. for the web UI's
       Custom Timezone box. The value is owned by svc_time (NVS namespace
       "time", key "tz"), NOT by svc_config -- the same ownership split the
       preset handler honours -- so it is read through the copy getter: the
       pointer getter races with a concurrent svc_time_set_timezone_posix()
       (#130 R9e). The key is omitted when svc_time cannot answer (service
       not started, lock timeout), so the client can say "unavailable"
       instead of showing an empty zone that looks like a valid setting. */
    char tz_buf[SVC_TIME_TZ_MAX];
    if (svc_time_get_timezone_posix_copy(tz_buf, sizeof(tz_buf)) == ESP_OK) {
        cJSON_AddStringToObject(root, "timezone", tz_buf);
    }

    size_t body_len = 0;
#if HTTP_TRACE_ENABLED
    int64_t t_send_us = esp_timer_get_time();
#endif
    esp_err_t err = send_json_len(req, root, &body_len);
    cJSON_Delete(root);
#if HTTP_TRACE_ENABLED
    req_trace("/api/config", req, t0_us, t_send_us, body_len, err);
#endif
    return err;
}

/* Common timetable-override confirmation check, used by both POST /api/config
 * and POST /api/config/preset.
 *
 * Returns:
 *   ESP_OK                -- proceed (no partial user timetable, or override confirmed)
 *   ESP_ERR_INVALID_STATE -- 409 Conflict already sent; caller must return
 *   ESP_ERR_INVALID_ARG   -- 400 Bad Request already sent; caller must return
 *
 * #128 (R7c) fix: previously the callers treated any header-fetch error as
 * "header missing" (409), so a value over 7 chars (which triggers
 * ESP_ERR_HTTPD_RESULT_TRUNC) was reported as 409 rather than 400, and any
 * non-empty value ("no", "false") was accepted as confirmation. Now truncation
 * and bogus values are 400; only "true", "yes", or "1" confirm. */
static esp_err_t require_timetable_override_if_needed(httpd_req_t *req)
{
    svc_timetable_metadata_t meta = {0};
    if (svc_timetable_get_metadata(&meta) != ESP_OK
        || !meta.file_present
        || meta.source != SVC_TIMETABLE_SOURCE_USER
        || !meta.partial) {
        return ESP_OK;
    }

    /* Buffer fits the longest accepted value ("true" = 4) plus NUL. A value
       over 7 chars triggers ESP_ERR_HTTPD_RESULT_TRUNC, which we reject as
       invalid (400) rather than treat as missing (409). */
    char hdr[8];
    esp_err_t err = httpd_req_get_hdr_value_str(
        req, "X-Confirm-Timetable-Override", hdr, sizeof(hdr));

    if (err == ESP_ERR_NOT_FOUND) {
        httpd_resp_set_status(req, "409 Conflict");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"warning\":\"user_timetable_partial\"}");
        return ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s: bad X-Confirm-Timetable-Override: %s",
                 req->uri, esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "X-Confirm-Timetable-Override invalid");
        return ESP_ERR_INVALID_ARG;
    }

    if (strcmp(hdr, "true") == 0 || strcmp(hdr, "yes") == 0 ||
        strcmp(hdr, "1") == 0) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "%s: rejected X-Confirm-Timetable-Override='%s'",
             req->uri, hdr);
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                        "X-Confirm-Timetable-Override must be true/yes/1");
    return ESP_ERR_INVALID_ARG;
}

/* POST /api/config */
static esp_err_t post_config_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    /* If a partial user timetable is present, require explicit confirm. */
    esp_err_t ovr_err = require_timetable_override_if_needed(req);
    if (ovr_err != ESP_OK) return ovr_err;

    char *buf = read_body(req, 4096, NULL);
    if (!buf) return ESP_FAIL;

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    esp_err_t first_err = ESP_OK;

    /* Helper macro: log a setter failure, remember the first one, keep parsing. */
    #define APPLY(call) do { \
        esp_err_t _e = (call); \
        if (_e != ESP_OK) { \
            ESP_LOGW(TAG, "setter failed: %s -> %s", #call, esp_err_to_name(_e)); \
            if (first_err == ESP_OK) first_err = _e; \
        } \
    } while (0)

    /* Fetch a field, validate integral + range, apply. Absent field is a
       no-op. Present-but-invalid sets first_err and logs, matching APPLY. */
    #define APPLY_NUM(field, min, max, apply_expr) do { \
        cJSON *_it = cJSON_GetObjectItem(root, field); \
        if (_it) { \
            double v; \
            if (json_get_uint_range(_it, (min), (max), &v)) { \
                APPLY(apply_expr); \
            } else { \
                ESP_LOGW(TAG, "rejected %s: not integral in [%g,%g]", \
                         field, (double)(min), (double)(max)); \
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG; \
            } \
        } \
    } while (0)

    /* Fetch a JSON bool and apply it. A number or a string is ignored rather
       than interpreted: a client that sends 1 instead of true has a bug, and
       guessing would flip a gate nobody touched. */
    #define APPLY_BOOL(field, apply_call) do { \
        cJSON *_it = cJSON_GetObjectItem(root, field); \
        if (cJSON_IsBool(_it)) { \
            bool _b = cJSON_IsTrue(_it); \
            APPLY(apply_call); \
        } \
    } while (0)

    /* Strings */
    cJSON *loc_name = cJSON_GetObjectItem(root, "location_name");
    if (cJSON_IsString(loc_name)) {
        APPLY(svc_config_set_location_name(loc_name->valuestring));
    }

    /* Doubles */
    cJSON *lat = cJSON_GetObjectItem(root, "latitude");
    cJSON *lon = cJSON_GetObjectItem(root, "longitude");
    if (cJSON_IsNumber(lat) && cJSON_IsNumber(lon)) {
        APPLY(svc_config_set_location(lat->valuedouble, lon->valuedouble));
    }

    /* Enums. Integral-and-range before any enum cast, so 1.5 and 999 are
       rejected instead of silently becoming 1 and 7. */
    APPLY_NUM("method", 0, (double)(SVC_CONFIG_METHOD_COUNT - 1),
              svc_config_set_method((svc_config_method_t)v));
    APPLY_NUM("madhab", 0, (double)(SVC_CONFIG_MADHAB_COUNT - 1),
              svc_config_set_madhab((svc_config_madhab_t)v));
    APPLY_NUM("adhan_mode", 0, (double)(SVC_CONFIG_ADHAN_MODE_COUNT - 1),
              svc_config_set_adhan_mode((svc_config_adhan_mode_t)v));

    /* Custom angles are doubles in [0, 30]; no int cast, so the shared
       helper does not apply. Both must be present and in range together. */
    {
        cJSON *c_fajr = cJSON_GetObjectItem(root, "custom_fajr_angle");
        cJSON *c_isha = cJSON_GetObjectItem(root, "custom_isha_angle");
        if (cJSON_IsNumber(c_fajr) && cJSON_IsNumber(c_isha)) {
            double fj = c_fajr->valuedouble;
            double is = c_isha->valuedouble;
            if (fj >= 0.0 && fj <= 30.0 && is >= 0.0 && is <= 30.0) {
                APPLY(svc_config_set_custom_angles(fj, is));
            } else {
                ESP_LOGW(TAG, "rejected custom angles: out of [0,30]");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    APPLY_NUM("high_lat_rule", 0, 4,
              svc_config_set_high_lat_rule((uint8_t)v));
    APPLY_NUM("zawal_buffer_min", 0, 30,
              svc_config_set_zawal_buffer((uint16_t)v));
    APPLY_NUM("adhan_volume", 0, 100,
              svc_config_set_adhan_volume((uint8_t)v));
    APPLY_NUM("brightness_mode", 0, 2,
              svc_config_set_brightness_mode((uint8_t)v));

    /* AUTO (room-light) mode. Applied BEFORE `backlight_percent` below, and the
       order is deliberate: switching AUTO off seeds `backlight_percent` from the
       duty currently on the panel (no brightness jump), so a payload that turns
       auto off *and* sets a level in the same save must have the level applied
       last, or the seed would overwrite the number the user just chose. Through
       svc_backlight_set_auto(), not svc_config_set_auto_brightness(): the
       service setter persists and wakes its task, so the switch is in effect
       without a reboot. */
    cJSON *auto_bright = cJSON_GetObjectItem(root, "auto_brightness");
    if (cJSON_IsBool(auto_bright)) {
        APPLY(svc_backlight_set_auto(cJSON_IsTrue(auto_bright)));
    }

    /* LCD backlight, 0..100 %. Through svc_backlight_set_percent(), NOT
       svc_config_set_backlight_percent(): the service setter writes the LEDC
       duty and persists in the same call, so the panel dims inside this
       request. 0 is legal (a dark panel at night -- the clock keeps running)
       and is not confused with an error. While AUTO is on this only stores the
       number (AUTO owns the brightness); it is the level the panel returns to
       when AUTO is switched off. */
    APPLY_NUM("backlight_percent", 0, 100,
              svc_backlight_set_percent((uint8_t)v));

    /* Bools */
    cJSON *night_lamp = cJSON_GetObjectItem(root, "night_lamp_enable");
    if (cJSON_IsBool(night_lamp)) {
        APPLY(svc_config_set_night_lamp(cJSON_IsTrue(night_lamp)));
    }

    /* Arrays — each element is integral-and-range checked before the cast,
       so a wrap like 65536+N -> N is rejected. The setter's own range
       check (0..1440 iqamah, 0..60 adhan) still runs; the helper rejects
       anything the uint16_t cast would have silently mangled. */
    cJSON *iqamah = cJSON_GetObjectItem(root, "iqamah_offsets");
    if (cJSON_IsArray(iqamah)) {
        int n = cJSON_GetArraySize(iqamah);
        for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT && i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(iqamah, i);
            if (!item) continue;
            double v;
            if (json_get_uint_range(item, 0, 1440, &v)) {
                APPLY(svc_config_set_iqamah_offset((svc_config_prayer_t)i, (uint16_t)v));
            } else {
                ESP_LOGW(TAG, "rejected iqamah_offsets[%d]: not integral in [0,1440]", i);
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }
    cJSON *adhan_off = cJSON_GetObjectItem(root, "adhan_offsets");
    if (cJSON_IsArray(adhan_off)) {
        int n = cJSON_GetArraySize(adhan_off);
        for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT && i < n; i++) {
            cJSON *item = cJSON_GetArrayItem(adhan_off, i);
            if (!item) continue;
            double v;
            if (json_get_uint_range(item, 0, 60, &v)) {
                APPLY(svc_config_set_adhan_offset((svc_config_prayer_t)i, (uint16_t)v));
            } else {
                ESP_LOGW(TAG, "rejected adhan_offsets[%d]: not integral in [0,60]", i);
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    /* 5.1b: jamat[] array. Each entry: {winter_anchor, winter_offset,
       summer_anchor, summer_offset, round_min}. Server-side setters
       (svc_config_set_jamat_season / _set_jamat_round) enforce range
       and anchor-per-prayer validity; on failure the APPLY macro logs
       and continues, and a non-OK first_err returns 500. */
    cJSON *jamat_arr = cJSON_GetObjectItem(root, "jamat");
    if (cJSON_IsArray(jamat_arr)) {
        int n = cJSON_GetArraySize(jamat_arr);
        for (int i = 0; i < SVC_CONFIG_PRAYER_COUNT && i < n; i++) {
            cJSON *j = cJSON_GetArrayItem(jamat_arr, i);
            if (!cJSON_IsObject(j)) continue;

            cJSON *w_anchor = cJSON_GetObjectItem(j, "winter_anchor");
            cJSON *w_offset = cJSON_GetObjectItem(j, "winter_offset");
            cJSON *s_anchor = cJSON_GetObjectItem(j, "summer_anchor");
            cJSON *s_offset = cJSON_GetObjectItem(j, "summer_offset");
            cJSON *round_m  = cJSON_GetObjectItem(j, "round_min");

            double av, ov;
            if (w_anchor && w_offset
                && json_get_uint_range(w_anchor, 0,
                                       (double)(SVC_CONFIG_JAMAT_ANCHOR_COUNT - 1), &av)
                && json_get_uint_range(w_offset, 0, 1440, &ov)) {
                APPLY(svc_config_set_jamat_season(
                    (svc_config_prayer_t)i, 0,
                    (svc_config_jamat_anchor_t)(int)av,
                    (uint16_t)ov));
            } else if (w_anchor || w_offset) {
                ESP_LOGW(TAG, "rejected jamat[%d].winter_*: not integral or out of range", i);
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }

            if (s_anchor && s_offset
                && json_get_uint_range(s_anchor, 0,
                                       (double)(SVC_CONFIG_JAMAT_ANCHOR_COUNT - 1), &av)
                && json_get_uint_range(s_offset, 0, 1440, &ov)) {
                APPLY(svc_config_set_jamat_season(
                    (svc_config_prayer_t)i, 1,
                    (svc_config_jamat_anchor_t)(int)av,
                    (uint16_t)ov));
            } else if (s_anchor || s_offset) {
                ESP_LOGW(TAG, "rejected jamat[%d].summer_*: not integral or out of range", i);
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }

            if (round_m) {
                double rv;
                if (json_get_uint_range(round_m, 0, 30, &rv)) {
                    /* The setter rejects values not in {0,2,5,10,15,20,30};
                       it is the authoritative validity check for round_min. */
                    APPLY(svc_config_set_jamat_round(
                        (svc_config_prayer_t)i, (uint8_t)rv));
                } else {
                    ESP_LOGW(TAG, "rejected jamat[%d].round_min: not integral in [0,30]", i);
                    if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
                }
            }
        }
    }

    /* 5.1b: season object with the two transition dates. */
    cJSON *season_obj = cJSON_GetObjectItem(root, "season");
    if (cJSON_IsObject(season_obj)) {
        cJSON *sm = cJSON_GetObjectItem(season_obj, "summer_start_month");
        cJSON *sd = cJSON_GetObjectItem(season_obj, "summer_start_day");
        cJSON *wm = cJSON_GetObjectItem(season_obj, "winter_start_month");
        cJSON *wd = cJSON_GetObjectItem(season_obj, "winter_start_day");
        double smv, sdv, wmv, wdv;
        if (sm && sd && wm && wd
            && json_get_uint_range(sm, 1, 12, &smv)
            && json_get_uint_range(sd, 1, 31, &sdv)
            && json_get_uint_range(wm, 1, 12, &wmv)
            && json_get_uint_range(wd, 1, 31, &wdv)) {
            APPLY(svc_config_set_season(
                (uint8_t)smv, (uint8_t)sdv,
                (uint8_t)wmv, (uint8_t)wdv));
        } else if (sm || sd || wm || wd) {
            ESP_LOGW(TAG, "rejected season: not integral or out of [1,12]/[1,31]");
            if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
        }
    }

    cJSON *hijri_off = cJSON_GetObjectItem(root, "hijri_offset_days");
    if (hijri_off) {
        double v;
        if (json_get_uint_range(hijri_off, SVC_CONFIG_HIJRI_OFFSET_MIN,
                                SVC_CONFIG_HIJRI_OFFSET_MAX, &v)) {
            APPLY(svc_config_set_hijri_offset((int8_t)v));
        } else {
            ESP_LOGW(TAG, "rejected hijri_offset_days: not integral in [%d,%d]",
                     (int)SVC_CONFIG_HIJRI_OFFSET_MIN,
                     (int)SVC_CONFIG_HIJRI_OFFSET_MAX);
            if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
        }
    }

    cJSON *hijri_meth = cJSON_GetObjectItem(root, "hijri_calc_method");
    if (hijri_meth) {
        double v;
        if (json_get_uint_range(hijri_meth, 0, 1, &v)) {
            APPLY(svc_config_set_hijri_method((uint8_t)v));
        } else {
            ESP_LOGW(TAG, "rejected hijri_calc_method: not integral in [0,1]");
            if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
        }
    }

    /* Display face (components/display_faces). Five enum/index values checked
       against their own count before the cast (face_id 999 is rejected, never
       wrapped into some other face), plus the chip text. ui_producer re-reads
       the snapshot on its next 1 Hz tick, so a save re-bakes the panel with no
       reboot; there is nothing to wake because the tick is already running.

       face_brightness is 0..100 and 0 is legal -- a dark paper at 02:00 is a
       real setting, and it is unrelated to backlight_percent above. The
       contract's brightness_pct is the same field with a 50 % floor, so an old
       client that sends 20 still applies and a new one cannot go darker than
       the design allows.

       face_weather: "" is legal (it hides the chip) and is the factory value.
       The length/charset rule is svc_config_set_face_weather()'s (printable
       ASCII, < SVC_CONFIG_FACE_WEATHER_MAX); a value it refuses is reported as
       400 rather than quietly stored truncated, because a silently shortened
       reading is worse than a visible error. */
    APPLY_NUM("display_face", 0, (double)(SVC_CONFIG_FACE_COUNT - 1),
              svc_config_set_face_id((uint8_t)v));
    APPLY_NUM("face_id", 0, (double)(SVC_CONFIG_FACE_COUNT - 1),
              svc_config_set_face_id((uint8_t)v));
    APPLY_NUM("face_paper", 0, (double)(SVC_CONFIG_FACE_PAPER_COUNT - 1),
              svc_config_set_face_paper((uint8_t)v));
    APPLY_NUM("face_highlight", 0, (double)(SVC_CONFIG_FACE_HIGHLIGHT_COUNT - 1),
              svc_config_set_face_highlight((uint8_t)v));
    APPLY_NUM("face_dial", 0, (double)(SVC_CONFIG_FACE_DIAL_COUNT - 1),
              svc_config_set_face_dial((uint8_t)v));
    APPLY_NUM("face_brightness", 0, (double)SVC_CONFIG_FACE_BRIGHTNESS_MAX,
              svc_config_set_face_brightness((uint8_t)v));
    APPLY_NUM("brightness_pct", (double)SVC_CONFIG_FACE_BRIGHTNESS_PCT_MIN,
              (double)SVC_CONFIG_FACE_BRIGHTNESS_MAX,
              svc_config_set_face_brightness_pct((uint8_t)v));
    APPLY_NUM("clock_px", (double)SVC_CONFIG_FACE_CLOCK_PX_MIN,
              (double)SVC_CONFIG_FACE_CLOCK_PX_MAX,
              svc_config_set_face_clock_px((uint8_t)v));
    APPLY_NUM("card_px", (double)SVC_CONFIG_FACE_CARD_PX_MIN,
              (double)SVC_CONFIG_FACE_CARD_PX_MAX,
              svc_config_set_face_card_px((uint8_t)v));
    APPLY_NUM("temp_c", (double)SVC_CONFIG_FACE_TEMP_MIN,
              (double)SVC_CONFIG_FACE_TEMP_MAX,
              svc_config_set_face_temp_c((int8_t)v));
    APPLY_NUM("humidity_pct", 0, 100,
              svc_config_set_face_humidity((uint8_t)v));
    /* 0 is the face's "use the named preset" sentinel, so 1..0xFFFF. */
    APPLY_NUM("hl_rgb565", 1, 65535,
              svc_config_set_face_hl_rgb565((uint16_t)v));
    APPLY_NUM("dial_rgb565", 1, 65535,
              svc_config_set_face_dial_rgb565((uint16_t)v));

    APPLY_BOOL("micro_labels", svc_config_set_face_micro_labels(_b));
    APPLY_BOOL("iqamah_enable", svc_config_set_face_iqamah_enable(_b));
    APPLY_BOOL("pills_enable", svc_config_set_face_pills_enable(_b));
    APPLY_BOOL("jumuah_enable", svc_config_set_face_jumuah_enable(_b));
    APPLY_BOOL("weather_enable", svc_config_set_face_weather_enable(_b));
    APPLY_BOOL("lattice_enable", svc_config_set_face_lattice(_b));
    APPLY_BOOL("watermark_enable", svc_config_set_face_watermark(_b));

    /* The three string-valued contract fields. Each is validated by its setter
       (an unknown tone or dial mode is refused, not defaulted), so a typo is a
       400 rather than a silent reset. time_format also accepts the number 12 or
       24, because a hand-written client may not quote it. */
    {
        cJSON *tone = cJSON_GetObjectItem(root, "paper_tone");
        if (tone) {
            if (cJSON_IsString(tone) && tone->valuestring) {
                APPLY(svc_config_set_face_paper_tone(tone->valuestring));
            } else {
                ESP_LOGW(TAG, "rejected paper_tone: must be a string");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }

        cJSON *dmode = cJSON_GetObjectItem(root, "dial_mode");
        if (dmode) {
            if (cJSON_IsString(dmode) && dmode->valuestring) {
                APPLY(svc_config_set_face_dial_mode_name(dmode->valuestring));
            } else {
                ESP_LOGW(TAG, "rejected dial_mode: must be a string");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }

        cJSON *tfmt = cJSON_GetObjectItem(root, "time_format");
        if (tfmt) {
            double tv;

            if (cJSON_IsString(tfmt) && tfmt->valuestring) {
                if (strcmp(tfmt->valuestring, "12") == 0) {
                    APPLY(svc_config_set_face_time_format(12));
                } else if (strcmp(tfmt->valuestring, "24") == 0) {
                    APPLY(svc_config_set_face_time_format(24));
                } else {
                    ESP_LOGW(TAG, "rejected time_format: must be \"12\" or \"24\"");
                    if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
                }
            } else if (json_get_uint_range(tfmt, 12, 24, &tv)) {
                APPLY(svc_config_set_face_time_format((uint8_t)tv));
            } else {
                ESP_LOGW(TAG, "rejected time_format: not 12 or 24");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }

        cJSON *masjid = cJSON_GetObjectItem(root, "masjid_label");
        if (masjid) {
            if (cJSON_IsString(masjid) && masjid->valuestring) {
                APPLY(svc_config_set_face_masjid_label(masjid->valuestring));
            } else {
                ESP_LOGW(TAG, "rejected masjid_label: must be a string");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    {
        cJSON *face_wx = cJSON_GetObjectItem(root, "face_weather");
        if (face_wx) {
            if (cJSON_IsString(face_wx) && face_wx->valuestring) {
                APPLY(svc_config_set_face_weather(face_wx->valuestring));
            } else {
                ESP_LOGW(TAG, "rejected face_weather: must be a string");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    /* Custom POSIX timezone, e.g. "EST5EDT,M3.2.0,M11.1.0". svc_time owns
       both the value and its NVS key, so this is a pass-through to the same
       setter POST /api/config/preset uses -- not a new svc_config field.
       Applied here, before the recalculation below, so the fresh prayer
       times and the timetable are expressed in the new zone.

       Present-but-empty is rejected rather than ignored: svc_time refuses
       "" (libc would fall back to UTC), and the web UI omits the key when
       its box is empty, so an empty string can only come from a hand-written
       client. There is no POSIX syntax check here -- svc_time owns the value
       and picolibc is the parser, so a malformed string is stored and
       applied as given (the UI guards its own input). */
    cJSON *tz_item = cJSON_GetObjectItem(root, "timezone");
    if (tz_item) {
        if (cJSON_IsString(tz_item) && tz_item->valuestring
            && tz_item->valuestring[0] != '\0'
            && strlen(tz_item->valuestring) < SVC_TIME_TZ_MAX) {
            APPLY(svc_time_set_timezone_posix(tz_item->valuestring));
        } else {
            ESP_LOGW(TAG, "rejected timezone: must be a non-empty string < %d chars",
                     SVC_TIME_TZ_MAX);
            if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
        }
    }

    /* Night lamp (svc_led), Phase 3 web control. Order matters: the manual
       window is applied FIRST, because the svc_led_set_*() calls below each
       wake the automation task, and the task re-reads the whole config on the
       wake. Window-after-wakeup would let the task read the window it saw before
       the wake and then sleep up to 30 s (LED_WINDOW_TICK_MS) before noticing.

       Validation, all before any cast, following the rule already in force:
         led_mode        0..SVC_CONFIG_LED_MODE_COUNT-1 (an out-of-range mode
                         is rejected, never clamped into a different mode)
         led_color       1..0xFFFFFF (0 is not a colour: black is mode OFF)
         led_brightness  0..100 (0 is legal and physically means a dark lamp)
         led_manual_*    0..1439 minutes, and different from each other -- the
                         pair is validated by svc_config_set_led_manual_window()
         led_palette     exactly SVC_CONFIG_LED_PALETTE_COUNT entries, each
                         1..0xFFFFFF (0 rejected for the same reason as
                         led_color; a black entry would blank one segment)
         led_cycle_period_s  300..86400 seconds per full loop
       Writes go through svc_led_set_mode/_color/_brightness/_cycle_enable/
       _palette_entry/_cycle_period_s so a web write and a panel tap take the
       same path (they persist via svc_config and wake the task). The window has
       no svc_led setter -- svc_led only reads it -- so it goes straight to the
       svc_config setter, which is the accessor svc_led itself reads: still one
       source of truth. */
    {
        cJSON *on_it  = cJSON_GetObjectItem(root, "led_manual_on_min");
        cJSON *off_it = cJSON_GetObjectItem(root, "led_manual_off_min");
        if (on_it || off_it) {
            /* A client may legitimately send one half of the pair; the other
               is taken from the stored config so the window stays coherent.
               If only one half arrives and the snapshot cannot be read, the
               request is rejected rather than guessed. */
            svc_config_t cur;
            bool have_cur = (svc_config_get(&cur) == ESP_OK);
            uint16_t on_min  = have_cur ? cur.led_manual_on_min  : 0u;
            uint16_t off_min = have_cur ? cur.led_manual_off_min : 0u;
            bool ok = have_cur || (on_it && off_it);
            double v;

            if (on_it) {
                if (json_get_uint_range(on_it, 0, 1439, &v)) {
                    on_min = (uint16_t)v;
                } else {
                    ESP_LOGW(TAG, "rejected led_manual_on_min: not integral in [0,1439]");
                    ok = false;
                }
            }
            if (off_it) {
                if (json_get_uint_range(off_it, 0, 1439, &v)) {
                    off_min = (uint16_t)v;
                } else {
                    ESP_LOGW(TAG, "rejected led_manual_off_min: not integral in [0,1439]");
                    ok = false;
                }
            }
            if (ok) {
                APPLY(svc_config_set_led_manual_window(on_min, off_min));
            } else if (first_err == ESP_OK) {
                first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    APPLY_NUM("led_mode", 0, (double)(SVC_CONFIG_LED_MODE_COUNT - 1),
              svc_led_set_mode((svc_led_mode_t)v));
    APPLY_NUM("led_brightness", 0, 100,
              svc_led_set_brightness((uint8_t)v));

    /* Colour: one 0xRRGGBB integer, split here because the setter takes
       channels (there is no wrapping cast, so 0x1000000 could not slip in). */
    {
        cJSON *led_colour = cJSON_GetObjectItem(root, "led_color");
        if (led_colour) {
            double v;
            if (json_get_uint_range(led_colour, 1, 16777215.0, &v)) {
                uint32_t rgb = (uint32_t)v;
                APPLY(svc_led_set_color((uint8_t)(rgb >> 16),
                                        (uint8_t)(rgb >> 8),
                                        (uint8_t)rgb));
            } else {
                ESP_LOGW(TAG, "rejected led_color: not integral in [1,0xFFFFFF]");
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    /* Bool, like auto_brightness / night_lamp_enable above: a JSON bool, not a
       0/1 number, so a string or an out-of-range int is ignored rather than
       silently interpreted. */
    {
        cJSON *led_cycle = cJSON_GetObjectItem(root, "led_cycle_enable");
        if (cJSON_IsBool(led_cycle)) {
            APPLY(svc_led_set_cycle_enable(cJSON_IsTrue(led_cycle)));
        }
    }

    /* Palette (Phase 3): an array of exactly SVC_CONFIG_LED_PALETTE_COUNT
       integers, in loop order -- entry N lerps towards entry N+1 and the last
       one back to the first. The count is fixed geometry in svc_led, so a short
       or long array is rejected as a whole rather than partially applied: a
       half-updated palette would silently change the loop's shape. Each value is
       range-checked before the split into channels, so no component can wrap. */
    {
        cJSON *led_pal = cJSON_GetObjectItem(root, "led_palette");
        if (led_pal) {
            if (cJSON_IsArray(led_pal)
                && cJSON_GetArraySize(led_pal) == SVC_CONFIG_LED_PALETTE_COUNT) {
                for (int i = 0; i < SVC_CONFIG_LED_PALETTE_COUNT; i++) {
                    cJSON *item = cJSON_GetArrayItem(led_pal, i);
                    double v;

                    if (json_get_uint_range(item, 1, 16777215.0, &v)) {
                        uint32_t rgb = (uint32_t)v;

                        APPLY(svc_led_set_palette_entry((uint8_t)i,
                                                        (uint8_t)(rgb >> 16),
                                                        (uint8_t)(rgb >> 8),
                                                        (uint8_t)rgb));
                    } else {
                        ESP_LOGW(TAG, "rejected led_palette[%d]: not integral in [1,0xFFFFFF]", i);
                        if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
                    }
                }
            } else {
                ESP_LOGW(TAG, "rejected led_palette: must be an array of %d integers",
                         (int)SVC_CONFIG_LED_PALETTE_COUNT);
                if (first_err == ESP_OK) first_err = ESP_ERR_INVALID_ARG;
            }
        }
    }

    APPLY_NUM("led_cycle_period_s",
              (double)SVC_CONFIG_LED_CYCLE_PERIOD_MIN_S,
              (double)SVC_CONFIG_LED_CYCLE_PERIOD_MAX_S,
              svc_led_set_cycle_period_s((uint32_t)v));

    /* Touch orientation (svc_touch). Validation before the cast, same rule as
       everywhere above: the rotation is 0..3 quarter turns clockwise and a value
       outside that is rejected rather than masked (a silent "4" would become "no
       rotation at all"), and the mirrors are JSON bools so a string or an
       out-of-range int is ignored instead of being read as "mirrored".

       No recalculate() is needed for these: they do not move a prayer time. The
       unconditional recalculate at the end of this handler still runs, which is
       harmless -- it is the same path a night-lamp write takes. */
    APPLY_NUM("touch_rotation", 0, 3,
              svc_config_set_touch_rotation((uint8_t)v));
    {
        cJSON *mir_x = cJSON_GetObjectItem(root, "touch_mirror_x");
        if (cJSON_IsBool(mir_x)) {
            APPLY(svc_config_set_touch_mirror_x(cJSON_IsTrue(mir_x)));
        }

        cJSON *mir_y = cJSON_GetObjectItem(root, "touch_mirror_y");
        if (cJSON_IsBool(mir_y)) {
            APPLY(svc_config_set_touch_mirror_y(cJSON_IsTrue(mir_y)));
        }
    }

    cJSON_Delete(root);
    #undef APPLY_BOOL
    #undef APPLY_NUM
    #undef APPLY

    /* #128 (R7a): the setters above apply as they are parsed, so on a partial
       failure earlier fields are already persisted. A full validate-then-apply
       refactor is out of scope; instead, (a) always recalculate so the display
       reflects the actual persisted state, (b) return 400 (client error) rather
       than 500 (server error), and (c) surface partial_apply in the body so
       a client can distinguish "nothing applied" from "some applied, some
       rejected". */
    svc_prayer_engine_service_recalculate();
    if (first_err == ESP_OK) {
        httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    } else {
        ESP_LOGW(TAG, "config apply partial: first_err=%s",
                 esp_err_to_name(first_err));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        char err_body[96];
        snprintf(err_body, sizeof(err_body),
                 "{\"error\":\"partial_apply\",\"detail\":\"%s\"}",
                 esp_err_to_name(first_err));
        httpd_resp_sendstr(req, err_body);
    }
    return first_err;
}

/* POST /api/wifi */
static esp_err_t post_wifi_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    char *buf = read_body(req, 256, NULL);
    if (!buf) return ESP_FAIL;

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *ssid = cJSON_GetObjectItem(root, "ssid");
    cJSON *pass = cJSON_GetObjectItem(root, "password");
    esp_err_t err = ESP_FAIL;
    if (cJSON_IsString(ssid) && cJSON_IsString(pass)) {
        err = svc_network_set_credentials(ssid->valuestring, pass->valuestring);
    }
    cJSON_Delete(root);

    if (err == ESP_OK) {
        httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Failed to save credentials");
    }
    return err;
}

/* POST /api/reboot */
static esp_err_t post_reboot_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    ESP_LOGW(TAG, "Reboot requested via API");
    vTaskDelay(pdMS_TO_TICKS(500)); // Give time for HTTP response to send
    esp_restart();
    return ESP_OK;
}

/* POST /api/factory-reset
 *
 * Writes a one-shot factory-reset request to NVS and reboots. The actual
 * wipe (NVS erase + /storage partition erase) runs in boot_manager_init()
 * on the next boot, where all the provisioning code lives. That keeps the
 * reset logic in one place and avoids svc_http duplicating HAL/filesystem
 * work. #129 R3 changed the storage wipe from mount-and-format-if-needed
 * to a direct esp_partition_erase_range() so a cleanly-mountable FS is
 * still erased.
 *
 * SECURITY: like every other state-changing endpoint, this handler calls
 * require_auth() first, so a request needs
 * X-Chronolink-Auth: Bearer <device token>. That closes the CSRF path
 * from a browser page on the same WiFi. The only unauthenticated path is
 * provisioning_exempt(), which covers the commissioning endpoints
 * (/api/wifi, /api/config, /api/timetable, /api/reboot) -- never this one,
 * and only while the WPA2 provisioning AP is up, i.e. after the installer has
 * joined it with the per-entry passphrase shown on the panel. */
static esp_err_t post_factory_reset_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NAMESPACE_BOOT_REQUEST, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open(boot_req) failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "NVS unavailable");
        return ESP_FAIL;
    }

    err = nvs_set_u8(h, NVS_KEY_BOOT_REQUEST, NVS_BOOT_REQUEST_FACTORY_RESET);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to store boot request: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Failed to store request");
        return ESP_FAIL;
    }

    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    ESP_LOGW(TAG, "Factory reset requested via API; rebooting");
    vTaskDelay(pdMS_TO_TICKS(500));  /* let the HTTP response flush */
    esp_restart();
    return ESP_OK;
}

/* POST /api/ota
 *
 * Raw-body firmware uploader. Streams a .bin from the request body to
 * the inactive OTA slot in OTA_CHUNK_SIZE chunks, verifies the image via
 * esp_ota_end(), points the bootloader at the new slot, and reboots. On
 * any failure calls esp_ota_abort() and leaves the running image
 * untouched.
 *
 * Security: two checks, in order.
 *
 *   1. require_auth() demands X-Chronolink-Auth: Bearer <device token>.
 *      The device token lives in NVS, is printed once at first boot, and
 *      is NOT visible in the firmware binary. This closes the CSRF path
 *      from any browser on the same WiFi.
 *   2. X-OTA-Token must match the compile-time OTA_SHARED_TOKEN. That
 *      shared secret is visible in the binary, so it is defence in depth
 *      behind the device token, not the primary gate.
 *
 * Step 0 additionally refuses OTA entirely while OTA_SHARED_TOKEN is
 * still the shipped default ("change-me-before-flashing").
 *
 * Rollback safety: relies on PR 4.6. If the new image crashes before
 * the running image marks itself valid at the end of app_main() (see
 * main/main.c, #129 R2), the bootloader reverts to the current slot on
 * the next reset. The build-time #error in this file guarantees
 * rollback is enabled. */
static esp_err_t post_ota_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    /* 0. Refuse OTA entirely while the shared token is still the shipped
       default. The compile-time default is in the public source tree, so it
       offers no protection; enabling OTA on a default token would let any
       LAN client flash arbitrary firmware. The installer must set a real
       token via -DOTA_SHARED_TOKEN=... at build time. */
    if (strcmp(OTA_SHARED_TOKEN, "change-me-before-flashing") == 0) {
        httpd_resp_set_status(req, "403 Forbidden");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"error\":\"ota_disabled\"}");
        ESP_LOGW(TAG, "OTA rejected: shared token still set to default");
        return ESP_FAIL;
    }

    /* 1. Token check (constant-time-ish strcmp; fine for this threat model) */
    char token_buf[64];
    if (httpd_req_get_hdr_value_str(req, "X-OTA-Token", token_buf, sizeof(token_buf)) != ESP_OK
        || strcmp(token_buf, OTA_SHARED_TOKEN) != 0) {
        httpd_resp_send_err(req, HTTPD_401_UNAUTHORIZED, "Bad or missing X-OTA-Token");
        ESP_LOGW(TAG, "OTA rejected: bad or missing token");
        return ESP_FAIL;
    }

    /* 2. Content-Length sanity */
    if (req->content_len <= 0) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Empty body");
        return ESP_FAIL;
    }

    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    if (!next) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA slot");
        return ESP_FAIL;
    }
    if ((uint32_t)req->content_len > next->size) {
        ESP_LOGW(TAG, "OTA rejected: content_len=%d > slot size=%lu",
                 (int)req->content_len, (unsigned long)next->size);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Image larger than OTA slot");
        return ESP_FAIL;
    }

    /* 3. Begin (sequential writes: no whole-image buffering) */
    esp_ota_handle_t handle = 0;
    esp_err_t err = esp_ota_begin(next, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");
        return ESP_FAIL;
    }

    /* 4. Stream: recv -> write in OTA_CHUNK_SIZE chunks */
    char *buf = malloc(OTA_CHUNK_SIZE);
    if (!buf) {
        esp_ota_abort(handle);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
        return ESP_FAIL;
    }

    int remaining = req->content_len;
    int total_written = 0;
    err = ESP_OK;

    int consecutive_timeouts = 0;
    while (remaining > 0) {
        int to_recv = (remaining < OTA_CHUNK_SIZE) ? remaining : OTA_CHUNK_SIZE;
        int received = httpd_req_recv(req, buf, to_recv);
        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++consecutive_timeouts >= OTA_MAX_CONSECUTIVE_TIMEOUTS) {
                ESP_LOGW(TAG, "OTA aborted: client stalled for %d consecutive recvs",
                         consecutive_timeouts);
                err = ESP_ERR_TIMEOUT;
                break;
            }
            continue;
        }
        consecutive_timeouts = 0;
        if (received < 0) {
            ESP_LOGE(TAG, "httpd_req_recv failed: %d", received);
            err = ESP_FAIL;
            break;
        }
        if (received == 0) {
            ESP_LOGE(TAG, "OTA: peer closed early at %d/%d bytes",
                     total_written, (int)req->content_len);
            err = ESP_FAIL;
            break;
        }
        err = esp_ota_write(handle, buf, (size_t)received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed at %d/%d: %s",
                     total_written, (int)req->content_len, esp_err_to_name(err));
            break;
        }
        remaining -= received;
        total_written += received;
        if ((total_written % (OTA_CHUNK_SIZE * 8)) == 0) {
            ESP_LOGI(TAG, "OTA progress: %d / %d bytes",
                     total_written, (int)req->content_len);
        }
    }
    free(buf);

    if (err != ESP_OK || remaining != 0) {
        esp_ota_abort(handle);
        if (err == ESP_ERR_TIMEOUT) {
            httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT,
                                "OTA upload timed out");
        } else {
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                                "Upload failed");
        }
        return ESP_FAIL;
    }

    /* 5. End: verifies image magic and app descriptor checksum */
    err = esp_ota_end(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed (invalid image?): %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Image invalid");
        return ESP_FAIL;
    }

    /* 6. Point the bootloader at the new slot */
    err = esp_ota_set_boot_partition(next);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot failed");
        return ESP_FAIL;
    }

    /* 7. Respond, wait for the response to flush, reboot */
    char resp[64];
    snprintf(resp, sizeof(resp), "{\"status\":\"ok\",\"bytes\":%d}", total_written);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, resp);

    ESP_LOGW(TAG, "OTA complete: %d bytes written to %s, rebooting",
             total_written, next->label);
    vTaskDelay(pdMS_TO_TICKS(500));  /* let the HTTP response flush */
    esp_restart();
    return ESP_OK;
}

/* GET /api/prayers */
static esp_err_t get_prayers_handler(httpd_req_t *req)
{
#if HTTP_TRACE_ENABLED
    int64_t t0_us = esp_timer_get_time();   /* req_trace(), top of this file */
#endif

    svc_prayer_engine_times_t times = {0};
    esp_err_t err = svc_prayer_engine_service_get_times(&times);
    
    cJSON *root = cJSON_CreateObject();
    if (err == ESP_OK && times.valid) {
        cJSON_AddBoolToObject(root, "valid", true);
        cJSON_AddNumberToObject(root, "season", times.season);
        cJSON_AddNumberToObject(root, "source", times.source);

        /* Nested three-tier shape (new in 5.1a): astronomical / adhan /
           jamat / auxiliary / ramadan. Consumers read finished values;
           no offset math in the UI. */

        cJSON *ast = cJSON_AddObjectToObject(root, "astronomical");
        cJSON_AddNumberToObject(ast, "fajr_sec",    times.astronomical_fajr_sec);
        cJSON_AddNumberToObject(ast, "dhuhr_sec",   times.astronomical_dhuhr_sec);
        cJSON_AddNumberToObject(ast, "asr_sec",     times.astronomical_asr_sec);
        cJSON_AddNumberToObject(ast, "maghrib_sec", times.astronomical_maghrib_sec);
        cJSON_AddNumberToObject(ast, "isha_sec",    times.astronomical_isha_sec);

        cJSON *adhan = cJSON_AddObjectToObject(root, "adhan");
        cJSON_AddNumberToObject(adhan, "fajr_sec",    times.fajr_sec);
        cJSON_AddNumberToObject(adhan, "dhuhr_sec",   times.dhuhr_sec);
        cJSON_AddNumberToObject(adhan, "asr_sec",     times.asr_sec);
        cJSON_AddNumberToObject(adhan, "maghrib_sec", times.maghrib_sec);
        cJSON_AddNumberToObject(adhan, "isha_sec",    times.isha_sec);

        cJSON *jamat = cJSON_AddObjectToObject(root, "jamat");
        cJSON *jamat_today    = cJSON_AddArrayToObject(jamat, "today_sec");
        cJSON *jamat_tomorrow = cJSON_AddArrayToObject(jamat, "tomorrow_sec");
        for (int p = 0; p < SVC_CONFIG_PRAYER_COUNT; p++) {
            cJSON_AddItemToArray(jamat_today,
                times.jamat_sec[p] == UINT32_MAX
                    ? cJSON_CreateNull()
                    : cJSON_CreateNumber(times.jamat_sec[p]));
            cJSON_AddItemToArray(jamat_tomorrow,
                times.jamat_tomorrow_sec[p] == UINT32_MAX
                    ? cJSON_CreateNull()
                    : cJSON_CreateNumber(times.jamat_tomorrow_sec[p]));
        }

        cJSON *aux = cJSON_AddObjectToObject(root, "auxiliary");
        cJSON_AddNumberToObject(aux, "sunrise_sec",     times.sunrise_sec);
        cJSON_AddNumberToObject(aux, "sunset_sec",      times.sunset_sec);
        cJSON_AddNumberToObject(aux, "midnight_sec",    times.midnight_sec);
        cJSON_AddNumberToObject(aux, "zawal_start_sec", times.zawal_start_sec);
        cJSON_AddNumberToObject(aux, "asr_yellow_sec",  times.asr_yellow_sec);

        cJSON *ram = cJSON_AddObjectToObject(root, "ramadan");
        cJSON_AddNumberToObject(ram, "sehri_end_sec", times.sehri_end_sec);
        cJSON_AddNumberToObject(ram, "iftar_sec",     times.iftar_sec);

        cJSON *hijri = cJSON_AddObjectToObject(root, "hijri");
        cJSON_AddNumberToObject(hijri, "year",       times.hijri_year);
        cJSON_AddNumberToObject(hijri, "month",      times.hijri_month);
        cJSON_AddNumberToObject(hijri, "day",        times.hijri_day);
        cJSON_AddStringToObject(hijri, "month_name", times.hijri_month_name);

        /* Flat aliases for backward compatibility with pre-5.1a
           consumers. */
        cJSON_AddNumberToObject(root, "fajr_sec",         times.fajr_sec);
        cJSON_AddNumberToObject(root, "sunrise_sec",      times.sunrise_sec);
        cJSON_AddNumberToObject(root, "dhuhr_sec",        times.dhuhr_sec);
        cJSON_AddNumberToObject(root, "asr_sec",          times.asr_sec);
        cJSON_AddNumberToObject(root, "maghrib_sec",      times.maghrib_sec);
        cJSON_AddNumberToObject(root, "isha_sec",         times.isha_sec);
        cJSON_AddNumberToObject(root, "sehri_end_sec",    times.sehri_end_sec);
        cJSON_AddNumberToObject(root, "iftar_sec",        times.iftar_sec);

        cJSON *flat_jamat = cJSON_AddArrayToObject(root, "jamat_sec");
        cJSON *flat_jamat_tm = cJSON_AddArrayToObject(root, "jamat_tomorrow_sec");
        for (int p = 0; p < SVC_CONFIG_PRAYER_COUNT; p++) {
            cJSON_AddItemToArray(flat_jamat,
                times.jamat_sec[p] == UINT32_MAX
                    ? cJSON_CreateNull()
                    : cJSON_CreateNumber(times.jamat_sec[p]));
            cJSON_AddItemToArray(flat_jamat_tm,
                times.jamat_tomorrow_sec[p] == UINT32_MAX
                    ? cJSON_CreateNull()
                    : cJSON_CreateNumber(times.jamat_tomorrow_sec[p]));
        }
    } else {
        cJSON_AddBoolToObject(root, "valid", false);
    }

    size_t body_len = 0;
#if HTTP_TRACE_ENABLED
    int64_t t_send_us = esp_timer_get_time();
#endif
    esp_err_t ret = send_json_len(req, root, &body_len);
    cJSON_Delete(root);
#if HTTP_TRACE_ENABLED
    req_trace("/api/prayers", req, t0_us, t_send_us, body_len, ret);
#endif
    return ret;
}

/* POST /api/config/preset
 *
 * Body: {"preset": 0} for UK, {"preset": 1} for Pakistan,
 *       {"preset": 2} for UK (Moonsighting).
 * Applies the preset then triggers an immediate recalculation. */
static esp_err_t post_preset_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    esp_err_t ovr_err = require_timetable_override_if_needed(req);
    if (ovr_err != ESP_OK) return ovr_err;

    char *buf = read_body(req, 128, NULL);
    if (!buf) return ESP_FAIL;

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_FAIL;
    }

    cJSON *preset = cJSON_GetObjectItem(root, "preset");
    esp_err_t err = ESP_ERR_INVALID_ARG;
    /* #128 (R7b): reject non-integral (1.5) and out-of-range before the
       enum cast; the previous valueint path silently truncated 1.5 -> 1.
       The upper bound tracks SVC_CONFIG_PRESET_COUNT automatically, so
       adding a city needs no change here. */
    double preset_v = 0.0;
    if (json_get_uint_range(preset, 0,
                            (double)(SVC_CONFIG_PRESET_COUNT - 1), &preset_v)) {
        err = svc_config_apply_preset((svc_config_preset_t)(int)preset_v);
    }
    cJSON_Delete(root);

    if (err == ESP_OK) {
        /* #132 (R4): apply the preset's timezone BEFORE recalculating,
           so the fresh prayer times and the timetable are expressed in
           the new zone. svc_time owns TZ persistence; this call live-
           applies and persists. Best-effort: the preset itself already
           succeeded, and svc_time_set_timezone_posix() logs internally
           on failure. */
        const char *preset_tz =
            svc_config_preset_timezone((svc_config_preset_t)(int)preset_v);
        if (preset_tz) {
            (void)svc_time_set_timezone_posix(preset_tz);
        }
        svc_prayer_engine_service_recalculate();
        httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid preset");
    }
    return err;
}

/* GET /api/timetable -- metadata only */
static esp_err_t get_timetable_handler(httpd_req_t *req)
{
#if HTTP_TRACE_ENABLED
    int64_t t0_us = esp_timer_get_time();   /* req_trace(), top of this file */
#endif

    svc_timetable_metadata_t meta = {0};
    svc_timetable_get_metadata(&meta);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "present", meta.file_present);
    cJSON_AddNumberToObject(root, "source", meta.source);
    cJSON_AddNumberToObject(root, "year", meta.year);
    cJSON_AddNumberToObject(root, "day_count", meta.day_count);
    cJSON_AddStringToObject(root, "generated_at", meta.generated_at);
    cJSON_AddBoolToObject(root, "jamat_included", meta.jamat_included);
    cJSON_AddBoolToObject(root, "partial", meta.partial);
    cJSON_AddBoolToObject(root, "regenerating", svc_prayer_engine_service_is_regenerating());

    size_t body_len = 0;
#if HTTP_TRACE_ENABLED
    int64_t t_send_us = esp_timer_get_time();
#endif
    esp_err_t err = send_json_len(req, root, &body_len);
    cJSON_Delete(root);
#if HTTP_TRACE_ENABLED
    req_trace("/api/timetable", req, t0_us, t_send_us, body_len, err);
#endif
    return err;
}

/* POST /api/timetable/regenerate */
static esp_err_t post_timetable_regen_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    esp_err_t err = svc_timetable_generate_full_year();
    if (err == ESP_OK) {
        svc_prayer_engine_service_recalculate();
        httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    } else {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR,
                            "Regeneration failed");
    }
    return err;
}

/* DELETE /api/timetable */
static esp_err_t delete_timetable_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    esp_err_t err = svc_timetable_delete();
    if (err == ESP_OK) {
        svc_prayer_engine_service_recalculate();
        httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    } else {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Delete failed");
    }
    return err;
}

/* POST /api/timetable -- upload user file */
static esp_err_t post_timetable_upload_handler(httpd_req_t *req)
{
    if (!require_auth(req)) return ESP_FAIL;

    if (req->content_len <= 0 || req->content_len > 128 * 1024) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing or too-large body");
        return ESP_FAIL;
    }

    /* Serialise against the background regenerator and the manual regenerate
       endpoint. Without this, an upload that lands mid-regen can be silently
       overwritten when the regenerator finally renames its own temp file
       into place. Timed out -> 503, caller can retry. */
    if (svc_timetable_acquire_writer() != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_sendstr(req, "Timetable busy; retry");
        return ESP_FAIL;
    }

    esp_err_t result = ESP_FAIL;

    FILE *f = fopen(SVC_TIMETABLE_UPLOAD_TMP, "w");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Cannot open file");
        goto done;
    }

    char *buf = malloc(4096);
    if (!buf) {
        fclose(f); remove(SVC_TIMETABLE_UPLOAD_TMP);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory");
        goto done;
    }

    int remaining = req->content_len;
    int consecutive_timeouts = 0;
    bool upload_failed = false;
    while (remaining > 0) {
        int to_recv = remaining < 4096 ? remaining : 4096;
        int received = httpd_req_recv(req, buf, to_recv);
        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++consecutive_timeouts >= UPLOAD_MAX_CONSECUTIVE_TIMEOUTS) {
                ESP_LOGW(TAG, "upload aborted: client stalled for %d consecutive recvs",
                         consecutive_timeouts);
                free(buf); fclose(f); remove(SVC_TIMETABLE_UPLOAD_TMP);
                httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "Upload timed out");
                goto done;
            }
            continue;
        }
        consecutive_timeouts = 0;
        if (received < 0) {
            free(buf); fclose(f); remove(SVC_TIMETABLE_UPLOAD_TMP);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Recv failed");
            goto done;
        }
        if (received == 0) {
            /* Peer closed early. content_len said more was coming. */
            upload_failed = true;
            break;
        }
        size_t written = fwrite(buf, 1, (size_t)received, f);
        if (written != (size_t)received) {
            ESP_LOGE(TAG, "upload: fwrite short (%u of %d) -- disk full?",
                     (unsigned)written, received);
            free(buf); fclose(f); remove(SVC_TIMETABLE_UPLOAD_TMP);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Write failed");
            goto done;
        }
        remaining -= received;
    }

    if (upload_failed) {
        free(buf); fclose(f); remove(SVC_TIMETABLE_UPLOAD_TMP);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Upload short");
        goto done;
    }
    free(buf);
    fflush(f); fsync(fileno(f)); fclose(f);

    /* Validate the candidate file BEFORE replacing the live one. The
       validator parses the tmp file into private temporaries, so a bad file
       cannot corrupt the running state. A rejected upload leaves
       SVC_TIMETABLE_PATH untouched. */
    esp_err_t v_err = svc_timetable_validate(SVC_TIMETABLE_UPLOAD_TMP);
    if (v_err != ESP_OK) {
        remove(SVC_TIMETABLE_UPLOAD_TMP);
        const char *msg =
            (v_err == ESP_ERR_INVALID_VERSION)   ? "Unsupported schema_version"
          : (v_err == ESP_ERR_INVALID_RESPONSE)  ? "Malformed timetable JSON"
          : (v_err == ESP_ERR_INVALID_ARG)       ? "Bad upload path"
          :                                        "Timetable validation failed";
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, msg);
        goto done;
    }

    if (rename(SVC_TIMETABLE_UPLOAD_TMP, SVC_TIMETABLE_PATH) != 0) {
        static const char *BAK = "/storage/timetable.bak";
        remove(BAK);
        bool have_backup = (rename(SVC_TIMETABLE_PATH, BAK) == 0);
        if (rename(SVC_TIMETABLE_UPLOAD_TMP, SVC_TIMETABLE_PATH) != 0) {
            if (have_backup) {
                (void)rename(BAK, SVC_TIMETABLE_PATH);
            }
            remove(SVC_TIMETABLE_UPLOAD_TMP);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Rename failed");
            goto done;
        }
        if (have_backup) {
            remove(BAK);
        }
    }

    svc_timetable_reload();
    svc_prayer_engine_service_recalculate();
    httpd_resp_sendstr(req, "{\"status\":\"ok\"}");
    result = ESP_OK;

done:
    svc_timetable_release_writer();
    return result;
}

#if defined(CONFIG_CHRONOLINK_TEST_HOOKS) || defined(CHRONOLINK_TEST_HOOKS)
/* ------------------------------------------------------------------ */
/* Test hooks -- compiled only when CHRONOLINK_TEST_HOOKS is defined, */
/* i.e. [env:single_mcu_test] and [env:single_mcu_rig_test].          */
/* ------------------------------------------------------------------ */

/* svc_time's own limit is SVC_TIME_NTP_HOST_MAX (64) but that macro is
 * private to svc_time.c; anything at or above 64 is rejected by
 * svc_time_set_ntp_server() with ESP_ERR_INVALID_ARG, reported as a 500. */
#define DEBUG_NTP_HOST_MAX   64
#define DEBUG_NTP_QUERY_MAX  160

/* GET /debug/ntp?host=<ip-or-hostname>
 *
 * Test-harness hook (test_harness/): point NTP slot 0 at the PC running the
 * mock NTP server and force one sync, so a scenario can drag the device to an
 * arbitrary date in seconds. The production env does not define
 * -DCHRONOLINK_TEST_HOOKS=1, so neither this handler nor the "/debug/ntp"
 * string exist in that image (verify with `strings ... | findstr debug/ntp`).
 *
 * Unauthenticated on purpose: the harness runs on a closed LAN. Never ship.
 *
 * AM7: svc_time_set_ntp_server() persists slot 0 to NVS. svc_time offers no
 * transient setter, so the write is accepted; restore with
 * `pio run -e single_mcu -t erase` or by pointing slot 0 back at a pool host
 * through this same endpoint.
 *
 * AM8 / AM10: svc_time_sync_ntp_once() blocks in this task for up to
 * SVC_TIME_SYNC_WAIT_MS (10 s). Clients must allow a timeout above that;
 * device_controller.py uses 15 s.
 */
static esp_err_t get_debug_ntp_handler(httpd_req_t *req)
{
    char query[DEBUG_NTP_QUERY_MAX];
    char host[DEBUG_NTP_HOST_MAX];
    char body[192];
    time_t epoch = 0;
    esp_err_t err;

    err = httpd_req_get_url_query_str(req, query, sizeof(query));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "debug/ntp: no query string: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"missing_query\"}");
        return ESP_OK;
    }

    err = httpd_query_key_value(query, "host", host, sizeof(host));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "debug/ntp: no host parameter: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"missing_host\"}");
        return ESP_OK;
    }

    /* httpd_query_key_value() does not URL-decode. The harness sends a plain
     * host or dotted-quad address, so a '%' means the caller assumed
     * decoding -- reject it instead of handing svc_time a mangled host. */
    if (host[0] == '\0' || strchr(host, '%') != NULL) {
        ESP_LOGW(TAG, "debug/ntp: rejected host '%.*s'", (int)sizeof(host), host);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"bad_host\"}");
        return ESP_OK;
    }

    /* CR harness-fix (Session B): optional config seed via lat / lon /
     * method query params. All three or none. When present, the seed is
     * applied BEFORE the NTP sync below, so the prayer-times cache is
     * rebuilt with the new location/method before /api/prayers is served
     * to the harness. That makes the /debug/ntp contract deterministic:
     * after a 200 response, /api/prayers reflects the freshly seeded
     * config.
     *
     * The extended query is ~115 chars worst case (64-char host, ±180°
     * lon, 1-digit method, all separators). DEBUG_NTP_QUERY_MAX is 160
     * (bumped in 1a) which gives plenty of headroom. */
    char param_buf[32];
    bool have_lat    = (httpd_query_key_value(query, "lat",    param_buf, sizeof(param_buf)) == ESP_OK);
    bool have_lon    = (httpd_query_key_value(query, "lon",    param_buf, sizeof(param_buf)) == ESP_OK);
    bool have_method = (httpd_query_key_value(query, "method", param_buf, sizeof(param_buf)) == ESP_OK);
    bool seed_config = false;
    double seed_lat  = 0.0;
    double seed_lon  = 0.0;
    int    seed_method = 0;

    if (have_lat || have_lon || have_method) {
        if (!(have_lat && have_lon && have_method)) {
            ESP_LOGW(TAG, "debug/ntp: partial config (lat=%d lon=%d method=%d)",
                     (int)have_lat, (int)have_lon, (int)have_method);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"partial_config\"}");
            return ESP_OK;
        }

        char *end = NULL;
        (void)httpd_query_key_value(query, "lat", param_buf, sizeof(param_buf));
        seed_lat = strtod(param_buf, &end);
        if (end == param_buf || *end != '\0' ||
            !(seed_lat >= -90.0 && seed_lat <= 90.0)) {
            ESP_LOGW(TAG, "debug/ntp: rejected lat '%s'", param_buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"bad_lat\"}");
            return ESP_OK;
        }

        end = NULL;
        (void)httpd_query_key_value(query, "lon", param_buf, sizeof(param_buf));
        seed_lon = strtod(param_buf, &end);
        if (end == param_buf || *end != '\0' ||
            !(seed_lon >= -180.0 && seed_lon <= 180.0)) {
            ESP_LOGW(TAG, "debug/ntp: rejected lon '%s'", param_buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"bad_lon\"}");
            return ESP_OK;
        }

        end = NULL;
        (void)httpd_query_key_value(query, "method", param_buf, sizeof(param_buf));
        long m = strtol(param_buf, &end, 10);
        if (end == param_buf || *end != '\0' ||
            m < 0 || m >= (long)SVC_CONFIG_METHOD_COUNT) {
            ESP_LOGW(TAG, "debug/ntp: rejected method '%s'", param_buf);
            httpd_resp_set_status(req, "400 Bad Request");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"bad_method\"}");
            return ESP_OK;
        }
        seed_method = (int)m;

        esp_err_t loc_err  = svc_config_set_location(seed_lat, seed_lon);
        esp_err_t meth_err = svc_config_set_method((svc_config_method_t)seed_method);
        if (loc_err != ESP_OK && loc_err != ESP_ERR_NVS_NOT_INITIALIZED) {
            ESP_LOGE(TAG, "debug/ntp: set_location failed: %s",
                     esp_err_to_name(loc_err));
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"set_location_failed\"}");
            return ESP_OK;
        }
        if (meth_err != ESP_OK && meth_err != ESP_ERR_NVS_NOT_INITIALIZED) {
            ESP_LOGE(TAG, "debug/ntp: set_method failed: %s",
                     esp_err_to_name(meth_err));
            httpd_resp_set_status(req, "500 Internal Server Error");
            httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"set_method_failed\"}");
            return ESP_OK;
        }
        seed_config = true;
        ESP_LOGW(TAG, "debug/ntp: TEST HOOK -- config seeded lat=%.6f lon=%.6f method=%d",
                 seed_lat, seed_lon, seed_method);
    }

    ESP_LOGW(TAG, "debug/ntp: TEST HOOK -- NTP slot 0 -> '%s'", host);

    err = svc_time_set_ntp_server(0, host);
    if (err == ESP_ERR_NVS_NOT_INITIALIZED) {
        /* RAM slot 0 is live but the value will not survive a reboot. */
        ESP_LOGE(TAG, "debug/ntp: NVS unavailable, '%s' not persisted", host);
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"nvs_unavailable\"}");
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "debug/ntp: svc_time_set_ntp_server failed: %s",
                 esp_err_to_name(err));
        snprintf(body, sizeof(body),
                 "{\"status\":\"error\",\"reason\":\"set_ntp_server_failed\",\"detail\":\"%s\"}",
                 esp_err_to_name(err));
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, body);
        return ESP_OK;
    }

    err = svc_time_sync_ntp_once();
    if (err == ESP_ERR_NOT_FINISHED) {
        /* #130 R9c follow-up: the previous sync is still fresh (<60 s), so
           svc_time_sync_ntp_once() returned ESP_ERR_NOT_FINISHED instead of
           running. The HIL harness hits this on every scenario (set_ntp_host
           runs right after the auto post-DHCP sync); a 500 here aborts the
           run. Report the skip honestly with a 200 so the harness can tell
           "skipped, clock already fresh" from a real failure. */
        (void)svc_time_get_epoch(&epoch);
        ESP_LOGI(TAG, "debug/ntp: sync skipped, previous sync still fresh");
        if (seed_config) {
            svc_prayer_engine_service_recalculate();
        }
        snprintf(body, sizeof(body),
                 "{\"status\":\"skipped\",\"host\":\"%s\",\"reason\":\"fresh\",\"epoch\":%lld%s}",
                 host, (long long)epoch,
                 seed_config ? ",\"config_seeded\":true" : "");
        httpd_resp_set_status(req, "200 OK");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, body);
        return ESP_OK;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "debug/ntp: svc_time_sync_ntp_once failed: %s",
                 esp_err_to_name(err));
        snprintf(body, sizeof(body),
                 "{\"status\":\"error\",\"reason\":\"sync_failed\",\"detail\":\"%s\"}",
                 esp_err_to_name(err));
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, body);
        return ESP_OK;
    }

    (void)svc_time_get_epoch(&epoch);
    ESP_LOGI(TAG, "debug/ntp: synced from '%s', epoch %lld", host, (long long)epoch);
    if (seed_config) {
        svc_prayer_engine_service_recalculate();
    }
    snprintf(body, sizeof(body),
             "{\"status\":\"ok\",\"host\":\"%s\",\"epoch\":%lld%s}",
             host, (long long)epoch,
             seed_config ? ",\"config_seeded\":true" : "");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

#include "event_bus.h"    /* EVENT_PRAYER_TIME_REACHED, event_init_payload   */
#include "time_events.h"  /* prayer_time_event_t, PRAYER_KIND_ADHAN          */

/* GET /debug/audio?prayer=<id>
 *
 * Test-harness hook: publish a synthetic EVENT_PRAYER_TIME_REACHED for the
 * given prayer id, so the adhan path -- and every forced-failure row in
 * docs/audio-adhan-design.md section 8 -- can be exercised on demand.
 * Nothing else can trigger it: svc_scheduler fires at most once per prayer per
 * day behind an epoch guard, so in practice an adhan cannot be observed
 * without waiting for a real prayer time.
 *
 * Gated exactly like /debug/ntp. The production env (env:single_mcu) does not
 * define CHRONOLINK_TEST_HOOKS, so neither this handler nor the
 * "debug/audio" string exists in that image -- verify with
 * `strings <elf> | findstr debug/audio` (CI does the same for debug/ntp).
 *
 * Unauthenticated on purpose: the harness runs on a closed LAN. Never ship.
 *
 * The hook only DELIVERS the event. Every policy decision stays in svc_audio:
 * adhan_mode OFF, a missing asset and a busy device are all handled there, and
 * a 200 here means "the kernel accepted the event", not "audio played".
 */
static esp_err_t get_debug_audio_handler(httpd_req_t *req)
{
    char query[64];
    char idbuf[8];
    char body[96];
    char *end = NULL;
    prayer_time_event_t ev;
    event_t out;
    time_t epoch = 0;
    esp_err_t err;
    long id;

    err = httpd_req_get_url_query_str(req, query, sizeof(query));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "debug/audio: no query string: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"missing_query\"}");
        return ESP_OK;
    }

    err = httpd_query_key_value(query, "prayer", idbuf, sizeof(idbuf));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "debug/audio: no prayer parameter: %s",
                 esp_err_to_name(err));
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"missing_prayer\"}");
        return ESP_OK;
    }

    /* strtol, not atoi: "3abc" and an empty value are rejected instead of
       being silently read as 3 and 0 -- the same rule the JSON numeric fields
       follow in the config handlers. */
    id = strtol(idbuf, &end, 10);
    if (end == idbuf || *end != '\0' || id < 0 ||
        id >= (long)SVC_CONFIG_PRAYER_COUNT) {
        ESP_LOGW(TAG, "debug/audio: rejected prayer '%s'", idbuf);
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"bad_prayer\"}");
        return ESP_OK;
    }

    (void)svc_time_get_epoch(&epoch);

    memset(&ev, 0, sizeof(ev));
    ev.prayer_id       = (uint8_t)id;
    ev.kind            = (uint8_t)PRAYER_KIND_ADHAN;
    ev.scheduled_epoch = (int64_t)epoch;

    event_init_payload(&out, EVENT_PRAYER_TIME_REACHED, &ev, sizeof(ev));

    ESP_LOGW(TAG, "debug/audio: TEST HOOK -- synthetic adhan, prayer %ld "
                  "(epoch %lld)", id, (long long)ev.scheduled_epoch);

    if (!event_bus_publish_checked(&out)) {
        ESP_LOGE(TAG, "debug/audio: the event queue rejected the event");
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_sendstr(req, "{\"status\":\"error\",\"reason\":\"publish_failed\"}");
        return ESP_OK;
    }

    snprintf(body, sizeof(body),
             "{\"status\":\"ok\",\"prayer\":%ld,\"epoch\":%lld}",
             id, (long long)ev.scheduled_epoch);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

#include "freertos/FreeRTOS.h"   /* vTaskDelay: the bounded quiesce poll */
#include "freertos/task.h"
#include "display_api.h"         /* display_get_width/height for the gfx probe */
#include "hil_display_diag.h"    /* hil_display_diag_*: the HIL panel probes */

#define DEBUG_PANEL_QUERY_MAX    96
#define DEBUG_PANEL_ACTION_MAX   16
#define DEBUG_PANEL_OPERAND_MAX  16
/* Bound on the wait for the display pump's pause acknowledgement (see the
   quiesce block in the handler). The pump acks from a stop point, so a loaded
   one answers within one command -- ~125 ms worst case, a full-panel fill at
   20 MHz -- and an already parked one on the first poll. 500 ms is that bound
   with room for a command still in flight, polled every 10 ms so a parked pump
   costs one step. File-scope constants, not Kconfig: this is a test-hook
   diagnostic, not a product setting. */
#define DEBUG_PANEL_ACK_TIMEOUT_MS  500
#define DEBUG_PANEL_ACK_STEP_MS      10

static const char *debug_panel_hal_status_name(hal_status_t st)
{
    switch (st) {
    case HAL_OK:       return "HAL_OK";
    case HAL_ERR_INIT: return "HAL_ERR_INIT";
    case HAL_ERR_BUS:  return "HAL_ERR_BUS";
    case HAL_ERR_DEV:  return "HAL_ERR_DEV";
    default:           return "HAL_ERR_UNKNOWN";
    }
}

/* Colours are named, not numeric: the bench types a word, and the whole point
   of the fill probes is that the operator can see which one lit the panel. */
static bool debug_panel_parse_color(const char *name, uint32_t *out)
{
    static const struct { const char *name; uint32_t rgb; } kColors[] = {
        { "red",   0xFF0000u },
        { "green", 0x00FF00u },
        { "blue",  0x0000FFu },
        { "white", 0xFFFFFFu },
        { "black", 0x000000u },
    };
    for (size_t i = 0; i < sizeof(kColors) / sizeof(kColors[0]); i++) {
        if (strcmp(name, kColors[i].name) == 0) {
            *out = kColors[i].rgb;
            return true;
        }
    }
    return false;
}

static esp_err_t debug_panel_bad_request(httpd_req_t *req, const char *reason)
{
    char body[160];
    snprintf(body, sizeof(body),
             "{\"status\":\"error\",\"reason\":\"%s\",\"paused\":%s,\"quiesced\":%s}",
             reason, hil_display_diag_paused() ? "true" : "false",
             hil_display_diag_pause_acked() ? "true" : "false");
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

/* The report IS the evidence: every command byte in wire order, the address
   window, the payload byte count, the pixels a fill streamed, the DC level and
   MADCTL left behind, and any readback. See docs/bringup.md. */
static void debug_panel_add_report(cJSON *root, const st7796s_probe_report_t *rep)
{
    char buf[8];

    cJSON_AddBoolToObject(root, "initialized", rep->initialized);
    snprintf(buf, sizeof(buf), "0x%02X", (unsigned)rep->madctl);
    cJSON_AddStringToObject(root, "madctl", buf);
    cJSON_AddNumberToObject(root, "dc", (double)rep->dc_level);

    cJSON *cmds = cJSON_AddArrayToObject(root, "cmds");
    if (cmds) {
        for (uint8_t i = 0; i < rep->cmd_count; i++) {
            snprintf(buf, sizeof(buf), "0x%02X", (unsigned)rep->cmds[i]);
            cJSON_AddItemToArray(cmds, cJSON_CreateString(buf));
        }
    }

    cJSON *win = cJSON_AddArrayToObject(root, "window");
    if (win) {
        cJSON_AddItemToArray(win, cJSON_CreateNumber((double)rep->x1));
        cJSON_AddItemToArray(win, cJSON_CreateNumber((double)rep->y1));
        cJSON_AddItemToArray(win, cJSON_CreateNumber((double)rep->x2));
        cJSON_AddItemToArray(win, cJSON_CreateNumber((double)rep->y2));
    }

    cJSON_AddNumberToObject(root, "data_bytes", (double)rep->data_bytes);
    cJSON_AddNumberToObject(root, "pixels", (double)rep->pixels);

    if (rep->readback_len > 0) {
        cJSON *rb = cJSON_AddArrayToObject(root, "readback");
        if (rb) {
            for (uint8_t i = 0; i < rep->readback_len && i < 4; i++) {
                snprintf(buf, sizeof(buf), "%02X", (unsigned)rep->readback[i]);
                cJSON_AddItemToArray(rb, cJSON_CreateString(buf));
            }
        }
    }
}

/* POST /debug/panel?action=<name>[&color=<name>|&val=<hex>|&level=<0|1|toggle>]
 *
 * Test-harness hook for a panel that is powered but dark. It answers the one
 * question a log cannot -- did anything actually reach the glass, and which of
 * the two paths to it works? See "Panel bring-up diagnostics" in
 * docs/bringup.md for the decision table.
 *
 * Actions (the first probe pauses the display pump; it stays paused until
 * `resume`, so a second probe is a like-for-like re-run):
 *
 *   raw?color=red    full-panel fill written straight to the driver
 *   gfx?color=red    full-panel fill through display_fill() (HIL -> router)
 *   wake             SLPOUT, 120 ms, DISPON
 *   reinit           the whole HAL_Display_ST7796S_Init() sequence
 *   madctl?val=48    MADCTL (0x36) write, hex
 *   colmod?val=55    COLMOD (0x3A) write, hex
 *   dc?level=0       hold DC low (1 = high, omitted = toggle) for a multimeter
 *   id               RDDID readback
 *   resume           release the pump; it bumps its generation, so ui_producer
 *                    repaints the clock within 250 ms
 *
 * Every response carries the pause state, the quiesce state (`quiesced`), and,
 * for the probes, the report of what went on the wire (command bytes in order,
 * address window, payload bytes, pixels, DC level, MADCTL) -- see
 * debug_panel_add_report().
 *
 * Gated exactly like /debug/ntp and /debug/audio: the production env does not
 * define CHRONOLINK_TEST_HOOKS, so neither this handler nor the "debug/panel"
 * string exists in that image. Unauthenticated on purpose: the harness runs on
 * a closed LAN. Never ship.
 *
 * The probe runs on the httpd task, NOT the drawing task. That is why the pump
 * is paused first and its acknowledgement awaited: the pump acks from a stop
 * point (the top of dm_pump(), or the boundary between two commands), so the
 * ack means no frame is being executed -- no scratch claim and no bus transfer
 * can follow until resume. The wait is bounded
 * (DEBUG_PANEL_ACK_TIMEOUT_MS), and a handler that does not get the ack
 * REFUSES to probe: a probe overlapping a frame in flight on the SPI bus would
 * produce a torn report that looks exactly like evidence. The driver's
 * test-build scratch-ownership assert is the other reason the pump has to be
 * parked -- a second drawing task would trip it.
 */
static esp_err_t post_debug_panel_handler(httpd_req_t *req)
{
    char query[DEBUG_PANEL_QUERY_MAX];
    char action[DEBUG_PANEL_ACTION_MAX];
    char param[DEBUG_PANEL_OPERAND_MAX];
    st7796s_probe_report_t report = {0}; /* read only when have_report */
    uint32_t op_rgb = 0;
    uint8_t op_byte = 0;
    int op_level = -1;                  /* -1 = toggle DC */

    /* Drain any body: the action lives in the query string, and a body left
       unread would desynchronise the next request on a keep-alive socket. */
    int remaining = req->content_len;
    while (remaining > 0) {
        char sink[64];
        int want = remaining > (int)sizeof(sink) ? (int)sizeof(sink) : remaining;
        int got = httpd_req_recv(req, sink, (size_t)want);
        if (got <= 0) break;
        remaining -= got;
    }

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return debug_panel_bad_request(req, "missing_query");
    }
    if (httpd_query_key_value(query, "action", action, sizeof(action)) != ESP_OK) {
        return debug_panel_bad_request(req, "missing_action");
    }

    /* Which action, and its operand -- validated BEFORE the pump is paused, so
       a malformed request cannot leave the panel parked. */
    enum { ACT_RAW, ACT_GFX, ACT_WAKE, ACT_REINIT,
           ACT_MADCTL, ACT_COLMOD, ACT_DC, ACT_ID, ACT_RESUME };
    int act;
    if      (strcmp(action, "raw")    == 0) act = ACT_RAW;
    else if (strcmp(action, "gfx")    == 0) act = ACT_GFX;
    else if (strcmp(action, "wake")   == 0) act = ACT_WAKE;
    else if (strcmp(action, "reinit") == 0) act = ACT_REINIT;
    else if (strcmp(action, "madctl") == 0) act = ACT_MADCTL;
    else if (strcmp(action, "colmod") == 0) act = ACT_COLMOD;
    else if (strcmp(action, "dc")     == 0) act = ACT_DC;
    else if (strcmp(action, "id")     == 0) act = ACT_ID;
    else if (strcmp(action, "resume") == 0) act = ACT_RESUME;
    else return debug_panel_bad_request(req, "bad_action");

    switch (act) {
    case ACT_RAW:
    case ACT_GFX:
        if (httpd_query_key_value(query, "color", param, sizeof(param)) != ESP_OK) {
            return debug_panel_bad_request(req, "missing_color");
        }
        if (!debug_panel_parse_color(param, &op_rgb)) {
            return debug_panel_bad_request(req, "bad_color");
        }
        break;
    case ACT_MADCTL:
    case ACT_COLMOD: {
        if (httpd_query_key_value(query, "val", param, sizeof(param)) != ESP_OK) {
            return debug_panel_bad_request(req, "missing_val");
        }
        char *end = NULL;
        long v = strtol(param, &end, 16);      /* hex: "48" and "0x48" both */
        if (end == param || *end != '\0' || v < 0 || v > 0xFF) {
            return debug_panel_bad_request(req, "bad_val");
        }
        op_byte = (uint8_t)v;
        break;
    }
    case ACT_DC:
        if (httpd_query_key_value(query, "level", param, sizeof(param)) == ESP_OK) {
            if (strcmp(param, "0") == 0)           op_level = 0;
            else if (strcmp(param, "1") == 0)      op_level = 1;
            else if (strcmp(param, "toggle") == 0) op_level = -1;
            else return debug_panel_bad_request(req, "bad_level");
        }
        break;                                  /* no level -> toggle */
    default:
        break;
    }

    /* Quiesce: every action except resume needs the display pump parked, and
       parked is a handshake, not a delay. The pump acks from a stop point (the
       top of dm_pump(), or the boundary between two commands of a frame), so
       the ack means no frame is being executed: no scratch claim and no bus
       transfer can follow until resume. The wait is bounded and paid once per
       pause -- a parked pump answers on the first poll, a loaded one within one
       command (~125 ms worst case for a full-panel fill at 20 MHz). */
    bool paused;
    bool quiesced = false;
    if (act == ACT_RESUME) {
        paused = hil_display_diag_pause(false);
        ESP_LOGW(TAG, "debug/panel: TEST HOOK resume -> pump released (paused=%d)",
                 (int)paused);
    } else {
        paused = hil_display_diag_paused();
        if (!paused) {
            paused = hil_display_diag_pause(true);
        }
        uint32_t waited_ms = 0;
        while (!hil_display_diag_pause_acked()) {
            if (waited_ms >= DEBUG_PANEL_ACK_TIMEOUT_MS) break;
            vTaskDelay(pdMS_TO_TICKS(DEBUG_PANEL_ACK_STEP_MS));
            waited_ms += DEBUG_PANEL_ACK_STEP_MS;
        }
        quiesced = hil_display_diag_pause_acked();
        if (!quiesced) {
            /* REFUSE to probe. A probe that runs unquiesced can interleave with
               a frame still in flight on the SPI bus, and the torn report it
               would produce is indistinguishable from real evidence -- on a
               bring-up decision that is worse than no data. Nothing is drawn and
               nothing is read; the pump stays paused, so a retry acks at once. */
            char body[160];
            snprintf(body, sizeof(body),
                     "{\"status\":\"error\",\"action\":\"%s\",\"paused\":%s,"
                     "\"quiesced\":false,\"error\":\"pump did not park\"}",
                     action, paused ? "true" : "false");
            httpd_resp_set_status(req, "503 Service Unavailable");
            httpd_resp_set_type(req, "application/json");
            ESP_LOGE(TAG, "debug/panel: %s REFUSED -- no pause ack in %d ms",
                     action, DEBUG_PANEL_ACK_TIMEOUT_MS);
            httpd_resp_sendstr(req, body);
            return ESP_OK;
        }
        ESP_LOGW(TAG, "debug/panel: TEST HOOK action=%s paused=%d quiesced=1 (probe on the HTTP task)",
                 action, (int)paused);
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }

    bool have_report = false;
    bool ok = true;
    hal_status_t st = HAL_OK;

    switch (act) {
    case ACT_RAW:
        st = hil_display_diag_raw_fill(op_rgb, &report);
        have_report = true;
        break;
    case ACT_GFX:
        ok = hil_display_diag_gfx_fill(op_rgb);
        break;
    case ACT_WAKE:
        st = hil_display_diag_wake(&report);
        have_report = true;
        break;
    case ACT_REINIT:
        st = hil_display_diag_reinit(&report);
        have_report = true;
        break;
    case ACT_MADCTL:
        st = hil_display_diag_madctl(op_byte, &report);
        have_report = true;
        break;
    case ACT_COLMOD:
        st = hil_display_diag_colmod(op_byte, &report);
        have_report = true;
        break;
    case ACT_DC:
        st = hil_display_diag_dc(op_level, &report);
        have_report = true;
        break;
    case ACT_ID:
        st = hil_display_diag_read_id(&report);
        have_report = true;
        break;
    case ACT_RESUME:
    default:
        break;
    }

    cJSON_AddStringToObject(root, "action", action);
    cJSON_AddBoolToObject(root, "paused", hil_display_diag_paused());
    /* Achieved quiesce state in every response: true means the pump acked the
       pause and no frame was executing when the probe ran (always false for
       resume, where the pump is released on purpose). */
    cJSON_AddBoolToObject(root, "quiesced", quiesced);
    if (act == ACT_RAW || act == ACT_GFX) {
        char hex[12];
        snprintf(hex, sizeof(hex), "0x%06X", (unsigned)op_rgb);
        cJSON_AddStringToObject(root, "color", hex);
        cJSON_AddNumberToObject(root, "width", (double)display_get_width());
        cJSON_AddNumberToObject(root, "height", (double)display_get_height());
    }
    if (have_report) {
        debug_panel_add_report(root, &report);
    }

    /* A probe that reported an error still ships its report: a half-filled
       window with the wrong MADCTL is evidence, not noise. */
    esp_err_t err;
    if (!ok) {
        cJSON_AddStringToObject(root, "status", "error");
        cJSON_AddStringToObject(root, "reason", "display_fill_failed");
        ESP_LOGE(TAG, "debug/panel: %s FAILED (display_fill returned false)", action);
        httpd_resp_set_status(req, "500 Internal Server Error");
        err = send_json(req, root);
    } else if (st != HAL_OK) {
        cJSON_AddStringToObject(root, "status", "error");
        cJSON_AddStringToObject(root, "reason", "probe_failed");
        cJSON_AddStringToObject(root, "hal_status", debug_panel_hal_status_name(st));
        ESP_LOGE(TAG, "debug/panel: %s FAILED (%s)", action,
                 debug_panel_hal_status_name(st));
        httpd_resp_set_status(req, "500 Internal Server Error");
        err = send_json(req, root);
    } else {
        cJSON_AddStringToObject(root, "status", "ok");
        ESP_LOGI(TAG, "debug/panel: %s ok (paused=%d dc=%d pixels=%lu cmds=%u)",
                 action, (int)hil_display_diag_paused(),
                 have_report ? (int)report.dc_level : -1,
                 have_report ? (unsigned long)report.pixels : 0UL,
                 have_report ? (unsigned)report.cmd_count : 0u);
        err = send_json(req, root);
    }

    cJSON_Delete(root);
    return err;
}

/* -------------------------------------------------------------------------
 * GET /debug/bw?n=<bytes>[&chunk=<bytes>][&src=gz|raw]
 *
 * Synthetic bulk-send probe (branch fix/http-bulk-throughput-diag). It is kept
 * after the fix -- Phase E, 2026-12-27: the same probe that read 6.72 s
 * (~3.6 KB/s) at the baseline now reads 0.130 s, which is how the fix is
 * verified -- and it stays behind the test-hook gate like every /debug route.
 * It sends
 * `n` bytes of the setup page's OWN flash arrays in a `chunk`-sized loop of
 * httpd_resp_send_chunk() and logs one line per chunk, so the transport can be
 * measured with no JSON build, no NVS read and no cJSON in the picture:
 *
 *   - if /debug/bw streams at megabytes/s while `GET /` trickles, the send
 *     path is fine and the time is in the page handler or its payload;
 *   - if /debug/bw trickles too, the bottleneck is below the handler (socket,
 *     LWIP, WiFi TX buffers, airtime) and no handler change can fix it;
 *   - the per-chunk `us` shows WHERE inside the body a stall starts, which a
 *     single httpd_resp_send() can only report as one number.
 *
 * The payload is the page array itself (index_html_gz, 24 681 B; index_html,
 * 94 763 B with src=raw): the bytes are already in flash, so this handler
 * allocates NOTHING and adds no .bss -- it cannot itself move the heap numbers
 * an `html start` / `html end` pair reads beside it.
 *
 *   n      1..len(src); required. Missing/garbage -> 400 {"reason":"bad_n"}
 *   chunk  256..16384, default 4096. Out of range -> 400 bad_chunk
 *   src    gz (default) | raw. Anything else -> 400 bad_src
 *
 * Chunked on purpose: no Content-Length plus a zero-length terminator is what
 * lets the bench see the first chunk arrive while the rest is still going out.
 * A failure mid-body returns the send error WITHOUT the terminator, so the
 * client sees a truncated response instead of an apparently complete one.
 *
 * Test-hooks only, like /debug/ntp, /debug/audio and /debug/panel: the route,
 * this handler and the "/debug/bw" string do not exist in the production image
 * (`.github/workflows/firmware-ci.yml` greps the ELF).
 * ------------------------------------------------------------------------- */

#define DEBUG_BW_QUERY_MAX  96
#define DEBUG_BW_CHUNK_MIN  256
#define DEBUG_BW_CHUNK_MAX  16384
#define DEBUG_BW_CHUNK_DEF  4096

/* Strict decimal: digits only, no sign, no whitespace, and the value may never
   exceed `max` (the running total is bounded on every digit, so a long digit
   string cannot wrap before the check applies). strtoul() would accept " 12"
   and "-1" -- the first two silently -- which is why it is not used here. */
static bool debug_bw_parse_ul(const char *s, unsigned long max, unsigned long *out)
{
    if (s == NULL || *s == '\0') return false;
    unsigned long v = 0;
    for (const char *p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10UL + (unsigned long)(*p - '0');
        if (v > max) return false;
    }
    *out = v;
    return true;
}

/* Bytes per second from a byte count and a microsecond duration; 0 when the
   clock did not advance (us <= 0), never a division by zero. */
static unsigned debug_bw_rate(size_t bytes, int64_t us)
{
    if (us <= 0) return 0;
    int64_t bps = ((int64_t)bytes * 1000000LL) / us;
    if (bps > (int64_t)UINT32_MAX) bps = (int64_t)UINT32_MAX;
    return (unsigned)bps;
}

static esp_err_t debug_bw_error_400(httpd_req_t *req, const char *reason)
{
    char body[96];
    snprintf(body, sizeof(body), "{\"status\":\"error\",\"reason\":\"%s\"}", reason);
    httpd_resp_set_status(req, "400 Bad Request");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, body);
    return ESP_OK;
}

static esp_err_t get_debug_bw_handler(httpd_req_t *req)
{
    char query[DEBUG_BW_QUERY_MAX];
    char val[24];
    const char *src_name = "gz";
    const char *src = (const char *)index_html_gz;
    size_t src_len = index_html_gz_len;
    unsigned long n = 0;
    unsigned long chunk = DEBUG_BW_CHUNK_DEF;

    esp_err_t err = httpd_req_get_url_query_str(req, query, sizeof(query));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "debug/bw: no query string: %s", esp_err_to_name(err));
        return debug_bw_error_400(req, "missing_query");
    }

    /* Which flash array to stream. Default gz: the 24 681 B form the browser
       is actually served, so the numbers compare like with like. */
    if (httpd_query_key_value(query, "src", val, sizeof(val)) == ESP_OK) {
        if (strcmp(val, "raw") == 0) {
            src_name = "raw";
            src = (const char *)index_html;
            src_len = index_html_len;
        } else if (strcmp(val, "gz") != 0) {
            return debug_bw_error_400(req, "bad_src");
        }
    }

    if (httpd_query_key_value(query, "n", val, sizeof(val)) != ESP_OK ||
        !debug_bw_parse_ul(val, (unsigned long)src_len, &n) || n == 0) {
        ESP_LOGW(TAG, "debug/bw: bad or missing n (src=%s holds %u B)",
                 src_name, (unsigned)src_len);
        return debug_bw_error_400(req, "bad_n");
    }

    if (httpd_query_key_value(query, "chunk", val, sizeof(val)) == ESP_OK) {
        if (!debug_bw_parse_ul(val, (unsigned long)DEBUG_BW_CHUNK_MAX, &chunk) ||
            chunk < (unsigned long)DEBUG_BW_CHUNK_MIN) {
            return debug_bw_error_400(req, "bad_chunk");
        }
    }

    /* Nagle off before the first chunk (Phase E, httpd_sock_nodelay()): this
       handler writes three send() calls per chunk ("<hex>\r\n", the chunk,
       "\r\n"), and a partial segment held by Nagle would cost a round trip
       per chunk. */
    httpd_sock_nodelay(req);

    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    int64_t t_all = esp_timer_get_time();
    ESP_LOGI(TAG, "bw start: src=%s n=%lu chunk=%lu cli=%u mode=%s "
                  "internal=%u dma=%u largest_dma=%u",
             src_name, n, chunk, req_trace_open_clients(), req_trace_mode(),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));

    size_t sent = 0;
    unsigned chunk_no = 0;
    while (sent < (size_t)n) {
        size_t len = (size_t)n - sent;
        if (len > (size_t)chunk) len = (size_t)chunk;

        int64_t t_c = esp_timer_get_time();
        err = httpd_resp_send_chunk(req, src + sent, (ssize_t)len);
        int64_t now = esp_timer_get_time();

        if (err != ESP_OK) {
            /* No terminating chunk: the body stays visibly truncated and the
               server closes the socket instead of pretending success. */
            ESP_LOGE(TAG, "bw chunk %u: %u B failed after %lld us (%s) -- "
                          "%u of %lu bytes sent, aborting",
                     chunk_no, (unsigned)len, (long long)(now - t_c),
                     esp_err_to_name(err), (unsigned)sent, n);
            return err;
        }
        ESP_LOGI(TAG, "bw chunk %u: %u B in %lld us (%u B/s) sent=%u/%lu",
                 chunk_no, (unsigned)len, (long long)(now - t_c),
                 debug_bw_rate(len, now - t_c), (unsigned)(sent + len), n);
        sent += len;
        chunk_no++;
    }

    /* The zero-length chunk ends the chunked body. */
    int64_t t_term = esp_timer_get_time();
    err = httpd_resp_send_chunk(req, NULL, 0);
    int64_t t_end = esp_timer_get_time();
    ESP_LOGI(TAG, "bw end: src=%s n=%lu chunk=%lu chunks=%u us=%lld Bps=%u "
                  "term_us=%lld err=%s",
             src_name, n, chunk, chunk_no,
             (long long)(t_end - t_all), debug_bw_rate(sent, t_end - t_all),
             (long long)(t_end - t_term), esp_err_to_name(err));
    return err;
}
#endif /* CONFIG_CHRONOLINK_TEST_HOOKS || CHRONOLINK_TEST_HOOKS */

/* -------------------------------------------------------------------------
 * OOBE captive portal (AP mode ONLY).
 *
 * A phone that joins the provisioning AP decides whether the network is
 * "captive" by fetching a fixed probe URL: Android /generate_204 (or
 * /gen_204), iOS /hotspot-detect.html and /library/test/success.html,
 * Windows /connecttest.txt and /ncsi.txt. It expects a specific body; any
 * HTTP redirect makes the OS show its "Sign in to network" sheet, which is
 * what carries the user to the setup page without anyone typing a URL.
 * svc_network's captive DNS answers the probe hostnames with the AP address,
 * so the probes arrive here; these handlers answer them (and any other
 * unmatched GET -- Firefox's /success.txt, a favicon, a hand-typed name) with
 * a 302 to the portal.
 *
 * Gated on svc_network_is_ap_mode() exactly like provisioning_exempt(). In
 * STA mode -- the shipped clock on the site WiFi -- each handler sends the
 * same 404 the httpd would have sent for an unregistered path and closes the
 * socket the same way, so station operation is unchanged.
 * ------------------------------------------------------------------------- */

/* The provisioning AP's static gateway (ESP-IDF softAP netif default, printed
 * on the provisioning screen -- see ui_producer.c). httpd wants a string for
 * the Location header, so the literal lives here; the DNS side reads the same
 * address from the netif. */
#define CAPTIVE_PORTAL_URL   "http://192.168.4.1/"
#define CAPTIVE_PORTAL_BODY  \
    "<html><body>ChronoLink setup: <a href=\"" CAPTIVE_PORTAL_URL "\">" \
    CAPTIVE_PORTAL_URL "</a></body></html>"

/* 302 to the setup page, AP mode only; otherwise the stock 404. One handler
 * body serves all seven probe URIs.
 *
 * Traced (req_trace(), top of this file; test-hook builds only, see
 * HTTP_TRACE_ENABLED) because of what the 404 catch-all below does in AP mode:
 * every unmatched GET -- a browser's /favicon.ico, a stale preconnect, a
 * hand-typed name -- is answered 302 to the portal, so the
 * browser then fetches `GET /` a SECOND time. In STA mode the same request is
 * a plain 404 and costs nothing. The trace line names the URI that was
 * redirected and the mode it happened in, which is the only cheap way to tell
 * a genuine second page load from a phantom one. */
static esp_err_t captive_redirect_handler(httpd_req_t *req)
{
#if HTTP_TRACE_ENABLED
    int64_t t0_us = esp_timer_get_time();
#endif

    if (!svc_network_is_ap_mode()) {
        /* Not provisioning: behave exactly like an unregistered URI. The
         * default 404 path sends the error page and returns ESP_FAIL so the
         * socket is closed; do both here. */
        (void)httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, NULL);
#if HTTP_TRACE_ENABLED
        req_trace(req->uri, req, t0_us, esp_timer_get_time(), 0, ESP_FAIL);
#endif
        return ESP_FAIL;
    }
    /* 302, not 303: the OS probes are GETs and 302 is what both the Android
     * and iOS detectors expect. The body matters -- iOS only treats the
     * answer as a portal if it carries content; Location alone is not enough. */
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", CAPTIVE_PORTAL_URL);
    httpd_resp_set_type(req, "text/html");
#if HTTP_TRACE_ENABLED
    int64_t t_send_us = esp_timer_get_time();
#endif
    esp_err_t err = httpd_resp_send(req, CAPTIVE_PORTAL_BODY, HTTPD_RESP_USE_STRLEN);
#if HTTP_TRACE_ENABLED
    req_trace(req->uri, req, t0_us, t_send_us,
              sizeof(CAPTIVE_PORTAL_BODY) - 1, err);
#endif
    return err;
}

/* Catch-all: any unmatched GET while the AP is up goes to the setup page.
 * Registered as the httpd 404 error handler rather than a wildcard URI: it
 * costs no max_uri_handlers slot and needs no uri_match_fn=wildcard, which
 * would change URI matching for every existing route. Other methods and
 * every STA-mode request get the stock 404 response. */
static esp_err_t captive_not_found_handler(httpd_req_t *req, httpd_err_code_t err)
{
#if HTTP_TRACE_ENABLED
    int64_t t0_us = esp_timer_get_time();
#endif

    if (err == HTTPD_404_NOT_FOUND && svc_network_is_ap_mode() &&
        req->method == HTTP_GET) {
        /* Traced inside captive_redirect_handler(). */
        return captive_redirect_handler(req);
    }
    (void)httpd_resp_send_err(req, err, NULL);
#if HTTP_TRACE_ENABLED
    /* The stock-404 branch is traced here (the redirect branch returned
       above): an unmatched GET in STA mode -- /favicon.ico, most likely --
       shows up as mode=STA bytes=0 with the URI that missed. */
    req_trace(req->uri, req, t0_us, esp_timer_get_time(), 0, ESP_FAIL);
#endif
    return ESP_FAIL;   /* stock 404 path: response sent, socket closed */
}

/* URIs the OS probes hit (path only -- the httpd matches on the path). */
static const char *const s_captive_probe_uris[] = {
    "/generate_204",                 /* Android */
    "/gen_204",                      /* Android (google.com/gen_204) */
    "/hotspot-detect.html",          /* iOS */
    "/library/test/success.html",    /* iOS */
    "/connecttest.txt",              /* Windows */
    "/ncsi.txt",                     /* Windows (legacy NCSI) */
    "/redirect",                     /* Windows / generic */
};

esp_err_t svc_http_start(void)
{
    if (s_server) return ESP_OK;

    esp_err_t tok_err = load_or_generate_api_token();
    if (tok_err != ESP_OK) {
        ESP_LOGE(TAG, "refusing to start HTTP without an API token (%s)",
                 esp_err_to_name(tok_err));
        return tok_err;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;
    /* TCP keepalive on every accepted socket (Phase E). With this true,
     * httpd_accept_conn() sets SO_KEEPALIVE plus TCP_KEEPIDLE / TCP_KEEPINTVL /
     * TCP_KEEPCNT (httpd_main.c:98-127) using the config values, falling back
     * to its own defaults while they are 0 -- 5 s idle, 5 s interval, 3 probes
     * (httpd_main.c:30-32), i.e. ~20 s to reap a peer that vanished without a
     * FIN. That matters more on this server than on a normal one: it is a
     * single task with 13 session slots, so a half-open browser socket holds a
     * slot and, because the task serves one connection at a time, holds every
     * other request behind it until send_wait_timeout expires. lwIP's
     * LWIP_TCP_KEEPALIVE is 1 in the port's lwipopts.h:1015, so the three
     * TCP_KEEP* options resolve. keep_alive_idle / _interval / _count stay 0
     * on purpose: no second copy of these numbers to keep in sync. */
    config.keep_alive_enable = true;
    /* 13 production routes + the 7 captive-portal probe URIs = 20, and the
     * test-hook env adds /debug/ntp, /debug/audio, /debug/panel and /debug/bw
     * = 24, each with two slots of headroom. The captive catch-all is the 404
     * error handler below, not a route, so it costs no slot. */
#if defined(CONFIG_CHRONOLINK_TEST_HOOKS) || defined(CHRONOLINK_TEST_HOOKS)
    config.max_uri_handlers = 26;
#else
    config.max_uri_handlers = 22;
#endif
    /* OTA handler calls esp_ota_* which needs more stack than a JSON
     * handler. 8192 is conservative; default 4096 has no margin for a
     * streaming upload with abort paths. */
    config.stack_size = 8192;
    /* EAGAIN fix (httpd_sock_err: error in send : 11). A phone opens several
     * connections at once (OS probes, the 94 763 B setup page -- 24 681 B
     * gzipped, the form a browser is served -- favicon, a
     * re-request) and the stock 7-session table starts LRU-purging them
     * mid-transfer, which is the half-rendered page. 13 leaves room for two
     * phones plus the probes; httpd_start() requires
     * CONFIG_LWIP_MAX_SOCKETS >= max_open_sockets + 3 (16, see
     * sdkconfig.defaults). */
    config.max_open_sockets = 13;
    /* One send() that cannot make progress within this window aborts the
     * whole response (httpd_send_all() -> ESP_ERR_HTTPD_RESP_SEND). The server
     * is a SINGLE task: every connection waits behind whichever one is
     * currently sending, so a stalled client -- a stale browser socket, a
     * phone asleep mid-transfer -- blocks all the others for the full window.
     * Measured on the rig: background browser connections starved `GET /` for
     * 30 s, while the same 24 681 B body was instant with them closed. 3 s
     * bounds that damage; the gzip body reads well within 3 s, so a legitimate
     * slow client is not truncated. */
    config.send_wait_timeout = 3;

    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(err));
        return err;
    }

    if (strcmp(OTA_SHARED_TOKEN, "change-me-before-flashing") == 0) {
        ESP_LOGW(TAG, "OTA disabled: OTA_SHARED_TOKEN is the default. "
                      "Set -DOTA_SHARED_TOKEN=... at build time to enable.");
    }

    const httpd_uri_t handlers[] = {
        { .uri = "/",             .method = HTTP_GET,  .handler = get_html_handler      },
        { .uri = "/api/config",   .method = HTTP_GET,  .handler = get_config_handler    },
        { .uri = "/api/config",         .method = HTTP_POST, .handler = post_config_handler   },
        { .uri = "/api/config/preset",  .method = HTTP_POST, .handler = post_preset_handler   },
        { .uri = "/api/wifi",     .method = HTTP_POST, .handler = post_wifi_handler     },
        { .uri = "/api/reboot",        .method = HTTP_POST, .handler = post_reboot_handler        },
        { .uri = "/api/factory-reset", .method = HTTP_POST, .handler = post_factory_reset_handler },
        { .uri = "/api/ota",           .method = HTTP_POST, .handler = post_ota_handler            },
        { .uri = "/api/timetable",            .method = HTTP_GET,    .handler = get_timetable_handler         },
        { .uri = "/api/timetable",            .method = HTTP_POST,   .handler = post_timetable_upload_handler },
        { .uri = "/api/timetable",            .method = HTTP_DELETE, .handler = delete_timetable_handler      },
        { .uri = "/api/timetable/regenerate", .method = HTTP_POST,   .handler = post_timetable_regen_handler  },
        { .uri = "/api/prayers",       .method = HTTP_GET,  .handler = get_prayers_handler        },
#if defined(CONFIG_CHRONOLINK_TEST_HOOKS) || defined(CHRONOLINK_TEST_HOOKS)
        { .uri = "/debug/ntp",   .method = HTTP_GET,  .handler = get_debug_ntp_handler },
        { .uri = "/debug/audio", .method = HTTP_GET,  .handler = get_debug_audio_handler },
        { .uri = "/debug/panel", .method = HTTP_POST, .handler = post_debug_panel_handler },
        { .uri = "/debug/bw",    .method = HTTP_GET,  .handler = get_debug_bw_handler    },
#endif
    };
    for (size_t i = 0; i < sizeof(handlers) / sizeof(handlers[0]); i++) {
        esp_err_t r = httpd_register_uri_handler(s_server, &handlers[i]);
        if (r != ESP_OK) {
            ESP_LOGE(TAG, "register %s failed: %s", handlers[i].uri, esp_err_to_name(r));
        }
    }

    /* OOBE captive portal: the OS probe URIs (each redirected in AP mode, 404
     * in STA mode) and the 404 catch-all. Registered unconditionally -- the
     * AP comes and goes at runtime, so the gate is inside the handlers. */
    for (size_t i = 0; i < sizeof(s_captive_probe_uris) / sizeof(s_captive_probe_uris[0]); i++) {
        httpd_uri_t probe = {
            .uri     = s_captive_probe_uris[i],
            .method  = HTTP_GET,
            .handler = captive_redirect_handler,
        };
        esp_err_t r = httpd_register_uri_handler(s_server, &probe);
        if (r != ESP_OK) {
            ESP_LOGE(TAG, "register %s failed: %s", probe.uri, esp_err_to_name(r));
        }
    }
    esp_err_t err_catch = httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND,
                                                    captive_not_found_handler);
    if (err_catch != ESP_OK) {
        ESP_LOGE(TAG, "register 404 handler failed: %s", esp_err_to_name(err_catch));
    }

    ESP_LOGI(TAG, "HTTP Server started on port 80");
    return ESP_OK;
}

/* Public accessor for the API token (svc_http.h). The bench console prints the
 * value over USB-Serial-JTAG so an operator can paste it into the web UI's
 * Setup Authentication field without dumping NVS or rebooting for the
 * one-time boot print; the future Device Info screen is meant to read it the
 * same way.
 *
 * Read-only by construction: s_api_token is written only by
 * load_or_generate_api_token() inside svc_http_start(), and nothing here
 * regenerates, rotates or logs it. The copy is deliberately NOT constant-time
 * -- this is an accessor, not a comparison; require_auth() keeps ct_str_eq().
 *
 * ESP_ERR_INVALID_STATE needs BOTH guards. s_api_token is filled only from
 * inside svc_http_start(), so an empty buffer means start() never ran; s_server
 * is non-NULL only after httpd_start() succeeded, so a NULL handle covers the
 * start() that loaded a token and then failed. Neither state can be reached
 * after a successful start(), and there is no stop path for the server. */
esp_err_t svc_http_get_api_token(char *out, size_t cap)
{
    if (out == NULL || cap < sizeof(s_api_token)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_server == NULL || s_api_token[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }

    /* sizeof(s_api_token) includes the terminator, so this always NUL-terminates
       a token that passed the exact-length check in load_or_generate_api_token(). */
    memcpy(out, s_api_token, sizeof(s_api_token));
    return ESP_OK;
}
