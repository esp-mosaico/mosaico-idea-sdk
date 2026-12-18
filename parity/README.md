# GSP regression baselines

This directory contains the four native ESP-GSP surface regression baselines:

- `chrome_baseline.json`: toast, wake-guard pill, position dots, home bar, HUD and screen-off overlay (`tools/gsp_chrome_gate.py`).
- `surface_baseline.json`: status bar, boot/provisioning overlay and first-run guide (`tools/gsp_surface_gate.py`).
- `voice_baseline.json`: voice card and XiaoZhi activation page (`tools/gsp_voice_gate.py`).
- `panel_baseline.json`: control centre and settings pages (`tools/gsp_panel_gate.py`).

## Checks

Run the focused gates for the surface you changed:

```sh
python3 tools/gsp_chrome_gate.py --quick
python3 tools/gsp_surface_gate.py --quick
python3 tools/gsp_voice_gate.py --quick
python3 tools/gsp_panel_gate.py --quick
```

Font and icon checks use the seven current system tiers and the conversation
font. Their source and regeneration procedure is
`components/mosaico_fonts/FONT-SOURCE.md`.

Intentional baseline rewrites require `--write-baseline --reason "..."` on a
full gate run. The output records the reason, full Git HEAD, UTC date and dirty
worktree status. Review changed captures with `--sheets DIR` before accepting a
rewrite.

Full UI acceptance runs all 332 states across the four native gates:

```sh
python3 tools/framework_ui_acceptance.py --out /tmp/mosaico-ui-acceptance --build-dir sim/build/gsp_backend
```
