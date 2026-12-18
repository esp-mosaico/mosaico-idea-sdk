/* Owns: the pure check of a product's portal configuration.
 * Tested by: board_product_sim_services and the simulator, which compile it;
 * board_source_contracts (this file stays allocation- and log-free). */
#include "mosaico_board_product.h"

#include <limits.h>
#include <string.h>

static bool validation_fail(const char **reason, const char *message)
{
    if (reason != NULL) *reason = message;
    return false;
}

static bool portal_prefix_is_valid(const char *prefix)
{
    if (prefix == NULL) return true;

    size_t length = 0;
    while (length <= MOSAICO_BOARD_PORTAL_AP_PREFIX_MAX_BYTES &&
           prefix[length] != '\0') {
        const unsigned char character = (unsigned char)prefix[length];
        const bool ascii_alphanumeric =
                (character >= 'A' && character <= 'Z') ||
                (character >= 'a' && character <= 'z') ||
                (character >= '0' && character <= '9');
        if (!ascii_alphanumeric && character != '-') return false;
        length++;
    }
    return length > 0 && length <= MOSAICO_BOARD_PORTAL_AP_PREFIX_MAX_BYTES;
}

/* "/" then 1..63 unreserved URL characters or '/': it becomes a Location
 * header and is compared with request URIs. */
static bool station_home_is_valid(const mosaico_board_portal_config_t *portal)
{
    const char *home = portal->station_home;
    if (portal->handle_request == NULL || home[0] != '/') return false;
    size_t length = 1;
    while (length <= 64 && home[length] != '\0') {
        const unsigned char character = (unsigned char)home[length];
        const bool allowed = (character >= 'A' && character <= 'Z') ||
                             (character >= 'a' && character <= 'z') ||
                             (character >= '0' && character <= '9') ||
                             strchr("-._~/", character) != NULL;
        if (!allowed) return false;
        length++;
    }
    return length >= 2 && length <= 64;
}

bool mosaico_board_portal_config_validate(
        const mosaico_board_portal_config_t *portal,
        const char **reason)
{
    if (reason != NULL) *reason = NULL;
    if (portal == NULL) return true;

    if (!portal_prefix_is_valid(portal->ap_ssid_prefix)) {
        return validation_fail(
                reason,
                "SoftAP prefix must contain 1..10 ASCII letters, digits or '-'");
    }
    if ((portal->html == NULL) != (portal->html_size == 0)) {
        return validation_fail(
                reason,
                "custom portal HTML pointer and size must be supplied together");
    }
    if (portal->html_size > (size_t)INT_MAX) {
        return validation_fail(reason, "custom portal HTML is too large");
    }
    if (portal->content_encoding != NULL && portal->html == NULL) {
        return validation_fail(
                reason,
                "custom portal Content-Encoding requires custom HTML");
    }
    if (portal->content_encoding != NULL &&
        strcmp(portal->content_encoding, "gzip") != 0) {
        return validation_fail(
                reason, "custom portal Content-Encoding must be 'gzip'");
    }
    if (portal->request_body_limit > MOSAICO_BOARD_PORTAL_BODY_MAX_BYTES) {
        return validation_fail(reason, "portal request body limit is too large");
    }
    if (portal->response_limit > MOSAICO_BOARD_PORTAL_RESPONSE_MAX_BYTES) {
        return validation_fail(reason, "portal response limit is too large");
    }
    if (portal->station_home != NULL && !station_home_is_valid(portal)) {
        return validation_fail(
                reason,
                "portal station_home needs handle_request and a path of 2..64 "
                "URL-safe characters starting with '/'");
    }
    return true;
}
