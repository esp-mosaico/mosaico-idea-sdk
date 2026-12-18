/* Owns: the pure DNS reply builder of the captive portal.
 * Tested by: captive_dns_reply (sim/test_prov_dns.c compiles it). */
/**
 * Pure DNS reply builder for the captive-portal hijack (host-testable).
 *
 * Parses one inbound query datagram and produces an authoritative reply that
 * resolves the requested name to a single IPv4 address. No lwIP, sockets or
 * RTOS dependency, so the same logic is exercised by sim/test_prov_dns.c.
 */
#include "board_prov_dns.h"

#include <stdbool.h>
#include <string.h>

#define DNS_HEADER_LEN 12u
#define DNS_QR_MASK 0x8000u
#define DNS_OPCODE_MASK 0x7800u
#define DNS_RD_MASK 0x0100u
#define DNS_AA_MASK 0x0400u
#define DNS_TYPE_A 1u
#define DNS_TYPE_ANY 255u
#define DNS_CLASS_IN 1u
#define DNS_ANSWER_TTL 30u

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void write_u16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)(value & 0xffu);
}

/* Return the offset just past the first question (its QTYPE/QCLASS), or 0 if
 * the question is malformed or runs past the datagram. Compression pointers
 * are not expected inside a query and are rejected. */
static size_t question_end(const uint8_t *query, size_t query_len,
                           uint16_t *out_qtype)
{
    size_t offset = DNS_HEADER_LEN;
    while (offset < query_len) {
        uint8_t label_len = query[offset];
        if (label_len == 0) {
            offset += 1;                 /* Root label terminator. */
            if (offset + 4u > query_len) return 0;
            if (out_qtype != NULL) *out_qtype = read_u16(&query[offset]);
            return offset + 4u;          /* Skip QTYPE + QCLASS. */
        }
        if ((label_len & 0xc0u) != 0) return 0;   /* No pointers in a query. */
        offset += 1u + label_len;
    }
    return 0;
}

size_t board_prov_dns_build_reply(const uint8_t *query, size_t query_len,
                                  uint32_t ip_be, uint8_t *out,
                                  size_t out_cap)
{
    if (query == NULL || out == NULL || query_len < DNS_HEADER_LEN) return 0;

    const uint16_t flags = read_u16(&query[2]);
    if (flags & DNS_QR_MASK) return 0;             /* Already a response. */
    if (flags & DNS_OPCODE_MASK) return 0;         /* Only standard queries. */
    if (read_u16(&query[4]) < 1u) return 0;        /* QDCOUNT must be >= 1. */

    uint16_t qtype = 0;
    const size_t q_end = question_end(query, query_len, &qtype);
    if (q_end == 0) return 0;

    const bool answer = qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY;
    const size_t answer_len = answer ? 16u : 0u;   /* ptr+type+class+ttl+rd. */
    const size_t reply_len = q_end + answer_len;
    if (reply_len > out_cap) return 0;

    /* Header: echo the ID, mark it an authoritative response, preserve RD,
     * one question, and one answer only when we actually resolve it. */
    memcpy(out, query, q_end);
    write_u16(&out[2], (uint16_t)(DNS_QR_MASK | DNS_AA_MASK |
                                  (flags & DNS_RD_MASK)));
    write_u16(&out[4], 1u);                         /* QDCOUNT */
    write_u16(&out[6], answer ? 1u : 0u);           /* ANCOUNT */
    write_u16(&out[8], 0u);                          /* NSCOUNT */
    write_u16(&out[10], 0u);                         /* ARCOUNT */

    if (answer) {
        uint8_t *rr = &out[q_end];
        rr[0] = 0xc0; rr[1] = 0x0c;                  /* Name pointer to Q. */
        write_u16(&rr[2], DNS_TYPE_A);
        write_u16(&rr[4], DNS_CLASS_IN);
        rr[6] = 0; rr[7] = 0;
        write_u16(&rr[8], DNS_ANSWER_TTL);           /* 32-bit TTL, top=0. */
        write_u16(&rr[10], 4u);                      /* RDLENGTH */
        memcpy(&rr[12], &ip_be, 4);                  /* RDATA already BE. */
    }
    return reply_len;
}
