#pragma once
#include "esp_err.h"
#include "mosaico_board_product.h"
#include "mosaico_runtime.h"
#define BOARD_VIBE_SYNC_VALID     0x80000000u
#define BOARD_WIFI_REMEMBERED_MAX 4u
typedef struct {
    char ssid[33];
    char password[65];
} board_wifi_profile_t;
bool board_store_init(void);
bool board_store_deinit(void);
bool board_store_restore(mosaico_state_t *);
void board_store_persist(const mosaico_state_t *);
bool board_store_product_configure(const char *, const mosaico_board_product_state_t *);
bool board_store_product_save(void);
bool board_store_get_provisioned(void);
bool board_store_set_provisioned(bool);
uint32_t board_vibe_shared_sync_state(const mosaico_state_t *st);
bool board_vibe_shared_merge_state(mosaico_state_t *merged, bool has_local,
                                   bool has_sync, uint32_t vibe_sync,
                                   bool *vibe_changed);
size_t board_store_read_shared_wifi_profiles(
    board_wifi_profile_t profiles[BOARD_WIFI_REMEMBERED_MAX]);
bool board_store_read_shared_wifi(char ssid[33], char password[65]);
bool board_store_has_shared_wifi(void);
bool board_store_write_shared_wifi(const char *ssid, const char *password);
bool board_store_remove_shared_wifi(const char *ssid, bool clear_active_shared);
bool board_store_promote_shared_wifi(const char *ssid);
bool board_store_clear_shared_wifi(void);
bool board_store_shared_wifi_was_synced(void);
esp_err_t board_store_factory_reset(void);
