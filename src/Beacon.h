#pragma once

#include <Arduino.h>
#include <esp_netif.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <lwip/udp.h>

static const uint16_t BEACON_PORT = 51515;
static const char BEACON_TEXT[] = "discreet";

static void beaconSendNow(void *) {
  esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (!sta) return;
  struct netif *nif = netif_get_by_index(esp_netif_get_netif_impl_index(sta));
  if (!nif || !netif_is_up(nif) || ip4_addr_isany(netif_ip4_addr(nif))) return;

  struct udp_pcb *pcb = udp_new();
  if (!pcb) return;
  ip_set_option(pcb, SOF_BROADCAST);
  struct pbuf *p = pbuf_alloc(PBUF_TRANSPORT, sizeof(BEACON_TEXT) - 1, PBUF_RAM);
  if (p) {
    pbuf_take(p, BEACON_TEXT, sizeof(BEACON_TEXT) - 1);
    ip_addr_t everyone = IPADDR4_INIT(IPADDR_BROADCAST);
    udp_sendto_if(pcb, p, &everyone, BEACON_PORT, nif);
    pbuf_free(p);
  }
  udp_remove(pcb);
}

inline void beaconSend() { tcpip_try_callback(beaconSendNow, nullptr); }
