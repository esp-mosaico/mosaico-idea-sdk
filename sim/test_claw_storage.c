/* Exercise the real storage owner without accessing a disk or a device. */
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "storage_fakes.h"

static int directory_errno, stat_errno;
static bool existing_directory;
static unsigned format_calls, mount_calls, reclaim_calls, nvs_calls;
static esp_err_t mount_result;
static mosaico_nand_storage_recoverability_t mount_recoverability;

static int storage_mkdir(const char *path, mode_t mode)
{
    (void)path; (void)mode;
    errno = directory_errno;
    return directory_errno ? -1 : 0;
}

static int storage_stat(const char *path, struct stat *st)
{
    (void)path;
    if (stat_errno) { errno = stat_errno; return -1; }
    memset(st, 0, sizeof(*st));
    st->st_mode = existing_directory ? S_IFDIR : S_IFREG;
    return 0;
}

#define mkdir storage_mkdir
#define stat(path, st) storage_stat(path, st)
#include "../components/esp_claw_runtime/src/claw_storage.c"
#undef mkdir
#undef stat

static void reset(void)
{
    memset(&s_nand, 0, sizeof(s_nand));
    s_probe[0] = '\0';
    directory_errno = stat_errno = 0;
    existing_directory = true;
    format_calls = mount_calls = reclaim_calls = nvs_calls = 0;
    mount_result = ESP_OK;
    mount_recoverability = MOSAICO_NAND_STORAGE_FORMAT_NOT_NEEDED;
}

esp_err_t mosaico_nand_storage_mount(const mosaico_nand_storage_config_t *config)
{
    assert(config == NULL);
    ++mount_calls;
    return mount_result;
}
esp_err_t mosaico_nand_storage_format(const mosaico_nand_storage_config_t *config)
{
    (void)config;
    ++format_calls;
    return ESP_OK;
}
mosaico_nand_storage_recoverability_t mosaico_nand_storage_recoverability(void)
{
    return mount_recoverability;
}
esp_err_t mosaico_nand_storage_reclaim(void)
{
    ++reclaim_calls;
    return ESP_OK;
}
const char *esp_err_to_name(esp_err_t e) { (void)e; return "test-error"; }
uint32_t esp_random(void) { return 123; }
esp_err_t nvs_open(const char *n, int m, nvs_handle_t *h)
{ (void)n; (void)m; (void)h; ++nvs_calls; return ESP_FAIL; }
esp_err_t nvs_get_u32(nvs_handle_t h, const char *k, uint32_t *v)
{ (void)h; (void)k; (void)v; return ESP_FAIL; }
esp_err_t nvs_set_u32(nvs_handle_t h, const char *k, uint32_t v)
{ (void)h; (void)k; (void)v; return ESP_FAIL; }
esp_err_t nvs_commit(nvs_handle_t h) { (void)h; return ESP_FAIL; }
void nvs_close(nvs_handle_t h) { (void)h; }

int main(void)
{
    /* Normal mount succeeds via mosaico_nand_storage_mount(NULL), never formats, and is idempotent. */
    reset();
    assert(nand_mount() == ESP_OK);
    assert(mount_calls == 1 && format_calls == 0 && s_nand.mounted);
    assert(strcmp(claw_storage_probe(), "mounted") == 0);
    assert(nand_mount() == ESP_OK && mount_calls == 1);

    /* Mount failures report recoverability, never format, and never touch NVS. */
    const struct {
        mosaico_nand_storage_recoverability_t rec;
        const char *expect;
    } mount_cases[] = {
        {MOSAICO_NAND_STORAGE_RECOVERABLE_FORMAT, "nand:format:"},
        {MOSAICO_NAND_STORAGE_RETRYABLE_IO,       "nand:io:"},
        {MOSAICO_NAND_STORAGE_HARDWARE_OR_UNKNOWN,"nand:hw:"},
    };
    for (size_t i = 0; i < sizeof(mount_cases) / sizeof(mount_cases[0]); ++i) {
        reset();
        mount_result = ESP_FAIL;
        mount_recoverability = mount_cases[i].rec;
        assert(claw_storage_start() == ESP_FAIL);
        assert(!s_nand.mounted && format_calls == 0 && nvs_calls == 0);
        assert(strstr(claw_storage_probe(), mount_cases[i].expect) != NULL);
    }

    /* Directory creation / corruption errors fail closed without formatting or claiming NVS. */
    const int failures[] = {EBADMSG, EIO, ENOSPC};
    for (size_t i = 0; i < sizeof(failures) / sizeof(failures[0]); ++i) {
        reset();
        directory_errno = failures[i];
        assert(claw_storage_start() == ESP_FAIL);
        assert(format_calls == 0 && nvs_calls == 0);
        assert(strstr(claw_storage_probe(), "mkdir errno") != NULL);
    }
    reset();
    directory_errno = EEXIST;
    assert(data_directory_ready());
    existing_directory = false;
    assert(!data_directory_ready() && errno == ENOTDIR);
    stat_errno = EIO;
    assert(!data_directory_ready() && errno == EIO);
    return 0;
}
