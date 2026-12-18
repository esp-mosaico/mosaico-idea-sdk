/**
 * Captive-portal DNS hijack for the provisioning SoftAP.
 *
 * While the setup AP is up, every DNS lookup from a joined phone must resolve
 * to the portal address so the operating system's captive-portal probe fails
 * and the setup sheet opens automatically. The reply builder is split into a
 * pure, dependency-free translation unit so it can be unit-tested on the host;
 * the UDP:53 responder task lives in board_prov_dns.c.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Build an authoritative A-record reply that points a DNS query at ip_be.
 *
 * `query`/`query_len` is one received UDP datagram. `ip_be` is the portal
 * IPv4 address in network byte order. The reply is written into `out`
 * (capacity `out_cap`) and its length is returned, or 0 when the datagram is
 * not a standard question this server should answer (malformed, a response,
 * a non-zero opcode, or no question). A/ANY questions get one answer record;
 * any other qtype (for example AAAA) gets a valid empty answer so the client
 * falls back to an A lookup instead of treating the network as working.
 */
size_t board_prov_dns_build_reply(const uint8_t *query, size_t query_len,
                                  uint32_t ip_be, uint8_t *out,
                                  size_t out_cap);

/* Start/stop the UDP:53 responder bound to the AP address (network byte
 * order). Both are idempotent and safe from the network owner task. */
bool board_prov_dns_start(uint32_t ap_ip_be);
void board_prov_dns_stop(void);

#ifdef __cplusplus
}
#endif
