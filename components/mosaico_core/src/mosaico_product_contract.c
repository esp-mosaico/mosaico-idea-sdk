/* Owns: the allocation-free validation and lookup of generated product
 * contracts.
 * Tested by: adapter_validation (compiles it). */
#include "mosaico_product_contract.h"

#include <string.h>

static bool fail(const char **reason, const char *message)
{
  if (reason) *reason = message;
  return false;
}

static bool valid_text(const char *text)
{
  return text != NULL && text[0] != '\0';
}

static bool duplicate_mode_id(const mosaico_product_contract_t *contract,
                              size_t index)
{
  for (size_t previous = 0; previous < index; ++previous) {
    if (strcmp(contract->modes[previous].id,
               contract->modes[index].id) == 0) return true;
  }
  return false;
}

static bool duplicate_copy_id(const mosaico_product_contract_t *contract,
                              size_t index)
{
  for (size_t previous = 0; previous < index; ++previous) {
    if (strcmp(contract->copy[previous].id,
               contract->copy[index].id) == 0) return true;
  }
  return false;
}

static bool duplicate_region_id(const mosaico_product_contract_t *contract,
                                size_t index)
{
  for (size_t previous = 0; previous < index; ++previous) {
    if (strcmp(contract->regions[previous].id,
               contract->regions[index].id) == 0) return true;
  }
  return false;
}

static bool duplicate_style_id(const mosaico_product_contract_t *contract,
                               size_t index)
{
  const mosaico_product_contract_style_t *style = &contract->styles[index];
  for (size_t previous = 0; previous < index; ++previous) {
    const mosaico_product_contract_style_t *candidate =
        &contract->styles[previous];
    if (candidate->mode_index == style->mode_index &&
        strcmp(candidate->id, style->id) == 0) return true;
  }
  return false;
}

bool mosaico_product_contract_validate(
    const mosaico_product_contract_t *contract,
    const mosaico_product_descriptor_t *descriptor,
    const char **reason)
{
  if (reason) *reason = NULL;
  if (!contract) return fail(reason, "product contract is null");
  if (contract->abi_version != MOSAICO_PRODUCT_CONTRACT_ABI_VERSION) {
    return fail(reason, "product contract ABI is unsupported");
  }
  if (contract->struct_size < sizeof(*contract)) {
    return fail(reason, "product contract is too small");
  }
  if (!valid_text(contract->product_id) ||
      !valid_text(contract->product_version) ||
      !valid_text(contract->product_name_zh) ||
      !valid_text(contract->product_name_en)) {
    return fail(reason, "product contract identity is incomplete");
  }
  if (contract->capabilities & ~MOSAICO_PRODUCT_CAPABILITY_MASK) {
    return fail(reason, "product contract has unknown capabilities");
  }
  if (contract->screen_width == 0 || contract->screen_height == 0) {
    return fail(reason, "product contract screen is invalid");
  }
  if (contract->mode_count == 0 || contract->mode_count > MOSAICO_SPEC_MAX_MODES ||
      !contract->modes) {
    return fail(reason, "product contract modes are invalid");
  }
  for (size_t index = 0; index < contract->mode_count; ++index) {
    const mosaico_product_contract_mode_t *mode = &contract->modes[index];
    if (!valid_text(mode->id) || !valid_text(mode->zh) ||
        !valid_text(mode->en) || mode->style_count == 0 ||
        mode->style_count > MOSAICO_SPEC_MAX_STYLES) {
      return fail(reason, "product contract mode is invalid");
    }
    if (duplicate_mode_id(contract, index)) {
      return fail(reason, "product contract mode id is duplicated");
    }
  }
  size_t expected_style_count = 0;
  for (size_t index = 0; index < contract->mode_count; ++index) {
    expected_style_count += contract->modes[index].style_count;
  }
  if (contract->style_count != expected_style_count ||
      (contract->style_count && !contract->styles)) {
    return fail(reason, "product contract styles are invalid");
  }
  for (size_t index = 0; index < contract->style_count; ++index) {
    const mosaico_product_contract_style_t *style = &contract->styles[index];
    if (!valid_text(style->id) || !valid_text(style->zh) ||
        !valid_text(style->en) || style->mode_index >= contract->mode_count ||
        style->style_index >= contract->modes[style->mode_index].style_count) {
      return fail(reason, "product contract style is invalid");
    }
    if (duplicate_style_id(contract, index)) {
      return fail(reason, "product contract style id is duplicated");
    }
    for (size_t previous = 0; previous < index; ++previous) {
      if (contract->styles[previous].mode_index == style->mode_index &&
          contract->styles[previous].style_index == style->style_index) {
        return fail(reason, "product contract style index is duplicated");
      }
    }
  }
  if (contract->copy_count && !contract->copy) {
    return fail(reason, "product contract copy table is missing");
  }
  for (size_t index = 0; index < contract->copy_count; ++index) {
    const mosaico_product_contract_copy_t *copy = &contract->copy[index];
    if (!valid_text(copy->id) || !valid_text(copy->zh) ||
        !valid_text(copy->en)) {
      return fail(reason, "product contract copy entry is invalid");
    }
    if (duplicate_copy_id(contract, index)) {
      return fail(reason, "product contract copy id is duplicated");
    }
  }
  if (contract->region_count && !contract->regions) {
    return fail(reason, "product contract region table is missing");
  }
  for (size_t index = 0; index < contract->region_count; ++index) {
    const mosaico_product_contract_region_t *region = &contract->regions[index];
    if (!valid_text(region->id) || region->x < 0 || region->y < 0 ||
        region->width == 0 || region->height == 0 ||
        (uint32_t)region->x + region->width > contract->screen_width ||
        (uint32_t)region->y + region->height > contract->screen_height) {
      return fail(reason, "product contract region is invalid");
    }
    if (duplicate_region_id(contract, index)) {
      return fail(reason, "product contract region id is duplicated");
    }
  }

  const char *descriptor_reason = NULL;
  if (!mosaico_product_validate(descriptor, &descriptor_reason)) {
    return fail(reason, descriptor_reason ? descriptor_reason
                                          : "product descriptor is invalid");
  }
  const mosaico_content_adapter_t *adapter = descriptor->legacy_ui;
  if (!adapter || strcmp(adapter->id, contract->product_id) != 0) {
    return fail(reason, "manifest product id does not match adapter");
  }
  if (strcmp(adapter->version, contract->product_version) != 0) {
    return fail(reason, "manifest product version does not match adapter");
  }
  if (descriptor->capabilities != contract->capabilities) {
    return fail(reason, "manifest capabilities do not match descriptor");
  }
  if (adapter->mode_count != contract->mode_count) {
    return fail(reason, "manifest mode count does not match adapter");
  }
  for (size_t index = 0; index < contract->mode_count; ++index) {
    const mosaico_product_contract_mode_t *expected = &contract->modes[index];
    const mosaico_mode_t *actual = &adapter->modes[index];
    if (strcmp(actual->zh, expected->zh) != 0 ||
        strcmp(actual->en, expected->en) != 0) {
      return fail(reason, "manifest mode label does not match adapter");
    }
    if (actual->styles != expected->style_count) {
      return fail(reason, "manifest style count does not match adapter");
    }
  }
  return true;
}

const mosaico_product_contract_copy_t *mosaico_product_contract_copy_find(
    const mosaico_product_contract_t *contract, const char *id)
{
  if (!contract || !id || !contract->copy) return NULL;
  for (size_t index = 0; index < contract->copy_count; ++index) {
    if (strcmp(contract->copy[index].id, id) == 0) {
      return &contract->copy[index];
    }
  }
  return NULL;
}

const mosaico_product_contract_region_t *mosaico_product_contract_region_find(
    const mosaico_product_contract_t *contract, const char *id)
{
  if (!contract || !id || !contract->regions) return NULL;
  for (size_t index = 0; index < contract->region_count; ++index) {
    if (strcmp(contract->regions[index].id, id) == 0) {
      return &contract->regions[index];
    }
  }
  return NULL;
}

const mosaico_product_contract_style_t *mosaico_product_contract_style_find(
    const mosaico_product_contract_t *contract, uint8_t mode_index,
    const char *id)
{
  if (!contract || !id || !contract->styles ||
      mode_index >= contract->mode_count) return NULL;
  for (size_t index = 0; index < contract->style_count; ++index) {
    if (contract->styles[index].mode_index == mode_index &&
        strcmp(contract->styles[index].id, id) == 0) {
      return &contract->styles[index];
    }
  }
  return NULL;
}

const mosaico_product_contract_style_t *mosaico_product_contract_style_at(
    const mosaico_product_contract_t *contract, uint8_t mode_index,
    uint8_t style_index)
{
  if (!contract || !contract->styles ||
      mode_index >= contract->mode_count) return NULL;
  for (size_t index = 0; index < contract->style_count; ++index) {
    if (contract->styles[index].mode_index == mode_index &&
        contract->styles[index].style_index == style_index) {
      return &contract->styles[index];
    }
  }
  return NULL;
}

const char *mosaico_product_contract_text(
    const mosaico_product_contract_t *contract, const char *id, bool lang_en)
{
  const mosaico_product_contract_copy_t *copy =
      mosaico_product_contract_copy_find(contract, id);
  return copy ? (lang_en ? copy->en : copy->zh) : NULL;
}
