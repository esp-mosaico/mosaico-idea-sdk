#!/bin/sh
set -eu

# Generate bundled provisioning speech as framed, CBR Opus at 24 kbit/s.
# Neural TTS is used only at build-authoring time; the device plays the
# resulting files locally and never needs network TTS during first setup.

MOSAICO_EDGE_TTS_PYTHONPATH=${MOSAICO_EDGE_TTS_PYTHONPATH:-}

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
COMPONENT_DIR=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
OUTPUT_DIR="$COMPONENT_DIR/assets/provisioning"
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

# Chinese: short action-led sentences, with punctuation creating natural
# pauses. Xiaoxiao is a neutral, conversational mainland-Mandarin voice.
render_prompt zh-CN-XiaoxiaoNeural +0% zh_scan \
    "请打开手机相机，扫描二维码，然后点击加入。"
render_prompt zh-CN-XiaoxiaoNeural +0% zh_phone_connected \
    "手机已连接。网络配置界面可能需要几秒钟才能打开，请耐心等待，无需再次扫描二维码。"
render_prompt zh-CN-XiaoxiaoNeural +0% zh_connecting \
    "正在连接无线网络，请稍候。"
render_prompt zh-CN-XiaoxiaoNeural +0% zh_success \
    "无线网络已连接。正在检查小智服务，请按手机页面提示完成绑定。"
render_prompt zh-CN-XiaoxiaoNeural -2% zh_failure \
    "连接失败。请检查网络名称和密码，然后重试。"

# English: Jenny provides a neutral, conversational voice. Slightly slower
# delivery keeps the instructions intelligible on a small speaker.
render_prompt en-US-JennyNeural -2% en_scan \
    "Open the camera, scan the QR code, then tap Join."
render_prompt en-US-JennyNeural +0% en_phone_connected \
    "Phone connected. The network setup screen may take a few seconds to open. Please wait; you don't need to scan again."
render_prompt en-US-JennyNeural +0% en_connecting \
    "Connecting to Wi-Fi. Please wait."
render_prompt en-US-JennyNeural +0% en_success \
    "Wi-Fi connected. Checking the AI service now. Follow the instructions on your phone to finish setup."
render_prompt en-US-JennyNeural -2% en_failure \
    "Connection failed. Check the network name and password, then try again."

printf '%s\n' "Provisioning prompts generated in $OUTPUT_DIR"
