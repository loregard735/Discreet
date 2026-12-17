#pragma once
// The board rarely receives multicast queries over Wi-Fi (measured 2026-12-17: 1 of 72
// answered, against 80 of 80 sent straight to its IP), so a computer asking for
// discreet.local often gets no reply. Sending works: listeners that cache
// announcements (Avahi, for one) keep the name as long as it is repeated within its TTL.

#include <Arduino.h>
#include <esp_netif.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <lwip/udp.h>

static const uint16_t MDNS_PORT = 5353;
static const uint8_t MDNS_TTL_S = 120;

static void mdnsAnnounceSend(void *) {
  esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!sta) return;
  struct netif *nif = netif_get_by_index(esp_netif_get_netif_impl_index(sta));
  if (!nif || !netif_is_up(nif) || ip4_addr_isany(netif_ip4_addr(nif))) return;

  struct __attribute__((packed)) {
    uint16_t id = 0;
    uint16_t flags = PP_HTONS(0x8400);
    uint16_t questions = 0;
    uint16_t answers = PP_HTONS(1);
    uint16_t authorities = 0;
    uint16_t additionals = 0;
    char name[16] = "\x08" "discreet" "\x05" "local";
    uint16_t typeA = PP_HTONS(1);
    uint16_t classInFlushCache = PP_HTONS(0x8001);
    uint32_t ttl = PP_HTONL(MDNS_TTL_S);
    uint16_t addressLength = PP_HTONS(4);
    uint32_t address;
  } pkt;
  static_assert(sizeof(pkt) == 42, "mDNS A record layout");
  pkt.address = netif_ip4_addr(nif)->addr;

  struct udp_pcb *pcb = udp_new();
  if (!pcb) return;
  // Receivers drop mDNS responses that do not come from port 5353. The responder
  // already holds that port, so set it on this send-only pcb instead of binding it.
  pcb->local_port = MDNS_PORT;
  udp_set_multicast_ttl(pcb, 255);
  struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof(pkt), PBUF_RAM);
  if (p) {
    pbuf_take(p, &pkt, sizeof(pkt));
    ip_addr_t group = IPADDR4_INIT_BYTES(224, 0, 0, 251);
    udp_sendto_if(pcb, p, &group, MDNS_PORT, nif);
    pbuf_free(p);
  }
  udp_remove(pcb);
}

inline void mdnsAnnounce() { tcpip_try_callback(mdnsAnnounceSend, nullptr); }
