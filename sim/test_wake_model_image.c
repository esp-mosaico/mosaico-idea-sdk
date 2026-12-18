/* Invalid flash metadata must fail before ESP-SR allocates from its counts. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "mosaico_wake_model_image.h"
typedef struct {
    const uint8_t *data;
    size_t size;
    bool fail, digest_fail;
} image_t;
static bool read_image(const void *ctx, size_t offset, void *out, size_t size)
{
    const image_t *image = ctx;
    if (image->fail || offset > image->size || size > image->size - offset) {
        return false;
    }
    memcpy(out, image->data + offset, size);
    return true;
}
static bool digest_image(const void *ctx, size_t size, uint8_t digest[32])
{
    const image_t *image = ctx;
    assert(size == 96);
    if (image->digest_fail) return false;
    /* Stand-in for the ESP-IDF hash callback. Expose a payload change to
     * exercise the caller's comparison with the embedded digest. */
    memset(digest, image->data[size - 1], 32);
    return true;
}
static void u32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = value >> (i * 8);
}
int main(int argc, char **argv)
{
    uint8_t data[128] = {0};
    image_t image = {.data = data, .size = sizeof data};
    u32(data, 1); strcpy((char *)data + 4, "wn_test"); u32(data + 36, 1);
    strcpy((char *)data + 40, "weights"); u32(data + 72, 80); u32(data + 76, 16);
    assert(mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    uint8_t seal[36] = {96};
    assert(mosaico_wake_model_image_verified(read_image, digest_image, &image, sizeof data, seal));
    data[127] = 1;
    assert(mosaico_wake_model_image_verified(read_image, digest_image, &image, sizeof data, seal));
    data[95] = 1;
    assert(mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    assert(!mosaico_wake_model_image_verified(read_image, digest_image, &image, sizeof data, seal));
    data[95] = 0;
    assert(!mosaico_wake_model_image_verified(read_image, digest_image, &image, 95, seal));
    image.digest_fail = true;
    assert(!mosaico_wake_model_image_verified(read_image, digest_image, &image, sizeof data, seal));
    image.digest_fail = false;
    assert(!mosaico_wake_model_image_valid(read_image, &image, 79));
    u32(data, UINT32_MAX); assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    u32(data, 1); u32(data + 36, UINT32_MAX);
    assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    u32(data + 36, 1); u32(data + 72, UINT32_MAX);
    assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    u32(data + 72, 20); assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    u32(data + 72, 80); u32(data + 76, UINT32_MAX);
    assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    u32(data + 76, 16); memset(data + 40, 'x', 32);
    assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    memset(data + 40, 0, 32); strcpy((char *)data + 40, "weights"); image.fail = true;
    assert(!mosaico_wake_model_image_valid(read_image, &image, sizeof data));
    if (argc > 1) {
        FILE *file = fopen(argv[1], "rb"); assert(file);
        assert(fseek(file, 0, SEEK_END) == 0); long size = ftell(file); assert(size > 0);
        rewind(file); uint8_t *bytes = malloc((size_t)size); assert(bytes);
        assert(fread(bytes, 1, (size_t)size, file) == (size_t)size); fclose(file);
        image = (image_t){.data = bytes, .size = (size_t)size};
        assert(mosaico_wake_model_image_valid(read_image, &image, image.size)); free(bytes);
    }
    puts("wake_model_image: valid resource and malformed metadata checks passed");
    return 0;
}
