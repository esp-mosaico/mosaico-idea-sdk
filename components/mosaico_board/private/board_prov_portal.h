/**
 * Embedded responses for the SoftAP provisioning portal.
 *
 * The default portal body has static storage duration and is gzip encoded;
 * callers must use its explicit size. The connecting response is a
 * null-terminated UTF-8 string.
 */
#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

const char *board_prov_portal_html(void);
size_t board_prov_portal_html_size(void);
const char *board_prov_portal_content_encoding(void);
const char *board_prov_connecting_html(void);

#ifdef __cplusplus
}
#endif
