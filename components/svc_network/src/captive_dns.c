/*
 * captive_dns.c
 *
 * ChronoLink V4 OS -- OOBE captive-portal DNS hijack (see captive_dns.h).
 *
 * Modeled on the ESP-IDF example examples/protocols/http_server/captive_portal
 * (components/dns_server/dns_server.c), with three deliberate differences:
 *
 *   1. It answers EVERY A query with the AP gateway. The example matches
 *      against a configured name table; this device has exactly one useful
 *      answer -- itself -- so no table exists and the question name is only
 *      echoed, never parsed for its text.
 *   2. Stop is cooperative: the task polls a flag through SO_RCVTIMEO and
 *      closes its own socket. The example calls vTaskDelete() on the task
 *      from the caller, which can land between socket creation and the
 *      blocking recvfrom() and leak the socket.
 *   3. The task is created once and parked between AP sessions, so a
 *      teardown + re-entry (15 min idle exit -> 10 min cooldown -> setup AP)
 *      allocates nothing and cannot race a half-deleted task.
 *
 * Queries that are not standard A-class questions are still answered, with
 * an empty NOERROR (an_count 0) rather than dropped: a phone that gets no
 * reply at all retries for seconds, and a dual-stack probe (A + AAAA in one
 * packet, or an AAAA first) would stall its portal detection on the timeout.
 */
#include "captive_dns.h"

#include <errno.h>
#include <string.h>
#include <sys/time.h>   /* struct timeval for SO_RCVTIMEO */

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

static const char *TAG = "captive_dns";

#define CAPTIVE_DNS_PORT        53
#define CAPTIVE_DNS_RX_MAX      256   /* a query; answers are appended to it */
#define CAPTIVE_DNS_REPLY_MAX   512   /* rx + up to 16 answers of 16 bytes */
#define CAPTIVE_DNS_TTL_SEC     60
#define CAPTIVE_DNS_POLL_MS     250   /* SO_RCVTIMEO: how fast stop() is seen */
#define CAPTIVE_DNS_TASK_STACK  4096
#define CAPTIVE_DNS_TASK_PRIO   5

/* DNS wire constants (RFC 1035). Flags and counts are big-endian on the wire. */
#define DNS_HDR_LEN      12
#define DNS_FLAG_QR      0x8000
#define DNS_FLAG_RA      0x0080
#define DNS_OPCODE_MASK  0x7800
#define DNS_TYPE_A       0x0001
#define DNS_CLASS_IN     0x0001

typedef struct __attribute__((__packed__)) {
    uint16_t id;
    uint16_t flags;
    uint16_t qd_count;
    uint16_t an_count;
    uint16_t ns_count;
    uint16_t ar_count;
} dns_header_t;

/* One A record with the name as a compression pointer back to the question
 * (0xC000 | offset), which is what every stub resolver expects. */
typedef struct __attribute__((__packed__)) {
    uint16_t name_ptr;
    uint16_t type;
    uint16_t class;
    uint32_t ttl;
    uint16_t rdlen;
    uint32_t addr;
} dns_a_record_t;

/* Task state. Written by start()/stop() on the caller's task, read by the
 * hijack task: two aligned words, no lock needed for a bool + an address that
 * only change once per AP entry/exit. */
static TaskHandle_t    s_task = NULL;
static volatile bool   s_run  = false;
static esp_ip4_addr_t  s_gw   = { .addr = 0 };

/*
 * Build the reply for one query in `reply`.
 *
 * Returns the reply length (> 0), or -1 to drop the packet (not a query,
 * malformed, or too large to answer in CAPTIVE_DNS_REPLY_MAX).
 */
static int build_reply(const uint8_t *req, int req_len,
                       uint8_t *reply, size_t reply_cap,
                       esp_ip4_addr_t gw)
{
    if (req_len < DNS_HDR_LEN || (size_t)req_len > reply_cap) {
        return -1;
    }

    const dns_header_t *in = (const dns_header_t *)req;
    const uint16_t in_flags = ntohs(in->flags);
    if ((in_flags & DNS_OPCODE_MASK) != 0) {
        return -1;                       /* not a standard query */
    }
    if ((in_flags & DNS_FLAG_QR) != 0) {
        return -1;                       /* a response, not a query */
    }
    const uint16_t qd_count = ntohs(in->qd_count);
    if (qd_count == 0) {
        return -1;
    }

    /* Echo the query (header + question section) and patch the header. */
    memcpy(reply, req, (size_t)req_len);
    dns_header_t *out = (dns_header_t *)reply;
    out->flags    = htons((uint16_t)(in_flags | DNS_FLAG_QR | DNS_FLAG_RA));
    out->an_count = 0;                   /* patched below, once counted */
    out->ns_count = 0;
    out->ar_count = 0;

    size_t pos     = DNS_HDR_LEN;
    size_t answers = 0;

    for (uint16_t q = 0; q < qd_count; q++) {
        const size_t q_start = pos;

        /* Walk the QNAME labels. A query never compresses its own question,
         * so a pointer byte here means a malformed packet. */
        while (pos < (size_t)req_len && req[pos] != 0) {
            if ((req[pos] & 0xC0) != 0) {
                return -1;
            }
            pos += 1u + (size_t)req[pos];
        }
        if (pos + 1u + 4u > (size_t)req_len) {
            return -1;                   /* truncated question */
        }
        pos += 1u;                       /* the zero-length label */
        const uint16_t q_type  = (uint16_t)((req[pos] << 8) | req[pos + 1]);
        const uint16_t q_class = (uint16_t)((req[pos + 2] << 8) | req[pos + 3]);
        pos += 4u;

        if (q_type != DNS_TYPE_A || q_class != DNS_CLASS_IN) {
            continue;                    /* kept in the question section, not answered */
        }
        if (pos + sizeof(dns_a_record_t) > reply_cap) {
            return -1;
        }

        dns_a_record_t *rr = (dns_a_record_t *)(reply + pos);
        rr->name_ptr = htons((uint16_t)(0xC000u | q_start));
        rr->type     = htons(DNS_TYPE_A);
        rr->class    = htons(DNS_CLASS_IN);
        rr->ttl      = htonl(CAPTIVE_DNS_TTL_SEC);
        rr->rdlen    = htons(4);
        rr->addr     = gw.addr;          /* already network byte order */
        pos += sizeof(dns_a_record_t);
        answers++;
    }

    out->an_count = htons((uint16_t)answers);
    return (int)pos;
}

static void captive_dns_task(void *arg)
{
    (void)arg;
    uint8_t rx[CAPTIVE_DNS_RX_MAX];
    uint8_t tx[CAPTIVE_DNS_REPLY_MAX];

    for (;;) {
        if (!s_run) {
            /* Parked: no socket held while the device is a station. The wait
             * is bounded, so a start() that somehow missed the notify is still
             * picked up within one tick. */
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(CAPTIVE_DNS_POLL_MS));
            continue;
        }

        const esp_ip4_addr_t gw = s_gw;

        int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
        if (sock < 0) {
            ESP_LOGE(TAG, "socket() failed: errno %d", errno);
            s_run = false;               /* park; the next AP entry retries */
            continue;
        }
        /* Bounds recvfrom() so the loop re-checks s_run (lwip needs
         * CONFIG_LWIP_SO_RCVTIMEO, default y). */
        struct timeval tv = { .tv_sec = 0, .tv_usec = CAPTIVE_DNS_POLL_MS * 1000 };
        if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0) {
            ESP_LOGW(TAG, "SO_RCVTIMEO not set (errno %d); stop is delayed", errno);
        }

        struct sockaddr_in bind_addr;
        memset(&bind_addr, 0, sizeof(bind_addr));
        bind_addr.sin_family      = AF_INET;
        bind_addr.sin_port        = htons(CAPTIVE_DNS_PORT);
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
            ESP_LOGE(TAG, "bind(UDP/%d) failed: errno %d", CAPTIVE_DNS_PORT, errno);
            close(sock);
            s_run = false;
            continue;
        }
        ESP_LOGI(TAG, "captive DNS hijack up: every A query -> " IPSTR, IP2STR(&gw));

        while (s_run) {
            struct sockaddr_in from;
            socklen_t from_len = sizeof(from);
            int len = recvfrom(sock, rx, sizeof(rx), 0,
                               (struct sockaddr *)&from, &from_len);
            if (len < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;            /* SO_RCVTIMEO tick, re-check s_run */
                }
                ESP_LOGW(TAG, "recvfrom failed: errno %d", errno);
                break;                   /* rebuild the socket below */
            }

            int reply_len = build_reply(rx, len, tx, sizeof(tx), gw);
            if (reply_len <= 0) {
                continue;                /* dropped: not an answerable query */
            }
            if (sendto(sock, tx, (size_t)reply_len, 0,
                       (struct sockaddr *)&from, from_len) < 0) {
                ESP_LOGD(TAG, "sendto failed: errno %d", errno);
            }
        }

        ESP_LOGI(TAG, "captive DNS hijack down");
        close(sock);
    }
}

esp_err_t captive_dns_start(esp_ip4_addr_t ap_ip)
{
    if (ap_ip.addr == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    s_gw  = ap_ip;
    s_run = true;

    if (s_task) {
        /* Already created (a previous AP entry): wake it if it is parked. */
        xTaskNotifyGive(s_task);
        return ESP_OK;
    }
    if (xTaskCreate(captive_dns_task, "captive_dns", CAPTIVE_DNS_TASK_STACK,
                    NULL, CAPTIVE_DNS_TASK_PRIO, &s_task) != pdPASS) {
        s_task = NULL;
        s_run  = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void captive_dns_stop(void)
{
    s_run = false;
    /* No join and no vTaskDelete(): the task closes its socket itself within
     * CAPTIVE_DNS_POLL_MS. svc_network_stop() is called from the AP exit
     * workers and must not block on a network task. */
}

