/* The parts of Project Nayuki's QR Code generator library (as bundled in
 * LVGL 9.5, src/libs/qrcode/qrcodegen.h) that lv_qrcode uses, renamed so
 * that it can be linked next to LVGL. See mosaico_qr_qrcodegen.c for
 * its licence. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum mosaico_qrgen_ecc {
  MOSAICO_QRGEN_ECC_LOW = 0,
  MOSAICO_QRGEN_ECC_MEDIUM,
  MOSAICO_QRGEN_ECC_QUARTILE,
  MOSAICO_QRGEN_ECC_HIGH,
};

#define MOSAICO_QRGEN_MASK_AUTO (-1)
#define MOSAICO_QRGEN_VERSION_MIN 1
#define MOSAICO_QRGEN_VERSION_MAX 40
#define MOSAICO_QRGEN_BUFFER_LEN_FOR_VERSION(n) ((((n) * 4 + 17) * ((n) * 4 + 17) + 7) / 8 + 1)
#define MOSAICO_QRGEN_BUFFER_LEN_MAX MOSAICO_QRGEN_BUFFER_LEN_FOR_VERSION(MOSAICO_QRGEN_VERSION_MAX)

/* qrcodegen_encodeBinary() */
bool mosaico_qrgen_encode_binary(uint8_t data_and_temp[], size_t data_len, uint8_t qrcode[],
                                 enum mosaico_qrgen_ecc ecl, int min_version, int max_version, int mask,
                                 bool boost_ecl);
/* qrcodegen_getModule() */
bool mosaico_qrgen_get_module(const uint8_t qrcode[], int x, int y);
/* qrcodegen_getMinFitVersion() and qrcodegen_version2size(), LVGL's additions. */
int mosaico_qrgen_min_fit_version(enum mosaico_qrgen_ecc ecl, size_t data_len);
int mosaico_qrgen_version2size(int version);
