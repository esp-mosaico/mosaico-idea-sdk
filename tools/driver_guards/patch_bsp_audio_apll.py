#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build-local ESP-Mosaico BSP audio guard: preserve APLL clock source across codec open."""
import argparse
import hashlib
from pathlib import Path

BSP_AUDIO_SHA256 = "19408d21bbc6a8752dbf7e901f745064892815767c8bd1b9acdd7430d424ee7c"


def replace_once(text: str, before: str, after: str, label: str) -> str:
    if text.count(before) != 1:
        raise ValueError(f"bsp audio anchor mismatch for {label}")
    return text.replace(before, after, 1)


def patch_bsp_audio(source: bytes) -> str:
    digest = hashlib.sha256(source).hexdigest()
    if digest != BSP_AUDIO_SHA256:
        raise ValueError(f"esp-mosaico-bsp onboard/audio.c changed (sha256={digest})")
    text = source.decode("utf-8")
    text = replace_once(
        text,
        "    config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;\n"
        "    return config;\n",
        "    config.clk_cfg.clk_src = I2S_CLK_SRC_APLL;\n"
        "    config.clk_cfg.mclk_multiple = I2S_MCLK_MULTIPLE_256;\n"
        "    return config;\n",
        "bsp_default_i2s_apll",
    )
    text = replace_once(
        text,
        "    audio_codec_i2s_cfg_t data_config = {\n"
        "        .port = I2S_NUM_0,\n"
        "        .tx_handle = s_tx_channel,\n"
        "        .rx_handle = s_rx_channel,\n"
        "    };\n",
        "    audio_codec_i2s_cfg_t data_config = {\n"
        "        .port = I2S_NUM_0,\n"
        "        .tx_handle = s_tx_channel,\n"
        "        .rx_handle = s_rx_channel,\n"
        "        .clk_src = (int)active->clk_cfg.clk_src,\n"
        "    };\n",
        "bsp_data_config_clk_src",
    )
    return text


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    result = patch_bsp_audio(args.source.read_bytes())
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if not args.output.exists() or args.output.read_text(encoding="utf-8") != result:
        args.output.write_text(result, encoding="utf-8")


if __name__ == "__main__":
    main()
