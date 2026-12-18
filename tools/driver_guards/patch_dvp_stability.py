#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Apply the ESP-IDF DVP frame-capture stability patch into a build-private copy."""
import argparse
import hashlib
from pathlib import Path

HEADER_UNPATCHED_SHA256 = 'd27610d8444325773db6d01577e8fba2a1137a1f61b673e983f692c99f5df364'
HEADER_PATCHED_SHA256 = '5199355e64a0d187c00c943bd44a4f419bc6509c70ee181fa3968b04406e3d2a'

GDMA_UNPATCHED_SHA256 = '39a113201cdc11fd2e6ce05dd5c40068b65465fb03b91d82c43801eb1831a8c5'
GDMA_PATCHED_SHA256 = '7ccd9ab0b96e1a935849066d89e4c345ebf0be6f33808924e7c720b0b045f15d'

CAM_UNPATCHED_SHA256 = '783a7c89fd7209d8ec0ecd9b4ac790a274e8bd019e69ca02b9c08b86292c2e1a'
CAM_PATCHED_SHA256S = {
    '21acc0ba7e7e1a12835a1d78f6c7daaa352c69101b8bdae211149f1e4b77c411',
    '55f2752f88cc6feff1db201ce8a14b42b514731015f1bf88e3aeb9856176600a',
}


def replace_once(text: str, before: str, after: str, label: str) -> str:
    if text.count(before) != 1:
        raise ValueError(f'DVP stability anchor is not unique ({label})')
    return text.replace(before, after, 1)


def patch_header(source: bytes) -> str:
    digest = hashlib.sha256(source).hexdigest()
    if digest == HEADER_PATCHED_SHA256:
        return source.decode()
    if digest != HEADER_UNPATCHED_SHA256:
        raise ValueError(f'esp_cam_ctlr_dvp_dma.h changed: sha256={digest}')
    text = source.decode()
    text = replace_once(
        text,
        '#define ESP_CAM_CTLR_DVP_DMA_DESC_BUFFER_MAX_SIZE   DMA_DESCRIPTOR_BUFFER_MAX_SIZE_4B_ALIGNED\n',
        '#define ESP_CAM_CTLR_DVP_DMA_DESC_BUFFER_MAX_SIZE   DMA_DESCRIPTOR_BUFFER_MAX_SIZE_4B_ALIGNED\n'
        '#define ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE        64\n',
        'frame_tail_size',
    )
    text = replace_once(
        text,
        '    esp_cam_ctlr_dvp_dma_desc_t *desc;              /*!< DVP DMA description buffer */\n',
        '    esp_cam_ctlr_dvp_dma_desc_t *desc;              /*!< DVP DMA description buffer */\n'
        '    uint8_t *frame_tail;                            /*!< DVP DMA frame tail buffer */\n',
        'frame_tail_field',
    )
    text = replace_once(
        text,
        ' * @param size DVP DMA buffer size\n *\n',
        ' * @param size DVP DMA buffer size\n'
        ' * @param frame_tail Whether to append a frame tail buffer\n *\n',
        'dma_init_doc',
    )
    text = replace_once(
        text,
        'esp_err_t esp_cam_ctlr_dvp_dma_init(esp_cam_ctlr_dvp_dma_t *dma, uint32_t burst_size, size_t size);',
        'esp_err_t esp_cam_ctlr_dvp_dma_init(esp_cam_ctlr_dvp_dma_t *dma, uint32_t burst_size, size_t size, bool frame_tail);',
        'dma_init_proto',
    )
    out_digest = hashlib.sha256(text.encode()).hexdigest()
    if out_digest != HEADER_PATCHED_SHA256:
        raise ValueError(f'esp_cam_ctlr_dvp_dma.h post-patch SHA mismatch: {out_digest}')
    return text


def patch_gdma(source: bytes) -> str:
    digest = hashlib.sha256(source).hexdigest()
    if digest == GDMA_PATCHED_SHA256:
        return source.decode()
    if digest != GDMA_UNPATCHED_SHA256:
        raise ValueError(f'esp_cam_ctlr_dvp_gdma.c changed: sha256={digest}')
    text = source.decode()
    text = replace_once(
        text,
        'static void IRAM_ATTR esp_cam_ctlr_dvp_config_dma_desc(esp_cam_ctlr_dvp_dma_desc_t *desc, uint8_t *buffer, uint32_t size, uint32_t max_desc_size)',
        'static size_t IRAM_ATTR esp_cam_ctlr_dvp_config_dma_desc(esp_cam_ctlr_dvp_dma_desc_t *desc, uint8_t *buffer, uint32_t size, uint32_t max_desc_size)',
        'config_dma_desc_sig',
    )
    text = replace_once(
        text,
        '    if (n > 0) {\n        desc[n - 1].next = NULL;\n    }\n}',
        '    if (n > 0) {\n        desc[n - 1].next = NULL;\n    }\n\n    return n;\n}',
        'config_dma_desc_ret',
    )
    text = replace_once(
        text,
        ' * @param size DVP DMA buffer size\n *\n',
        ' * @param size DVP DMA buffer size\n'
        ' * @param frame_tail Whether to append a frame tail buffer\n *\n',
        'gdma_init_doc',
    )
    text = replace_once(
        text,
        'esp_err_t esp_cam_ctlr_dvp_dma_init(esp_cam_ctlr_dvp_dma_t *dma, uint32_t burst_size, size_t size)',
        'esp_err_t esp_cam_ctlr_dvp_dma_init(esp_cam_ctlr_dvp_dma_t *dma, uint32_t burst_size, size_t size, bool frame_tail)',
        'gdma_init_sig',
    )
    text = replace_once(
        text,
        '    if (size % desc_max_size) {\n        dma->desc_count++;\n    }\n    dma->size = size;',
        '    if (size % desc_max_size) {\n        dma->desc_count++;\n    }\n    dma->desc_count += frame_tail;\n    dma->size = size;',
        'gdma_desc_count',
    )
    text = replace_once(
        text,
        '    ESP_GOTO_ON_FALSE(dma->desc, ESP_ERR_NO_MEM, fail1, TAG, "no mem for DVP DMA descriptor");\n\n    return ESP_OK;\n\nfail1:',
        '    ESP_GOTO_ON_FALSE(dma->desc, ESP_ERR_NO_MEM, fail1, TAG, "no mem for DVP DMA descriptor");\n\n'
        '    if (frame_tail) {\n'
        '        dma->frame_tail = heap_caps_aligned_alloc(MAX(dma->int_mem_align, 1), ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);\n'
        '        ESP_GOTO_ON_FALSE(dma->frame_tail, ESP_ERR_NO_MEM, fail2, TAG, "no mem for DVP DMA frame tail");\n'
        '    }\n\n'
        '    return ESP_OK;\n\n'
        'fail2:\n'
        '    heap_caps_free(dma->desc);\n'
        'fail1:',
        'gdma_frame_tail_alloc',
    )
    text = replace_once(
        text,
        '    heap_caps_free(dma->desc);\n\n    return ESP_OK;',
        '    heap_caps_free(dma->desc);\n    heap_caps_free(dma->frame_tail);\n\n    return ESP_OK;',
        'gdma_frame_tail_free',
    )
    text = replace_once(
        text,
        '    esp_cam_ctlr_dvp_config_dma_desc(dma->desc, buffer, size, max_desc_size);\n',
        '    size_t desc_count = esp_cam_ctlr_dvp_config_dma_desc(dma->desc, buffer, size, max_desc_size);\n'
        '    if (dma->frame_tail && desc_count > 0) {\n'
        '        esp_cam_ctlr_dvp_config_dma_desc(&dma->desc[desc_count], dma->frame_tail, ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE, ESP_CAM_CTLR_DVP_DMA_FRAME_TAIL_SIZE);\n'
        '        dma->desc[desc_count - 1].next = &dma->desc[desc_count];\n'
        '    }\n',
        'gdma_link_tail',
    )
    out_digest = hashlib.sha256(text.encode()).hexdigest()
    if out_digest != GDMA_PATCHED_SHA256:
        raise ValueError(f'esp_cam_ctlr_dvp_gdma.c post-patch SHA mismatch: {out_digest}')
    return text


def patch_controller(source: bytes) -> str:
    digest = hashlib.sha256(source).hexdigest()
    if digest in CAM_PATCHED_SHA256S:
        return source.decode()
    if digest != CAM_UNPATCHED_SHA256:
        raise ValueError(f'esp_cam_ctlr_dvp_cam.c changed: sha256={digest}')
    text = source.decode()
    text = replace_once(
        text,
        '    ESP_RETURN_ON_ERROR_ISR(esp_cam_ctlr_dvp_dma_reset(&ctlr->dma), TAG, "failed to reset DMA");',
        '    /* Discard any partial sample left at the previous VSYNC boundary. */\n'
        '    cam_ll_fifo_reset(ctlr->hal.hw);\n'
        '    ESP_RETURN_ON_ERROR_ISR(esp_cam_ctlr_dvp_dma_reset(&ctlr->dma), TAG, "failed to reset DMA");',
        'cam_fifo_reset',
    )
    text = replace_once(
        text,
        '    } else {\n        recv_buffer_size = ctlr->fb_size_in_bytes;\n    }\n\n'
        '    if (esp_ptr_external_ram(rx_buffer)) {\n'
        '        esp_err_t ret = esp_cache_msync(rx_buffer, recv_buffer_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);',
        '    } else {\n'
        '        /* A short frame is incomplete; extra bytes are isolated in the DMA tail buffer. */\n'
        '        if (dma_recv_size < ctlr->fb_size_in_bytes) {\n'
        '            return 0;\n'
        '        }\n'
        '        recv_buffer_size = ctlr->fb_size_in_bytes;\n'
        '    }\n\n'
        '    if (esp_ptr_external_ram(rx_buffer)) {\n'
        '        const size_t sync_size = MIN(ESP_ALIGN_UP(recv_buffer_size, 64), ctlr->fb_size_in_bytes);\n'
        '        esp_err_t ret = esp_cache_msync(rx_buffer, sync_size, ESP_CACHE_MSYNC_FLAG_DIR_M2C);',
        'cam_recved_size',
    )
    text = replace_once(
        text,
        '    ESP_GOTO_ON_ERROR(esp_cam_ctlr_dvp_dma_init(&ctlr->dma, config->dma_burst_size, fb_size_in_bytes),',
        '    ESP_GOTO_ON_ERROR(esp_cam_ctlr_dvp_dma_init(&ctlr->dma, config->dma_burst_size, fb_size_in_bytes, !config->pic_format_jpeg),',
        'cam_dma_init_call',
    )
    out_digest = hashlib.sha256(text.encode()).hexdigest()
    if out_digest not in CAM_PATCHED_SHA256S:
        raise ValueError(f'esp_cam_ctlr_dvp_cam.c post-patch SHA mismatch: {out_digest}')
    return text


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--kind', choices=('header', 'gdma', 'controller'), required=True)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    handlers = {
        'header': patch_header,
        'gdma': patch_gdma,
        'controller': patch_controller,
    }
    try:
        result = handlers[args.kind](args.source.read_bytes())
    except ValueError as error:
        parser.error(str(error))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text() != result:
        args.output.write_text(result)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
