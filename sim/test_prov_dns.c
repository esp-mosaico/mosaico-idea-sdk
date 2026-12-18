/* Host unit tests for the captive-portal DNS reply builder. */
#undef NDEBUG   /* Assertions must fire even under a Release (-DNDEBUG) build. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "board_prov_dns.h"

/* 192.168.4.1 in network byte order. */
#define AP_IP_BE 0x0104a8c0u

/* Query for "captive.apple.com" A/IN, id 0x1234, RD set. */
static const uint8_t QUERY_A[] = {
    0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x07, 'c','a','p','t','i','v','e',
    0x05, 'a','p','p','l','e',
    0x03, 'c','o','m',
    0x00, 0x00, 0x01, 0x00, 0x01,
};

static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void test_a_query_gets_hijacked_answer(void)
{
    uint8_t out[512];
    size_t n = board_prov_dns_build_reply(QUERY_A, sizeof(QUERY_A), AP_IP_BE,
                                          out, sizeof(out));
    const size_t question_len = sizeof(QUERY_A);
    assert(n == question_len + 16u);        /* question echoed + 16-byte RR. */
    assert(out[0] == 0x12 && out[1] == 0x34);   /* echoed ID. */
    assert((out[2] & 0x80) != 0);           /* QR response (flags hi byte). */
    assert((out[2] & 0x04) != 0);           /* AA. */
    assert((out[2] & 0x01) != 0);           /* RD preserved (low bit of hi). */
    assert(be16(&out[6]) == 1);             /* ANCOUNT == 1. */

    const uint8_t *rr = &out[question_len];
    assert(rr[0] == 0xc0 && rr[1] == 0x0c);  /* name pointer. */
    assert(be16(&rr[2]) == 1);               /* TYPE A. */
    assert(be16(&rr[4]) == 1);               /* CLASS IN. */
    assert(be16(&rr[10]) == 4);              /* RDLENGTH. */
    uint32_t answer_ip;
    memcpy(&answer_ip, &rr[12], 4);
    assert(answer_ip == AP_IP_BE);           /* Resolves to the portal. */
}

static void test_aaaa_query_gets_empty_answer(void)
{
    uint8_t query[sizeof(QUERY_A)];
    memcpy(query, QUERY_A, sizeof(query));
    query[sizeof(query) - 3] = 28;           /* QTYPE AAAA. */
    uint8_t out[512];
    size_t n = board_prov_dns_build_reply(query, sizeof(query), AP_IP_BE,
                                          out, sizeof(out));
    assert(n == sizeof(query));              /* Question echoed, no RR. */
    assert((out[2] & 0x80) != 0);            /* Still a response. */
    assert(be16(&out[6]) == 0);              /* ANCOUNT == 0 -> client tries A. */
}

static void test_malformed_and_response_datagrams_are_dropped(void)
{
    uint8_t out[512];
    /* Too short. */
    assert(board_prov_dns_build_reply(QUERY_A, 5, AP_IP_BE, out, sizeof(out)) == 0);
    /* A response (QR set) must never be answered. */
    uint8_t response[sizeof(QUERY_A)];
    memcpy(response, QUERY_A, sizeof(response));
    response[2] |= 0x80;
    assert(board_prov_dns_build_reply(response, sizeof(response), AP_IP_BE,
                                      out, sizeof(out)) == 0);
    /* A label length that runs off the end of the datagram. */
    uint8_t truncated[] = { 0x00,0x01,0x01,0x00,0x00,0x01,0,0,0,0,0,0, 0x20, 'x' };
    assert(board_prov_dns_build_reply(truncated, sizeof(truncated), AP_IP_BE,
                                      out, sizeof(out)) == 0);
    /* A non-zero opcode (e.g. inverse query) is ignored. */
    uint8_t opcode[sizeof(QUERY_A)];
    memcpy(opcode, QUERY_A, sizeof(opcode));
    opcode[2] = 0x08;                        /* Opcode 1, QR 0. */
    assert(board_prov_dns_build_reply(opcode, sizeof(opcode), AP_IP_BE,
                                      out, sizeof(out)) == 0);
}

static void test_small_output_buffer_is_refused(void)
{
    uint8_t out[8];
    assert(board_prov_dns_build_reply(QUERY_A, sizeof(QUERY_A), AP_IP_BE,
                                      out, sizeof(out)) == 0);
}

int main(void)
{
    test_a_query_gets_hijacked_answer();
    test_aaaa_query_gets_empty_answer();
    test_malformed_and_response_datagrams_are_dropped();
    test_small_output_buffer_is_refused();
    printf("captive DNS reply builder tests passed\n");
    return 0;
}
