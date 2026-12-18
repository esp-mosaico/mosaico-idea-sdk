// SPDX-License-Identifier: Apache-2.0
/* Owns: ESP-Claw's data directory on the shared board SPI NAND (/nand/claw).
 * Mounting goes strictly through the BSP's mosaico_nand_storage component so
 * Vibe Mode 0.5.1+ and application runtimes share one LittleFS volume, QIO
 * 80 MHz SPI2 configuration, 128 KiB PSRAM read cache, and 2% bad-block reserve.
 * Never formats NAND automatically; mount or directory errors fail closed and
 * keep UI/Recovery available for explicit user-confirmed recovery.
 *
 * The data directory belongs to the NVS that configured it: a data id is
 * kept both in NVS and next to the directory. A factory reset erases NVS, so the
 * next start finds no id (or another one) and empties the directory before
 * the runtime reads it: memory, sessions and files do not outlive a reset. */
#include "claw_storage.h"

#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mosaico_nand_storage.h"
#include "nvs.h"

#define CLAW_STORAGE_NVS_NAMESPACE "claw_rt"
#define CLAW_STORAGE_NVS_DATA_ID "data_id"
/* Outside the data directory, which the management WebUI serves. */
#define CLAW_STORAGE_OWNER_FILE CLAW_STORAGE_BASE "/.claw_owner"

static const char *TAG = "claw_storage";

static struct {
    bool mounted;
} s_nand;

/* Kept for the runtime log. Early boot lines are pushed out of the Iris
 * ring by the display scheduler, so the diagnosis has to travel in the
 * line that is still there when the host connects. */
static char s_probe[128];

const char *claw_storage_probe(void)
{
    return s_probe[0] ? s_probe : "none";
}

static void set_probe(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    (void)vsnprintf(s_probe, sizeof(s_probe), fmt, args);
    va_end(args);
}

static esp_err_t nand_mount(void)
{
    if (s_nand.mounted) return ESP_OK;
    const esp_err_t err = mosaico_nand_storage_mount(NULL);
    if (err != ESP_OK) {
        const mosaico_nand_storage_recoverability_t rec =
            mosaico_nand_storage_recoverability();
        const char *tag = (rec == MOSAICO_NAND_STORAGE_RECOVERABLE_FORMAT) ? "format"
                        : (rec == MOSAICO_NAND_STORAGE_RETRYABLE_IO)       ? "io"
                                                                           : "hw";
        set_probe("nand:%s:%s", tag, esp_err_to_name(err));
        ESP_LOGW(TAG, "NAND LittleFS mount failed (%s, rec=%d); keeping UI/Recovery available",
                 esp_err_to_name(err), (int)rec);
        return err;
    }
    set_probe("mounted");
    s_nand.mounted = true;
    ESP_LOGI(TAG, "NAND LittleFS mounted read-write via mosaico_nand_storage");
    return ESP_OK;
}

/* Remove everything below path, keeping path itself. */
static esp_err_t empty_directory(const char *path)
{
    DIR *dir = opendir(path);
    if (!dir) return errno == ENOENT ? ESP_OK : ESP_FAIL;
    esp_err_t result = ESP_OK;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        char child[256];
        if (snprintf(child, sizeof(child), "%s/%s", path, entry->d_name) >= (int)sizeof(child)) {
            result = ESP_ERR_INVALID_SIZE;
            continue;
        }
        struct stat st;
        if (stat(child, &st) != 0) {
            result = ESP_FAIL;
        } else if (S_ISDIR(st.st_mode)) {
            if (empty_directory(child) != ESP_OK || rmdir(child) != 0) result = ESP_FAIL;
        } else if (unlink(child) != 0) {
            result = ESP_FAIL;
        }
    }
    closedir(dir);
    return result;
}

static uint32_t read_owner_file(void)
{
    FILE *file = fopen(CLAW_STORAGE_OWNER_FILE, "r");
    if (!file) return 0;
    uint32_t id = 0;
    if (fscanf(file, "%" SCNx32, &id) != 1) id = 0;
    fclose(file);
    return id;
}

static esp_err_t write_owner_file(uint32_t id)
{
    FILE *file = fopen(CLAW_STORAGE_OWNER_FILE, "w");
    if (!file) return ESP_FAIL;
    const bool written = fprintf(file, "%08" PRIx32 "\n", id) > 0;
    return fclose(file) == 0 && written ? ESP_OK : ESP_FAIL;
}

/* Keep the directory only when it carries the data id this NVS holds. */
static esp_err_t claim_data_directory(void)
{
    nvs_handle_t nvs;
    ESP_RETURN_ON_ERROR(nvs_open(CLAW_STORAGE_NVS_NAMESPACE, NVS_READWRITE, &nvs),
                        TAG, "open NVS");
    uint32_t nvs_id = 0;
    esp_err_t err = nvs_get_u32(nvs, CLAW_STORAGE_NVS_DATA_ID, &nvs_id);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        nvs_id = 0;
        err = ESP_OK;
    }
    bool reclaimed_needed = false;
    if (err == ESP_OK && (nvs_id == 0 || read_owner_file() != nvs_id)) {
        ESP_LOGW(TAG, "%s belongs to no configured device (first start or factory reset); "
                      "emptying it", CLAW_STORAGE_DATA_DIR);
        err = empty_directory(CLAW_STORAGE_DATA_DIR);
        while (err == ESP_OK && nvs_id == 0) nvs_id = esp_random();
        if (err == ESP_OK) err = write_owner_file(nvs_id);
        if (err == ESP_OK) err = nvs_set_u32(nvs, CLAW_STORAGE_NVS_DATA_ID, nvs_id);
        if (err == ESP_OK) err = nvs_commit(nvs);
        if (err == ESP_OK) reclaimed_needed = true;
    }
    nvs_close(nvs);
    if (reclaimed_needed) {
        /* All file/directory handles are closed; TRIM unreachable pages. */
        esp_err_t rerr = mosaico_nand_storage_reclaim();
        if (rerr != ESP_OK && rerr != ESP_ERR_NOT_SUPPORTED) {
            ESP_LOGW(TAG, "NAND post-reset reclaim: %s", esp_err_to_name(rerr));
        }
    }
    return err;
}

static bool data_directory_ready(void)
{
    if (mkdir(CLAW_STORAGE_DATA_DIR, 0755) == 0) return true;
    if (errno == EEXIST) {
        struct stat st;
        if (stat(CLAW_STORAGE_DATA_DIR, &st) != 0) return false;
        if (S_ISDIR(st.st_mode)) return true;
        errno = ENOTDIR;
    }
    return false;
}

esp_err_t claw_storage_start(void)
{
    ESP_RETURN_ON_ERROR(nand_mount(), TAG, "mount NAND");
    if (!data_directory_ready()) {
        const int mkdir_errno = errno;
        ESP_LOGE(TAG, "create %s: errno %d; preserving NAND data",
                 CLAW_STORAGE_DATA_DIR, mkdir_errno);
        set_probe("mkdir errno %d", mkdir_errno);
        return ESP_FAIL;
    }
    return claim_data_directory();
}
