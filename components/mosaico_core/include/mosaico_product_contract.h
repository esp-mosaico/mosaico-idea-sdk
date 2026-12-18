/**
 * Immutable build-time product contract generated from product.json.
 *
 * The tables point to process-lifetime constants and require no allocation.
 */
#ifndef MOSAICO_PRODUCT_CONTRACT_H
#define MOSAICO_PRODUCT_CONTRACT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "mosaico_product.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MOSAICO_PRODUCT_CONTRACT_ABI_VERSION 1u

typedef struct mosaico_product_contract_mode {
  const char *id;
  const char *zh;
  const char *en;
  uint8_t style_count;
  uint8_t reserved[3];
} mosaico_product_contract_mode_t;

typedef struct mosaico_product_contract_copy {
  const char *id;
  const char *zh;
  const char *en;
} mosaico_product_contract_copy_t;

typedef struct mosaico_product_contract_style {
  const char *id;
  const char *zh;
  const char *en;
  uint8_t mode_index;
  uint8_t style_index;
  uint8_t reserved[2];
} mosaico_product_contract_style_t;

typedef struct mosaico_product_contract_region {
  const char *id;
  int16_t x;
  int16_t y;
  uint16_t width;
  uint16_t height;
} mosaico_product_contract_region_t;

typedef struct mosaico_product_contract {
  uint32_t abi_version;
  uint32_t struct_size;
  const char *product_id;
  const char *product_version;
  const char *product_name_zh;
  const char *product_name_en;
  uint32_t capabilities;
  uint16_t screen_width;
  uint16_t screen_height;
  uint8_t mode_count;
  uint8_t reserved;
  uint16_t copy_count;
  uint16_t region_count;
  uint16_t style_count;
  uint16_t reserved2;
  const mosaico_product_contract_mode_t *modes;
  const mosaico_product_contract_style_t *styles;
  const mosaico_product_contract_copy_t *copy;
  const mosaico_product_contract_region_t *regions;
} mosaico_product_contract_t;

/** Validate generated data and its exact binding to a runtime descriptor. */
bool mosaico_product_contract_validate(
    const mosaico_product_contract_t *contract,
    const mosaico_product_descriptor_t *descriptor,
    const char **reason);

/** Find immutable generated content by exact identifier. */
const mosaico_product_contract_copy_t *mosaico_product_contract_copy_find(
    const mosaico_product_contract_t *contract, const char *id);
const mosaico_product_contract_region_t *mosaico_product_contract_region_find(
    const mosaico_product_contract_t *contract, const char *id);
const mosaico_product_contract_style_t *mosaico_product_contract_style_find(
    const mosaico_product_contract_t *contract, uint8_t mode_index,
    const char *id);
const mosaico_product_contract_style_t *mosaico_product_contract_style_at(
    const mosaico_product_contract_t *contract, uint8_t mode_index,
    uint8_t style_index);

/** Return localized text for an exact key, or NULL when the key is absent. */
const char *mosaico_product_contract_text(
    const mosaico_product_contract_t *contract, const char *id, bool lang_en);

#ifdef __cplusplus
}
#endif
#endif /* MOSAICO_PRODUCT_CONTRACT_H */
