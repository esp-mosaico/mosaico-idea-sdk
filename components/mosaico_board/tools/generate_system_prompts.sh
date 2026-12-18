#!/bin/sh
set -eu

# Generate low-frequency system speech as framed, CBR Opus at 24 kbit/s.
# Neural TTS is an authoring dependency only; playback remains fully local.

MOSAICO_EDGE_TTS_PYTHONPATH=${MOSAICO_EDGE_TTS_PYTHONPATH:-}

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
COMPONENT_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
OUTPUT_DIR="$COMPONENT_DIR/assets/system"
REQUESTED_STEMS="$*"
PROMPT_TMP_DIR=$(mktemp -d)
trap 'rm -rf "$PROMPT_TMP_DIR"' EXIT HUP INT TERM

mkdir -p "$OUTPUT_DIR"

run_edge_tts() {
    if [ -n "$MOSAICO_EDGE_TTS_PYTHONPATH" ]; then
        PYTHONPATH="$MOSAICO_EDGE_TTS_PYTHONPATH" \
            /opt/homebrew/opt/python@3.13/bin/python3.13 -m edge_tts "$@"
    else
        edge-tts "$@"
    fi
}

render_prompt() {
    voice=$1
    rate=$2
    stem=$3
    text=$4

    if [ -n "$REQUESTED_STEMS" ]; then
        selected=false
        for requested_stem in $REQUESTED_STEMS; do
            if [ "$requested_stem" = "$stem" ]; then
                selected=true
                break
            fi
        done
        if [ "$selected" = false ]; then
            return
        fi
    fi

    source_audio="$PROMPT_TMP_DIR/$stem.mp3"
    preview_audio="$OUTPUT_DIR/$stem.wav"
    opus_audio="$OUTPUT_DIR/$stem.opus"
    packed_audio="$OUTPUT_DIR/$stem.vop"

    run_edge_tts --voice "$voice" --rate="$rate" --text "$text" \
        --write-media "$source_audio"
    ffmpeg -hide_banner -loglevel error -y -i "$source_audio" \
        -af "highpass=f=70,lowpass=f=7600,loudnorm=I=-19:TP=-2:LRA=7,apad=pad_dur=0.12" \
        -ar 16000 -ac 1 -c:a pcm_s16le "$preview_audio"
    ffmpeg -hide_banner -loglevel error -y -i "$preview_audio" \
        -ar 16000 -ac 1 -c:a libopus -application voip -frame_duration 60 \
        -b:a 24k -vbr off -compression_level 10 "$opus_audio"
    python3 "$SCRIPT_DIR/pack_opus.py" "$opus_audio" "$preview_audio" \
        "$packed_audio"
}

render_prompt zh-CN-XiaoxiaoNeural +0% zh_reset_hold \
    "长按即可重置。"
render_prompt zh-CN-XiaoxiaoNeural +0% zh_reset_cancelled \
    "已取消恢复出厂设置。"
render_prompt zh-CN-XiaoxiaoNeural +0% zh_xiaozhi_bound \
    "小智已经绑定成功。现在，可以开始和我对话了。"

render_prompt en-US-JennyNeural -2% en_reset_hold \
    "Hold to reset."
render_prompt en-US-JennyNeural +0% en_reset_cancelled \
    "Factory reset cancelled."
render_prompt en-US-JennyNeural +0% en_xiaozhi_bound \
    "XiaoZhi is now linked. You can start talking to me."

printf '%s\n' "System prompts generated in $OUTPUT_DIR"
