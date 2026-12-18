#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct mosaico_voice_codec mosaico_voice_codec_t;

esp_err_t mosaico_voice_codec_create(mosaico_voice_codec_t **out_codec);
void mosaico_voice_codec_destroy(mosaico_voice_codec_t *codec);
esp_err_t mosaico_voice_codec_reset_encoder(mosaico_voice_codec_t *codec);
esp_err_t mosaico_voice_codec_reset_decoder(mosaico_voice_codec_t *codec);
esp_err_t mosaico_voice_codec_encode(mosaico_voice_codec_t *codec,
                                   const int16_t *pcm,
                                   size_t samples,
                                   const uint8_t **encoded,
                                   size_t *encoded_size);
esp_err_t mosaico_voice_codec_decode(mosaico_voice_codec_t *codec,
                                   const uint8_t *encoded,
                                   size_t encoded_size,
                                   const int16_t **pcm,
                                   size_t *samples);
