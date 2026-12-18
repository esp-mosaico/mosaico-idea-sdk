#include "mosaico_voice_codec.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"

#define VOICE_SAMPLE_RATE_HZ 16000
#if CONFIG_MOSAICO_VOICE_DECODE_24K
#include "mosaico_voice_resample.h"
#define DECODE_RATE_HZ 24000
#else
#define DECODE_RATE_HZ VOICE_SAMPLE_RATE_HZ
#endif
#define VOICE_CHANNELS 1
#define VOICE_BITS_PER_SAMPLE 16
#define VOICE_BITRATE_BPS 24000
#define VOICE_FRAME_DURATION_MS 60
#define VOICE_FRAME_SAMPLES ((VOICE_SAMPLE_RATE_HZ * VOICE_FRAME_DURATION_MS) / 1000)
#define VOICE_PCM_FRAME_BYTES (VOICE_FRAME_SAMPLES * sizeof(int16_t))

struct mosaico_voice_codec {
    void *encoder;
    void *decoder;
#if CONFIG_MOSAICO_VOICE_DECODE_24K
    voice_resample_t resample;
#endif
    uint8_t *encoded;
    size_t encoded_capacity;
    int16_t *decoded_pcm;
    size_t decoded_capacity_bytes;
    size_t pcm_frame_samples;
};

static esp_err_t codec_err(esp_audio_err_t err)
{
    if (err == ESP_AUDIO_ERR_OK) {
        return ESP_OK;
    }
    if (err == ESP_AUDIO_ERR_MEM_LACK) {
        return ESP_ERR_NO_MEM;
    }
    if (err == ESP_AUDIO_ERR_INVALID_PARAMETER) {
        return ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_FAIL;
}

esp_err_t mosaico_voice_codec_create(mosaico_voice_codec_t **out_codec)
{
    if (out_codec == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_codec = NULL;

    mosaico_voice_codec_t *codec = calloc(1, sizeof(*codec));
    if (codec == NULL) {
        return ESP_ERR_NO_MEM;
    }

    esp_opus_enc_config_t enc_cfg = ESP_OPUS_ENC_CONFIG_DEFAULT();
    enc_cfg.sample_rate = VOICE_SAMPLE_RATE_HZ;
    enc_cfg.channel = VOICE_CHANNELS;
    enc_cfg.bits_per_sample = VOICE_BITS_PER_SAMPLE;
    enc_cfg.bitrate = VOICE_BITRATE_BPS;
    enc_cfg.frame_duration = ESP_OPUS_ENC_FRAME_DURATION_60_MS;
    enc_cfg.application_mode = ESP_OPUS_ENC_APPLICATION_VOIP;
    enc_cfg.complexity = 0;
    enc_cfg.enable_fec = false;
    enc_cfg.enable_dtx = false;
    enc_cfg.enable_vbr = false;
#if CONFIG_MOSAICO_VOICE_OPUS_DTX
    enc_cfg.enable_dtx = true;
#elif CONFIG_MOSAICO_VOICE_OPUS_VBR
    enc_cfg.enable_vbr = true;
#endif

    esp_audio_err_t audio_err = esp_opus_enc_open(&enc_cfg, sizeof(enc_cfg), &codec->encoder);
    if (audio_err != ESP_AUDIO_ERR_OK) {
        mosaico_voice_codec_destroy(codec);
        return codec_err(audio_err);
    }

    int input_bytes = 0;
    int output_bytes = 0;
    audio_err = esp_opus_enc_get_frame_size(codec->encoder, &input_bytes, &output_bytes);
    if (audio_err != ESP_AUDIO_ERR_OK || input_bytes != VOICE_PCM_FRAME_BYTES || output_bytes <= 0) {
        mosaico_voice_codec_destroy(codec);
        return audio_err == ESP_AUDIO_ERR_OK ? ESP_ERR_INVALID_SIZE : codec_err(audio_err);
    }

    esp_opus_dec_cfg_t dec_cfg = ESP_OPUS_DEC_CONFIG_DEFAULT();
    dec_cfg.sample_rate = DECODE_RATE_HZ;
    dec_cfg.channel = VOICE_CHANNELS;
    dec_cfg.frame_duration = ESP_OPUS_DEC_FRAME_DURATION_60_MS;
    dec_cfg.self_delimited = false;
    audio_err = esp_opus_dec_open(&dec_cfg, sizeof(dec_cfg), &codec->decoder);
    if (audio_err != ESP_AUDIO_ERR_OK) {
        mosaico_voice_codec_destroy(codec);
        return codec_err(audio_err);
    }

    codec->encoded_capacity = (size_t)output_bytes;
    codec->decoded_capacity_bytes = (DECODE_RATE_HZ * VOICE_FRAME_DURATION_MS / 1000) * sizeof(int16_t);
    codec->pcm_frame_samples = VOICE_FRAME_SAMPLES;
    /* Codec input/output is accessed from tasks, never by DMA or an ISR.
     * Keep the frame working set in PSRAM with the packet and PCM history. */
    codec->encoded = heap_caps_malloc(codec->encoded_capacity,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    codec->decoded_pcm = heap_caps_malloc(codec->decoded_capacity_bytes,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (codec->encoded == NULL || codec->decoded_pcm == NULL) {
        mosaico_voice_codec_destroy(codec);
        return ESP_ERR_NO_MEM;
    }

    *out_codec = codec;
    return ESP_OK;
}

void mosaico_voice_codec_destroy(mosaico_voice_codec_t *codec)
{
    if (codec == NULL) {
        return;
    }
    if (codec->encoder != NULL) {
        esp_opus_enc_close(codec->encoder);
    }
    if (codec->decoder != NULL) {
        esp_opus_dec_close(codec->decoder);
    }
    heap_caps_free(codec->encoded);
    heap_caps_free(codec->decoded_pcm);
    free(codec);
}

esp_err_t mosaico_voice_codec_reset_encoder(mosaico_voice_codec_t *codec)
{
    if (codec == NULL || codec->encoder == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return codec_err(esp_opus_enc_reset(codec->encoder));
}

esp_err_t mosaico_voice_codec_reset_decoder(mosaico_voice_codec_t *codec)
{
    if (codec == NULL || codec->decoder == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_MOSAICO_VOICE_DECODE_24K
    codec->resample = (voice_resample_t){0};
#endif
    return codec_err(esp_opus_dec_reset(codec->decoder));
}

esp_err_t mosaico_voice_codec_encode(mosaico_voice_codec_t *codec,
                                   const int16_t *pcm,
                                   size_t samples,
                                   const uint8_t **encoded,
                                   size_t *encoded_size)
{
    if (codec == NULL || pcm == NULL || encoded == NULL || encoded_size == NULL ||
            samples != codec->pcm_frame_samples) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_audio_enc_in_frame_t in = {
        .buffer = (uint8_t *)pcm,
        .len = (uint32_t)(samples * sizeof(*pcm)),
    };
    esp_audio_enc_out_frame_t out = {
        .buffer = codec->encoded,
        .len = (uint32_t)codec->encoded_capacity,
    };
    esp_audio_err_t err = esp_opus_enc_process(codec->encoder, &in, &out);
    if (err != ESP_AUDIO_ERR_OK || out.encoded_bytes == 0 || out.encoded_bytes > codec->encoded_capacity) {
        return err == ESP_AUDIO_ERR_OK ? ESP_FAIL : codec_err(err);
    }
    *encoded = codec->encoded;
    *encoded_size = out.encoded_bytes;
    return ESP_OK;
}

esp_err_t mosaico_voice_codec_decode(mosaico_voice_codec_t *codec,
                                   const uint8_t *encoded,
                                   size_t encoded_size,
                                   const int16_t **pcm,
                                   size_t *samples)
{
    if (codec == NULL || encoded == NULL || encoded_size == 0 || pcm == NULL || samples == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_audio_dec_in_raw_t raw = {
        .buffer = (uint8_t *)encoded,
        .len = (uint32_t)encoded_size,
        .frame_recover = ESP_AUDIO_DEC_RECOVERY_NONE,
    };
    esp_audio_dec_out_frame_t out = {
        .buffer = (uint8_t *)codec->decoded_pcm,
        .len = (uint32_t)codec->decoded_capacity_bytes,
    };
    esp_audio_dec_info_t info = {0};
    esp_audio_err_t err = esp_opus_dec_decode(codec->decoder, &raw, &out, &info);
    if (err != ESP_AUDIO_ERR_OK || raw.consumed != encoded_size || out.decoded_size == 0 ||
            (out.decoded_size % sizeof(int16_t)) != 0 || out.decoded_size > codec->decoded_capacity_bytes) {
        return err == ESP_AUDIO_ERR_OK ? ESP_FAIL : codec_err(err);
    }
    if (info.sample_rate != DECODE_RATE_HZ || info.channel != VOICE_CHANNELS ||
            info.bits_per_sample != VOICE_BITS_PER_SAMPLE) {
        return ESP_ERR_INVALID_RESPONSE;
    }

    *pcm = codec->decoded_pcm;
    *samples = out.decoded_size / sizeof(int16_t);
#if CONFIG_MOSAICO_VOICE_DECODE_24K
    *samples = voice_resample_24_to_16(&codec->resample, codec->decoded_pcm, *samples);
#endif
    return ESP_OK;
}
