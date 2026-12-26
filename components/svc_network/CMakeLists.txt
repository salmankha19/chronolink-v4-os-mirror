idf_component_register(
    SRCS
        "src/svc_network.c"
        # OOBE captive portal: UDP/53 hijack for the provisioning AP only. It
        # lives beside svc_network.c because the AP's lifetime is defined here
        # (start_ap_mode() / svc_network_stop()); the public header is not
        # involved, see src/captive_dns.h.
        "src/captive_dns.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_wifi
        esp_netif
        esp_event
        esp_timer
        nvs_flash
        freertos
        log
        # captive_dns.c opens a raw UDP socket on port 53 (needs lwip/sockets.h,
        # which esp_netif only pulls in privately).
        lwip
        event_bus
)