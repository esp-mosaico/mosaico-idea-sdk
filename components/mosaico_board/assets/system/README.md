# System voice prompts

These localized prompts are reserved for destructive operations and major
state transitions. Frequent taps, swipes, voice-turn edges and charging use
the shorter synthesized tonal cues instead.

Audio format: Opus VoIP, mono, 16 kHz output, 60 ms frames, 24 kbit/s CBR.
The firmware embeds `.vop`; the generator's `.opus` and `.wav` previews are
not kept (`.gitignore`).

| Event | Chinese | English |
| --- | --- | --- |
| Reset hold | 长按即可重置。 | Hold to reset. |
| Reset cancelled | 已取消恢复出厂设置。 | Factory reset cancelled. |
| Setup skipped | 已跳过配网，正在进入离线模式。 | Setup skipped. Entering offline mode. |
| XiaoZhi linked | 小智已经绑定成功。现在，可以开始和我对话了。 | XiaoZhi is now linked. You can start talking to me. |

Regenerate with `edge-tts >= 7.2.8` and FFmpeg:

```sh
./tools/generate_system_prompts.sh
```

Pass one or more stems to regenerate only selected prompts, for example:

```sh
./tools/generate_system_prompts.sh zh_xiaozhi_bound en_xiaozhi_bound
```
