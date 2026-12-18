#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Compile the pinned SC101IOT driver with the CameraBoard power sequence."""
import argparse
import hashlib
from pathlib import Path

PINNED_SHA256 = 'b8ef09bc9e7a862e67f2cfdee995bb46e08e90c7d3bdd480859f7f6c91862803'
REGISTRY_SHA256 = '56e752f09d7d4afa710338d33e954e8104b119527e32cd30e117793d616e3196'
OV3640_SHA256 = 'fb1c98233a8ff8b72a3c45851c8aed2faa45c00c1166574bcad288189361cf11'


def patch_sc101iot(source, extension):
    definition = '#define SC101IOT_PCLK_DELAY_STEP 0U\n'
    clock_write = '''    ret = sc101iot_write_reg_bits_a16v8(dev->sccb_handle, 0x3640, 0, 2, SC101IOT_PCLK_DELAY_STEP);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Set PCLK delay fail");
        return ESP_CAM_SENSOR_ERR_FAILED_SET_FORMAT;
    }
    ESP_LOGI(TAG, "PCLK delay set to %u ns", SC101IOT_PCLK_DELAY_STEP * 2U);

'''
    if hashlib.sha256(source).hexdigest() == REGISTRY_SHA256:
        # Accept either verified input through the same normalized SHA.
        text = source.decode()
        if text.count(definition) != 1 or text.count(clock_write) != 1:
            raise ValueError('SC101IOT PCLK normalization anchors changed')
        source = text.replace(definition, '').replace(clock_write, '').encode()
    if hashlib.sha256(source).hexdigest() != PINNED_SHA256:
        raise ValueError('SC101IOT source changed; review the CameraBoard power patch')
    text = source.decode()
    # Restore the registry driver's explicit phase after each mode table.
    tag = 'static const char *TAG = "sc101iot";'
    current_format = '    dev->cur_format = format;'
    if text.count(tag) != 1 or text.count(current_format) != 1:
        raise ValueError('SC101IOT format phase anchors changed')
    text = text.replace(tag, definition + '\n' + tag)
    text = text.replace(current_format, clock_write + current_format)
    reset = '    dev->reset_pin = -1; /* SC101IOT has no reset pin */'
    if text.count(reset) != 1:
        raise ValueError('SC101IOT detect reset assignment changed')
    text = text.replace(reset, '''    /* Preserve the board reset supplied by the caller, including -1. */
    dev->reset_pin = config->reset_pin;''')
    # Diagnostic register IO uses full paged addresses, like stream/pattern IO.
    for operation in ('read', 'write'):
        call = ('esp_sccb_transmit_receive_reg_a8v8(sccb_handle, reg_low, read_buf)' if operation == 'read'
                else 'esp_sccb_transmit_reg_a8v8(sccb_handle, reg_low, data)')
        before = '    ret = sc101iot_set_page(sccb_handle, reg_high);\n    ret |= ' + call + ';'
        after = ('    ret = sc101iot_set_page(sccb_handle, reg_high);\n'
                 '    if (ret != ESP_OK) { return ret; }\n    ret = ' + call + ';')
        if text.count(before) != 1:
            raise ValueError('SC101IOT paged register transfer changed')
        text = text.replace(before, after)
    text = text.replace('ret = esp_sccb_transmit_receive_reg_a8v8(sccb_handle, reg_low, read_buf);',
                        'ret = sc101iot_read(sccb_handle, reg_low, read_buf);')
    text = text.replace('ret = sc101iot_write(dev->sccb_handle, sensor_reg->regaddr, sensor_reg->value);',
                        'ret = sc101iot_write_a16v8(dev->sccb_handle, sensor_reg->regaddr, sensor_reg->value);')
    text = text.replace('ret = sc101iot_read(dev->sccb_handle, sensor_reg->regaddr, &regval);',
                        'ret = sc101iot_read_a16v8(dev->sccb_handle, sensor_reg->regaddr, &regval);')
    begin = text.index('static esp_err_t sc101iot_power_on(')
    end = text.index('static esp_err_t sc101iot_delete(', begin)
    return text[:begin] + extension + '\n' + text[end:]


def patch_ov3640(source):
    if hashlib.sha256(source).hexdigest() != OV3640_SHA256:
        raise ValueError('OV3640 source changed; review the stream-start ordering fix')
    anchor = '    ESP_RETURN_ON_FALSE(ret == ESP_OK, ret, TAG, "Set format regs failed");'
    assert source.decode().count(anchor) == 1
    return source.decode().replace(anchor, anchor+'''
    /* Format tables enable DVP output. Leave it stopped until the capture
     * controller and DMA are armed by VIDIOC_STREAMON. */
    ret = ov3640_set_stream(dev, 0);
    ESP_RETURN_ON_FALSE(ret == ESP_OK, ret, TAG, "Stop output after format failed");''')

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('source', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--extension', type=Path)
    parser.add_argument('--ov3640', action='store_true')
    args = parser.parse_args()
    original = args.source.read_bytes()
    if args.ov3640:
        try:
            result = patch_ov3640(original)
        except ValueError as error:
            parser.error(str(error))
    else:
        if not args.extension:
            parser.error('--extension is required for SC101IOT')
        try:
            result = patch_sc101iot(original, args.extension.read_text())
        except ValueError as error:
            parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != result:
        args.output.write_text(result)
    return 0

if __name__ == '__main__':
    raise SystemExit(main())
