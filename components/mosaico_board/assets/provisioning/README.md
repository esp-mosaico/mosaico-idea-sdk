# Provisioning voice prompts

These assets are local setup guidance for the five provisioning states. The
firmware embeds only the `.vop` files; the generator's `.opus` and `.wav`
previews are not kept (`.gitignore`).

Audio format: Opus VoIP, mono, 16 kHz output, 60 ms frames, 24 kbit/s CBR. The
small `.vop` wrapper stores packet lengths, pre-skip, and the exact output
sample count so the ESP-IDF direct Opus decoder needs no Ogg parser. The source
is generated with the `zh-CN-XiaoxiaoNeural` and `en-US-JennyNeural` voices,
normalized to a shared loudness target and padded by 120 ms to avoid a clipped
final syllable.

| State | Chinese | English |
| --- | --- | --- |
| Scan | 请打开手机相机，扫描二维码，然后点击加入。 | Open the camera, scan the QR code, then tap Join. |
| Phone connected | 手机已连接。网络配置界面可能需要几秒钟才能打开，请耐心等待，无需再次扫描二维码。 | Phone connected. The network setup screen may take a few seconds to open. Please wait; you don't need to scan again. |
| Connecting | 正在连接无线网络，请稍候。 | Connecting to Wi-Fi. Please wait. |
| Success | 无线网络已连接。正在检查小智服务，请按手机页面提示完成绑定。 | Wi-Fi connected. Checking the AI service now. Follow the instructions on your phone to finish setup. |
| Failure | 连接失败。请检查网络名称和密码，然后重试。 | Connection failed. Check the network name and password, then try again. |

Regenerate with `edge-tts >= 7.2.8` and FFmpeg:

```sh
./tools/generate_provisioning_prompts.sh
```

For production, the generated files can be replaced with studio or neural-TTS
recordings without changing firmware code, as long as the `.vop` filenames and
format remain unchanged.

## Default captive portal

`portal.html` is the maintainable source for the baseline SoftAP setup page.
The board component compresses it deterministically at build time and serves
the generated body with `Content-Encoding: gzip`; no generated C asset is
checked into the repository. The page remains self-contained because captive
clients cannot reach external style sheets, scripts, fonts, or images before
station provisioning succeeds.

The small connecting acknowledgement stays as plain embedded HTML so the
credential POST can finish before Wi-Fi changes channel. A product-provided
portal continues to use its own `html`, `html_size`, and optional
`content_encoding` descriptor fields and bypasses the baseline asset.
