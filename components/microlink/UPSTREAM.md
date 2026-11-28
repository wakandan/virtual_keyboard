Vendored from https://github.com/CamM2325/microlink at commit 216da3300f0493b0860247d43f7af5ce29df63a5 (2026-03-17).
Unofficial Tailscale client for ESP32. MIT license (see LICENSE). Not affiliated with Tailscale Inc.
wireguard_lwip was moved from components/microlink/components/ to components/ so ESP-IDF finds it.

Local patches:
- src/ml_coord.c: when parsing MapResponse/RegisterResponse, treat a '{' at offset 4 as the
  JSON start before scanning. A 4-byte length prefix can contain 0x7B itself (seen with a
  32891-byte MapResponse), which made upstream's "first '{'" scan start parsing inside the prefix.
- components/wireguard_lwip/src/wireguard-platform.h: WIREGUARD_MAX_PEERS follows
  CONFIG_ML_MAX_PEERS (was fixed at 16, so raising MicroLink's limit alone would overflow).
- include/microlink_internal.h + Kconfig: ML_DERP_REGION / ML_DERP_HOST are Kconfig options
  (CONFIG_ML_DERP_REGION, CONFIG_ML_DERP_HOST) instead of a hard-coded Dallas relay.
- wireguard_lwip/src/wireguardif.c: decrypted packets go to netif->input (tcpip_input) instead of
  ip_input(), which ran lwIP's TCP code on MicroLink's wg_mgr task and crashed the board during
  large uploads over the tunnel (FreeRTOS tick ISR StoreProhibited). Per-packet printf -> WG_DEBUG.
- src/ml_wg_mgr.c: WG UDP output from outside the TCPIP thread is queued onto it with
  tcpip_try_callback() instead of calling raw udp_sendto() from another task.
