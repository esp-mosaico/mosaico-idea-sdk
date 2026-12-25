/* Owns: synchronization between the framework's local NVS state/Wi-Fi and
 * Vibe Mode's shared sysmeta partition (vibe_prefs, settings, shared, wifi).
 * Tested by: board_product_store_reboot (sim/test_board_store.c),
 * network_owner (sim/test_network_owner.c), and hardware. */
#include "board_internal.h"

#include <stdio.h>
#include <string.h>
#include "nvs_flash.h"
#include "nvs.h"
#include "mosaico_shared.h"

#ifndef MOSAICO_BOARD_HAS_RETAINED_RECOVERY
#define MOSAICO_BOARD_HAS_RETAINED_RECOVERY 1
#endif

#define LOCAL_NS          "mosaico"
#define KEY_VIBE_WIFI     "vibe_wifi"
#define SYSMETA_PARTITION "sysmeta"
#define VIBE_PREFS_NS     "vibe_prefs"
#define VIBE_SETTINGS_NS  "settings"
#define VIBE_SHARED_NS    "shared"
#define VIBE_WIFI_NS      "wifi"

static bool vibe_sysmeta_ready(void)
{
    return nvs_flash_init_partition(SYSMETA_PARTITION) == ESP_OK;
}

static uint8_t vibe_snap_brightness(uint8_t bri)
{
    unsigned snapped = ((unsigned)bri + 10u) / 20u * 20u;
    if (snapped < 20u) snapped = 20u;
    if (snapped > 100u) snapped = 100u;
    return (uint8_t)snapped;
}

static uint16_t vibe_timeout_from_minutes(uint8_t minutes)
{
    if (minutes == 255u) return 0u;
    if (minutes == 1u) return 60u;
    if (minutes == 2u) return 120u;
    if (minutes == 5u) return 300u;
    if (minutes == 10u || minutes == 15u || minutes == 30u) return 600u;
    return 0xffffu;
}

static uint8_t vibe_minutes_from_timeout(uint32_t seconds)
{
    if (seconds == 0u) return 255u;
    if (seconds == 60u) return 1u;
    if (seconds == 120u || seconds == 180u) return 2u;
    if (seconds == 300u) return 5u;
    if (seconds == 600u) return 10u;
    return 0u;
}

uint32_t board_vibe_shared_sync_state(const mosaico_state_t *st)
{
    uint8_t synced_bri = 0u;
    uint16_t synced_to = 0xffffu;
    if (st == NULL || !vibe_sysmeta_ready()) {
        return BOARD_VIBE_SYNC_VALID | ((uint32_t)synced_to << 8);
    }

    nvs_handle_t vp;
    if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_PREFS_NS,
                                NVS_READWRITE, &vp) != ESP_OK) {
        return BOARD_VIBE_SYNC_VALID | ((uint32_t)synced_to << 8);
    }

    bool dirty = false;
    const uint32_t desired_lang = st->lang_en ? 1u : 2u;
    uint32_t cur_lang = 0u;
    if (nvs_get_u32(vp, "lang", &cur_lang) != ESP_OK ||
        cur_lang != desired_lang) {
        if (nvs_set_u32(vp, "lang", desired_lang) == ESP_OK) dirty = true;
    }

    const uint32_t desired_haptics = st->haptic_feedback ? 1u : 0u;
    uint32_t cur_haptics = 2u;
    if (nvs_get_u32(vp, "haptics", &cur_haptics) != ESP_OK ||
        cur_haptics != desired_haptics) {
        if (nvs_set_u32(vp, "haptics", desired_haptics) == ESP_OK) dirty = true;
    }

    uint32_t cur_bri = 0u;
    const bool have_bri =
        nvs_get_u32(vp, "brightness", &cur_bri) == ESP_OK &&
        cur_bri >= 20u && cur_bri <= 100u;
    const uint32_t desired_bri = vibe_snap_brightness(st->bri);
    if (have_bri || st->bri != MOSAICO_SPEC_BRI_MAX) {
        if (!have_bri || cur_bri != desired_bri) {
            if (nvs_set_u32(vp, "brightness", desired_bri) == ESP_OK) {
                dirty = true;
                cur_bri = desired_bri;
                synced_bri = (uint8_t)desired_bri;
            }
        } else {
            synced_bri = (uint8_t)cur_bri;
        }
    }

    uint32_t cur_to = 0u;
    const bool have_to =
        nvs_get_u32(vp, "timeout", &cur_to) == ESP_OK &&
        vibe_minutes_from_timeout(cur_to) != 0u;
    const uint16_t desired_to =
        vibe_timeout_from_minutes(st->idle_sleep_minutes);
    if (desired_to != 0xffffu) {
        if (!have_to || cur_to != desired_to) {
            if (nvs_set_u32(vp, "timeout", desired_to) == ESP_OK) {
                dirty = true;
                synced_to = desired_to;
            }
        } else {
            synced_to = (uint16_t)cur_to;
        }
    } else if (have_to) {
        synced_to = (uint16_t)cur_to;
    }

    uint32_t cur_ob = 0u;
    const esp_err_t ob_err = nvs_get_u32(vp, "onboarding", &cur_ob);
    if (st->skip_next && (ob_err != ESP_OK || cur_ob < 2u)) {
        if (nvs_set_u32(vp, "onboarding", 2u) == ESP_OK) dirty = true;
    } else if (ob_err == ESP_OK && cur_ob == 0u) {
        if (nvs_set_u32(vp, "onboarding", 1u) == ESP_OK) dirty = true;
    }

    if (dirty) (void)nvs_commit(vp);
    nvs_close(vp);
    return BOARD_VIBE_SYNC_VALID | (uint32_t)synced_bri | ((uint32_t)synced_to << 8);
}

bool board_vibe_shared_merge_state(mosaico_state_t *merged, bool has_local,
                                   bool has_sync, uint32_t vibe_sync,
                                   bool *vibe_changed)
{
    if (vibe_changed != NULL) *vibe_changed = false;
    if (merged == NULL || !vibe_sysmeta_ready()) return false;

    bool has_vibe = false;
    bool changed = false;
    bool have_lang = false;
    bool vibe_lang_en = false;

    nvs_handle_t vp;
    if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_PREFS_NS,
                                NVS_READONLY, &vp) == ESP_OK) {
        uint32_t lang = 0u;
        if (nvs_get_u32(vp, "lang", &lang) == ESP_OK &&
            (lang == 1u || lang == 2u)) {
            have_lang = true;
            vibe_lang_en = (lang == 1u);
            has_vibe = true;
        }
        uint32_t haptics = 0u;
        if (nvs_get_u32(vp, "haptics", &haptics) == ESP_OK &&
            haptics <= 1u) {
            const bool enabled = haptics != 0u;
            if (!has_local || merged->haptic_feedback != enabled) {
                merged->haptic_feedback = enabled;
                changed = true;
            }
            has_vibe = true;
        }
        uint32_t brightness = 0u;
        if (nvs_get_u32(vp, "brightness", &brightness) == ESP_OK &&
            brightness >= 20u && brightness <= 100u) {
            const uint8_t synced_bri = (uint8_t)(vibe_sync & 0xffu);
            if (!has_local || !has_sync ||
                synced_bri != (uint8_t)brightness) {
                if (merged->bri != (uint8_t)brightness) {
                    merged->bri = (uint8_t)brightness;
                    changed = true;
                }
            }
            has_vibe = true;
        }
        uint32_t timeout = 0u;
        if (nvs_get_u32(vp, "timeout", &timeout) == ESP_OK) {
            const uint8_t mapped_minutes =
                vibe_minutes_from_timeout(timeout);
            if (mapped_minutes != 0u) {
                const uint16_t synced_to =
                    (uint16_t)((vibe_sync >> 8) & 0xffffu);
                if (!has_local || !has_sync ||
                    synced_to != (uint16_t)timeout) {
                    if (merged->idle_sleep_minutes != mapped_minutes) {
                        merged->idle_sleep_minutes = mapped_minutes;
                        changed = true;
                    }
                }
                has_vibe = true;
            }
        }
        uint32_t onboarding = 0u;
        const esp_err_t ob_err = nvs_get_u32(vp, "onboarding", &onboarding);
        if ((ob_err == ESP_OK && onboarding == 2u) ||
            (ob_err != ESP_OK && have_lang)) {
            if (!has_local && !merged->skip_next) {
                merged->skip_next = true;
                changed = true;
            }
            has_vibe = true;
        }
        nvs_close(vp);
    }

    if (!have_lang) {
        nvs_handle_t vs;
        if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_SETTINGS_NS,
                                    NVS_READONLY, &vs) == ESP_OK) {
            uint8_t legacy_lang = 0u;
            if (nvs_get_u8(vs, "language", &legacy_lang) == ESP_OK &&
                legacy_lang <= 1u) {
                have_lang = true;
                vibe_lang_en = (legacy_lang == 1u);
                has_vibe = true;
                if (!has_local && !merged->skip_next) {
                    merged->skip_next = true;
                    changed = true;
                }
            }
            nvs_close(vs);
        }
    }

    if (have_lang && (!has_local || merged->lang_en != vibe_lang_en)) {
        merged->lang_en = vibe_lang_en;
        changed = true;
    }

    if (vibe_changed != NULL) *vibe_changed = changed;
    return has_vibe;
}

static bool vibe_ssid_valid(const char *ssid)
{
    if (ssid == NULL) return false;
    const size_t len = strnlen(ssid, 33u);
    if (len == 0u || len > 32u) return false;
    for (size_t i = 0; i < len; i++) {
        const unsigned char c = (unsigned char)ssid[i];
        if (c >= 0x80u || (c > 0x20u && c != 0x7fu)) return true;
    }
    return false;
}

static bool vibe_password_valid(const char *password)
{
    if (password == NULL) return false;
    const size_t len = strnlen(password, 65u);
    if (len == 0u) return true;
    if (len >= 8u && len <= 63u) {
        for (size_t i = 0; i < len; i++) {
            const unsigned char c = (unsigned char)password[i];
            if (c < 0x20u || c > 0x7eu) return false;
        }
        return true;
    }
    if (len != 64u) return false;
    for (size_t i = 0; i < 64u; i++) {
        const char c = password[i];
        if (!((c >= '0' && c <= '9') ||
              (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

static void vibe_mark_wifi_synced(void)
{
    nvs_handle_t local;
    if (nvs_open(LOCAL_NS, NVS_READWRITE, &local) != ESP_OK) return;
    uint8_t synced = 0u;
    if (nvs_get_u8(local, KEY_VIBE_WIFI, &synced) != ESP_OK || synced != 1u) {
        if (nvs_set_u8(local, KEY_VIBE_WIFI, 1u) == ESP_OK) {
            (void)nvs_commit(local);
        }
    }
    nvs_close(local);
}

static bool vibe_read_shared_wifi_via_api(char ssid[33], char password[65])
{
#if MOSAICO_BOARD_HAS_RETAINED_RECOVERY
    esp_err_t err = mosaico_shared_get("wifi_ssid", ssid, 33u);
    if (err != ESP_OK) return false;
    err = mosaico_shared_get("wifi_password", password, 65u);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        password[0] = '\0';
        err = ESP_OK;
    }
    if (err != ESP_OK || !vibe_ssid_valid(ssid) || !vibe_password_valid(password)) {
        memset(ssid, 0, 33u);
        memset(password, 0, 65u);
        return false;
    }
    return true;
#else
    /* Direct serial products have no Recovery sysmeta service. Their own
     * NVS/Wi-Fi path remains the source of credentials. */
    ssid[0] = password[0] = '\0';
    return false;
#endif
}

static bool vibe_read_wifi_pair(const char *ns, const char *ssid_key,
                                const char *pass_key,
                                char ssid[33], char password[65])
{
    nvs_handle_t h;
    if (nvs_open_from_partition(SYSMETA_PARTITION, ns, NVS_READONLY, &h) !=
        ESP_OK) {
        return false;
    }
    size_t ssid_len = 33u;
    size_t pass_len = 65u;
    esp_err_t err = nvs_get_str(h, ssid_key, ssid, &ssid_len);
    if (err == ESP_OK) {
        err = nvs_get_str(h, pass_key, password, &pass_len);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            password[0] = '\0';
            err = ESP_OK;
        }
    }
    nvs_close(h);
    if (err != ESP_OK || !vibe_ssid_valid(ssid) || !vibe_password_valid(password)) {
        memset(ssid, 0, 33u);
        memset(password, 0, 65u);
        return false;
    }
    return true;
}

static int vibe_profile_find(const board_wifi_profile_t *profiles, size_t count,
                             const char *ssid)
{
    if (ssid == NULL || ssid[0] == '\0') return -1;
    for (size_t i = 0; i < count; i++) {
        if (strcmp(profiles[i].ssid, ssid) == 0) return (int)i;
    }
    return -1;
}

static void vibe_secure_zero(void *ptr, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)ptr;
    while (len-- > 0u) *p++ = 0u;
}

static size_t vibe_profiles_load(
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX])
{
    memset(profiles, 0, sizeof(board_wifi_profile_t) * BOARD_WIFI_REMEMBERED_MAX);
    if (!vibe_sysmeta_ready()) return 0u;

    size_t count = 0u;
    char ssid[33] = {0};
    char password[65] = {0};
    if (vibe_read_shared_wifi_via_api(ssid, password) ||
        vibe_read_wifi_pair(VIBE_WIFI_NS, "ssid", "password", ssid, password)) {
        memcpy(profiles[0].ssid, ssid, sizeof(profiles[0].ssid));
        memcpy(profiles[0].password, password, sizeof(profiles[0].password));
        count = 1u;
    }

    for (unsigned i = 0u; i < BOARD_WIFI_REMEMBERED_MAX; i++) {
        char skey[8];
        char pkey[8];
        (void)snprintf(skey, sizeof(skey), "ssid_%u", i);
        (void)snprintf(pkey, sizeof(pkey), "pwd_%u", i);
        memset(ssid, 0, sizeof(ssid));
        memset(password, 0, sizeof(password));
        if (vibe_read_wifi_pair(VIBE_WIFI_NS, skey, pkey, ssid, password) &&
            vibe_profile_find(profiles, count, ssid) < 0 &&
            count < BOARD_WIFI_REMEMBERED_MAX) {
            memcpy(profiles[count].ssid, ssid, sizeof(profiles[count].ssid));
            memcpy(profiles[count].password, password,
                   sizeof(profiles[count].password));
            count++;
        }
    }
    vibe_secure_zero(password, sizeof(password));
    return count;
}

size_t board_store_read_shared_wifi_profiles(
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX])
{
    if (profiles == NULL) return 0u;
    const size_t count = vibe_profiles_load(profiles);
    if (count > 0u) vibe_mark_wifi_synced();
    return count;
}

bool board_store_has_shared_wifi(void)
{
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    const size_t count = vibe_profiles_load(profiles);
    vibe_secure_zero(profiles, sizeof(profiles));
    return count > 0u;
}

bool board_store_read_shared_wifi(char ssid[33], char password[65])
{
    if (ssid == NULL || password == NULL) return false;
    memset(ssid, 0, 33u);
    memset(password, 0, 65u);
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    const size_t count = board_store_read_shared_wifi_profiles(profiles);
    if (count == 0u) return false;
    memcpy(ssid, profiles[0].ssid, 33u);
    memcpy(password, profiles[0].password, 65u);
    vibe_secure_zero(profiles, sizeof(profiles));
    return true;
}

bool board_store_write_shared_wifi(const char *ssid, const char *password)
{
    if (!vibe_ssid_valid(ssid) || !vibe_password_valid(password)) {
        return false;
    }
    if (!vibe_sysmeta_ready()) return false;

    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    size_t count = vibe_profiles_load(profiles);
    const int existing = vibe_profile_find(profiles, count, ssid);
    const size_t last = existing >= 0
                            ? (size_t)existing
                            : (count < BOARD_WIFI_REMEMBERED_MAX
                                   ? count
                                   : BOARD_WIFI_REMEMBERED_MAX - 1u);
    for (size_t i = last; i > 0u; i--) {
        profiles[i] = profiles[i - 1u];
    }
    memset(&profiles[0], 0, sizeof(profiles[0]));
    strlcpy(profiles[0].ssid, ssid, sizeof(profiles[0].ssid));
    strlcpy(profiles[0].password, password, sizeof(profiles[0].password));
    if (existing < 0 && count < BOARD_WIFI_REMEMBERED_MAX) {
        count++;
    }

    nvs_handle_t h;
    if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_SHARED_NS,
                                NVS_READWRITE, &h) != ESP_OK) {
        vibe_secure_zero(profiles, sizeof(profiles));
        return false;
    }
    char cur_ssid[33] = {0};
    char cur_pass[65] = {0};
    size_t s_len = sizeof(cur_ssid);
    size_t p_len = sizeof(cur_pass);
    const bool same =
        nvs_get_str(h, "wifi_ssid", cur_ssid, &s_len) == ESP_OK &&
        nvs_get_str(h, "wifi_password", cur_pass, &p_len) == ESP_OK &&
        strcmp(cur_ssid, ssid) == 0 && strcmp(cur_pass, password) == 0;
    vibe_secure_zero(cur_pass, sizeof(cur_pass));
    esp_err_t err = ESP_OK;
    if (!same) {
        err = nvs_set_str(h, "wifi_ssid", ssid);
        if (err == ESP_OK) err = nvs_set_str(h, "wifi_password", password);
        if (err == ESP_OK) err = nvs_commit(h);
    }
    nvs_close(h);
    if (err != ESP_OK) {
        vibe_secure_zero(profiles, sizeof(profiles));
        return false;
    }

    nvs_handle_t hw;
    if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_WIFI_NS,
                                NVS_READWRITE, &hw) == ESP_OK) {
        if (nvs_erase_all(hw) == ESP_OK) {
            for (size_t i = 0u; i < count; i++) {
                char skey[8];
                char pkey[8];
                (void)snprintf(skey, sizeof(skey), "ssid_%u", (unsigned)i);
                (void)snprintf(pkey, sizeof(pkey), "pwd_%u", (unsigned)i);
                (void)nvs_set_str(hw, skey, profiles[i].ssid);
                (void)nvs_set_str(hw, pkey, profiles[i].password);
            }
            (void)nvs_commit(hw);
        }
        nvs_close(hw);
    }
    vibe_secure_zero(profiles, sizeof(profiles));

    nvs_handle_t vp;
    if (nvs_open_from_partition(SYSMETA_PARTITION, VIBE_PREFS_NS,
                                NVS_READWRITE, &vp) == ESP_OK) {
        uint32_t onboarding = 0u;
        if (nvs_get_u32(vp, "onboarding", &onboarding) == ESP_OK &&
            onboarding == 1u) {
            if (nvs_set_u32(vp, "onboarding", 2u) == ESP_OK) {
                (void)nvs_commit(vp);
            }
        }
        nvs_close(vp);
    }

    vibe_mark_wifi_synced();
    return true;
}

static bool vibe_persist_profile_pool(
    const board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX],
    size_t count,
    const char *shared_ssid,
    const char *shared_password,
    bool erase_shared)
{
    bool ok = true;
    nvs_handle_t hw;
    esp_err_t err = nvs_open_from_partition(SYSMETA_PARTITION, VIBE_WIFI_NS,
                                            NVS_READWRITE, &hw);
    if (err == ESP_OK) {
        err = nvs_erase_all(hw);
        for (size_t i = 0u; err == ESP_OK && i < count && i < BOARD_WIFI_REMEMBERED_MAX; i++) {
            char skey[8];
            char pkey[8];
            (void)snprintf(skey, sizeof(skey), "ssid_%u", (unsigned)i);
            (void)snprintf(pkey, sizeof(pkey), "pwd_%u", (unsigned)i);
            err = nvs_set_str(hw, skey, profiles[i].ssid);
            if (err == ESP_OK) err = nvs_set_str(hw, pkey, profiles[i].password);
        }
        if (err == ESP_OK) err = nvs_commit(hw);
        if (err != ESP_OK) ok = false;
        nvs_close(hw);
    } else if (err != ESP_ERR_NVS_NOT_FOUND || count > 0u) {
        ok = false;
    }

    nvs_handle_t hs;
    err = nvs_open_from_partition(SYSMETA_PARTITION, VIBE_SHARED_NS,
                                  NVS_READWRITE, &hs);
    if (err == ESP_OK) {
        if (erase_shared) {
            esp_err_t e1 = nvs_erase_key(hs, "wifi_ssid");
            if (e1 == ESP_ERR_NVS_NOT_FOUND) e1 = ESP_OK;
            esp_err_t e2 = nvs_erase_key(hs, "wifi_password");
            if (e2 == ESP_ERR_NVS_NOT_FOUND) e2 = ESP_OK;
            if (e1 != ESP_OK || e2 != ESP_OK || nvs_commit(hs) != ESP_OK) ok = false;
        } else if (shared_ssid != NULL && shared_ssid[0] != '\0') {
            esp_err_t e1 = nvs_set_str(hs, "wifi_ssid", shared_ssid);
            esp_err_t e2 = (e1 == ESP_OK)
                ? nvs_set_str(hs, "wifi_password", shared_password ? shared_password : "")
                : e1;
            if (e2 != ESP_OK || nvs_commit(hs) != ESP_OK) ok = false;
        }
        nvs_close(hs);
    } else if (err != ESP_ERR_NVS_NOT_FOUND || !erase_shared) {
        ok = false;
    }

    vibe_mark_wifi_synced();
    return ok;
}

bool board_store_remove_shared_wifi(const char *ssid, bool clear_active_shared)
{
    if (!vibe_sysmeta_ready()) return false;
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    size_t count = vibe_profiles_load(profiles);
    if (ssid != NULL && ssid[0] != '\0') {
        const int idx = vibe_profile_find(profiles, count, ssid);
        if (idx >= 0) {
            for (size_t i = (size_t)idx; i + 1u < count; i++) {
                profiles[i] = profiles[i + 1u];
            }
            memset(&profiles[--count], 0, sizeof(profiles[0]));
        }
    } else {
        memset(profiles, 0, sizeof(profiles));
        count = 0u;
    }

    bool erase_shared = clear_active_shared || count == 0u;
    const char *next_ssid = NULL;
    const char *next_pass = NULL;
    if (!erase_shared && ssid != NULL && ssid[0] != '\0') {
        char cur_s[33] = {0};
        char cur_p[65] = {0};
        if (vibe_read_shared_wifi_via_api(cur_s, cur_p) && strcmp(cur_s, ssid) == 0) {
            next_ssid = profiles[0].ssid;
            next_pass = profiles[0].password;
        }
        vibe_secure_zero(cur_p, sizeof(cur_p));
    }

    const bool ok = vibe_persist_profile_pool(profiles, count, next_ssid, next_pass, erase_shared);
    vibe_secure_zero(profiles, sizeof(profiles));
    return ok;
}

bool board_store_promote_shared_wifi(const char *ssid)
{
    if (!vibe_ssid_valid(ssid) || !vibe_sysmeta_ready()) return false;
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX] = {0};
    const size_t count = vibe_profiles_load(profiles);
    const int idx = vibe_profile_find(profiles, count, ssid);
    if (idx < 0) {
        vibe_secure_zero(profiles, sizeof(profiles));
        return false;
    }
    if (idx == 0) {
        char cur_s[33] = {0};
        char cur_p[65] = {0};
        const bool already_primary =
            vibe_read_shared_wifi_via_api(cur_s, cur_p) &&
            strcmp(cur_s, profiles[0].ssid) == 0;
        vibe_secure_zero(cur_p, sizeof(cur_p));
        if (already_primary) {
            vibe_secure_zero(profiles, sizeof(profiles));
            return true;
        }
    } else {
        board_wifi_profile_t chosen = profiles[idx];
        for (size_t i = (size_t)idx; i > 0u; i--) {
            profiles[i] = profiles[i - 1u];
        }
        profiles[0] = chosen;
    }
    const bool ok = vibe_persist_profile_pool(
        profiles, count, profiles[0].ssid, profiles[0].password, false);
    vibe_secure_zero(profiles, sizeof(profiles));
    return ok;
}

bool board_store_clear_shared_wifi(void)
{
    if (!vibe_sysmeta_ready()) return false;
    bool ok = true;

    nvs_handle_t hs;
    esp_err_t err = nvs_open_from_partition(SYSMETA_PARTITION, VIBE_SHARED_NS,
                                            NVS_READWRITE, &hs);
    if (err == ESP_OK) {
        esp_err_t e1 = nvs_erase_key(hs, "wifi_ssid");
        if (e1 == ESP_ERR_NVS_NOT_FOUND) e1 = ESP_OK;
        esp_err_t e2 = nvs_erase_key(hs, "wifi_password");
        if (e2 == ESP_ERR_NVS_NOT_FOUND) e2 = ESP_OK;
        if (e1 != ESP_OK || e2 != ESP_OK || nvs_commit(hs) != ESP_OK) ok = false;
        nvs_close(hs);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ok = false;
    }

    nvs_handle_t hw;
    err = nvs_open_from_partition(SYSMETA_PARTITION, VIBE_WIFI_NS,
                                  NVS_READWRITE, &hw);
    if (err == ESP_OK) {
        if (nvs_erase_all(hw) != ESP_OK || nvs_commit(hw) != ESP_OK) ok = false;
        nvs_close(hw);
    } else if (err != ESP_ERR_NVS_NOT_FOUND) {
        ok = false;
    }

    vibe_mark_wifi_synced();
    return ok;
}

bool board_store_shared_wifi_was_synced(void)
{
    nvs_handle_t h;
    if (nvs_open(LOCAL_NS, NVS_READONLY, &h) != ESP_OK) return false;
    uint8_t v = 0u;
    const esp_err_t err = nvs_get_u8(h, KEY_VIBE_WIFI, &v);
    nvs_close(h);
    return err == ESP_OK && v != 0u;
}

static esp_err_t clear_shared_preferences(void)
{
    esp_err_t err = nvs_flash_init_partition(SYSMETA_PARTITION);
    if (!MOSAICO_BOARD_HAS_RETAINED_RECOVERY && err == ESP_ERR_NOT_FOUND) {
        return ESP_OK;
    }
    if (err != ESP_OK) {
        return err;
    }
    static const char *const namespaces[] = {
        VIBE_PREFS_NS, VIBE_SETTINGS_NS, VIBE_WIFI_NS, VIBE_SHARED_NS,
    };
    for (size_t i = 0; i < sizeof(namespaces) / sizeof(namespaces[0]); i++) {
        nvs_handle_t h;
        err = nvs_open_from_partition(SYSMETA_PARTITION, namespaces[i],
                                      NVS_READONLY, &h);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            continue;
        }
        if (err != ESP_OK) {
            return err;
        }
        nvs_close(h);
        err = nvs_open_from_partition(SYSMETA_PARTITION, namespaces[i],
                                      NVS_READWRITE, &h);
        if (err != ESP_OK) {
            return err;
        }
        err = nvs_erase_all(h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
        nvs_close(h);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static mosaico_board_factory_reset_prepare_fn s_factory_reset_prepare_cb;
static void *s_factory_reset_prepare_ctx;

void mosaico_board_set_factory_reset_prepare_cb(
        mosaico_board_factory_reset_prepare_fn cb, void *user_context)
{
    s_factory_reset_prepare_cb = cb;
    s_factory_reset_prepare_ctx = user_context;
}

esp_err_t board_store_factory_reset(void)
{
    /* When a product installs a scoped reset-prepare hook (e.g. writing a
     * durable cleanup marker for retained Recovery), let it run before
     * clearing shared preferences and skip wholesale NVS partition erase. */
    if (s_factory_reset_prepare_cb != NULL) {
        esp_err_t err = s_factory_reset_prepare_cb(s_factory_reset_prepare_ctx);
        if (err != ESP_OK) {
            return err;
        }
        return clear_shared_preferences();
    }
    /* Shared credentials and onboarding can be imported on the next boot.
     * Preserve the application NVS if the shared cleanup did not complete. */
    esp_err_t err = clear_shared_preferences();
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_flash_deinit();
    if (err != ESP_OK) {
        return err;
    }
    return nvs_flash_erase();
}
