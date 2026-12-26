/*
 * captive_dns.h
 *
 * ChronoLink V4 OS -- OOBE captive-portal DNS hijack (svc_network-private).
 *
 * A phone that joins the provisioning AP probes a fixed set of hostnames to
 * decide whether the network is captive (captive.apple.com,
 * connectivitycheck.gstatic.com, www.msftconnecttest.com, ...). This server
 * answers EVERY A-record query on UDP/53 with the AP's own IPv4 address, so
 * every probe lands on the device's HTTP server and the OS raises its
 * "Sign in to network" sheet -- the installer never types a URL.
 *
 * Private header: the implementation sits beside it in src/ and the pair is
 * owned by svc_network, because that is where the provisioning AP's lifetime
 * is defined (start_ap_mode() raises the AP, svc_network_stop() tears it
 * down). Nothing outside svc_network may call this, so it is NOT in the
 * public svc_network.h API.
 *
 * AP mode only by construction: svc_network calls captive_dns_start() when
 * the AP comes up and captive_dns_stop() before the AP is stopped, so the
 * hijacker never runs while the device is a station.
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_netif_ip_addr.h"   /* esp_ip4_addr_t */

#ifdef __cplusplus
extern "C" {
#endif

/* Start (or redirect) the hijack. `ap_ip` is the provisioning AP's own IPv4
 * address in network byte order -- the answer for every A query.
 *
 * Idempotent: a second call while running only updates the answer. The
 * first call creates the task (4 KB stack, internal RAM) and it is kept
 * parked between AP sessions so a re-entry costs no allocation.
 *
 * Returns ESP_ERR_INVALID_ARG if `ap_ip` is 0.0.0.0,
 *         ESP_ERR_NO_MEM if the task could not be created;
 *         the socket and bind failures are logged from the task and retried
 *         on the next start().
 */
esp_err_t captive_dns_start(esp_ip4_addr_t ap_ip);

/* Ask the task to close its socket and park. Non-blocking and idempotent:
 * the task notices within CAPTIVE_DNS_POLL_MS (no vTaskDelete from another
 * task, no join), so svc_network_stop() never stalls on it. */
void captive_dns_stop(void);

#ifdef __cplusplus
}
#endif
