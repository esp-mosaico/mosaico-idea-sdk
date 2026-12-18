/**
 * ESP-Mosaico interaction constants for the native GSP system shell.
 * The mosaico_spec.h filename and MOSAICO_SPEC_* symbols are the public ABI.
 * Coordinates are native 480x480 device pixels for both touch and display.
 * Hardware: ESP32-S31 Mosaico, CO5300 AMOLED and CST9217 touch controller.
 * Include this file directly instead of duplicating constants in product code.
 * This file mirrors mosaico-spec.json; report any mismatch.
 */
#ifndef MOSAICO_SPEC_H
#define MOSAICO_SPEC_H

/* ---- Screen ---- */
#define MOSAICO_SPEC_SCREEN_D                480     /* Square screen side in px (shape=square; touch and display share one space). */
#define MOSAICO_SPEC_MIN_TAP_TARGET          59      /* Minimum tap target in px (about 12% of the side). */

/* Native square-screen shell and gesture origins. */
#define MOSAICO_SPEC_STATUS_BAR_H           48
#define MOSAICO_SPEC_HOME_ORIGIN_Y          456
#define MOSAICO_SPEC_HOME_CONFIRM_PX        53
#define MOSAICO_SPEC_EDGE_ORIGIN_PX         48
#define MOSAICO_SPEC_PANEL_PULL_CONFIRM_PX  53
#define MOSAICO_SPEC_SCREEN_CORNER_R        60

/* ---- Zones (01): four edge strips plus the content area (everything else) ---- */
#define MOSAICO_SPEC_STRIP_W                 64      /* Visual width of an edge strip in px (about 4-5 mm). */
#define MOSAICO_SPEC_STRIP_LEN_PCT           74      /* Strip length as a percentage of the side. */
#define MOSAICO_SPEC_STRIP_HIT_PAD           15      /* Touch area extends this far around the visual strip (visual != hit area). */
#define MOSAICO_SPEC_AXIS_LOCK_PX            20      /* Travel at or past this locks the axis (|dx| > |dy| is horizontal). */
/* Straight-edge layout inset is 12 px; R60 corners need separate clearance. */

/* ---- Gesture decisions (02) ---- */
/* Horizontal pages follow pointer travel 1:1 after the axis-lock slop, clamped to one screen. */
#define MOSAICO_SPEC_MODE_CONFIRM_PX         80      /* Horizontal mode commit distance. */
#define MOSAICO_SPEC_MODE_ENTER_PX           128     /* Horizontal entry offset in the swipe direction. */
#define MOSAICO_SPEC_STYLE_CONFIRM_PX        40      /* Product style transition threshold. */
#define MOSAICO_SPEC_STYLE_ENTER_PX          128     /* Style transition offset. */
#define MOSAICO_SPEC_DRAG_GAIN               1.25f   /* Product style preview gain. */
/* Horizontal flick: a fast release commits before MODE_CONFIRM_PX. Velocity is
 * a two-point slope over the recent samples; a release later than STALE_MS
 * after the last movement is a hold, never a flick. */
#define MOSAICO_SPEC_MODE_FLING_MIN_PX          40   /* Raw travel a flick must cover. */
#define MOSAICO_SPEC_MODE_FLING_PX_PER_S        600  /* 0.6 px/ms release velocity floor. */
#define MOSAICO_SPEC_MODE_FLING_STALE_MS        40   /* Release this long after the last move is a hold. */
#define MOSAICO_SPEC_MODE_VELOCITY_WINDOW_MS    100  /* Samples older than this do not vote. */
#define MOSAICO_SPEC_MODE_VELOCITY_MIN_SAMPLES  3
#define MOSAICO_SPEC_MODE_VELOCITY_MIN_SPAN_MS  20
/* Latency lead: the page runs ahead of the finger by velocity x LEAD_MS to hide
 * the TE-paced display pipeline, then decays once samples stop arriving. */
#define MOSAICO_SPEC_MODE_LEAD_MS               40   /* 0 disables the lead. */
#define MOSAICO_SPEC_MODE_LEAD_MAX_PX           40
#define MOSAICO_SPEC_MODE_LEAD_IDLE_MS          30   /* No sample for this long starts the decay. */
#define MOSAICO_SPEC_MODE_LEAD_DECAY_MS         80   /* Linear decay to zero. */
#define MOSAICO_SPEC_EDGE_ADJ_PCT_PER_PX     0.32f   /* Native edge adjustment per device pixel. */
#define MOSAICO_SPEC_BRI_MIN                 10      /* Minimum brightness %, prevents a black display. */
#define MOSAICO_SPEC_BRI_MAX                 100
#define MOSAICO_SPEC_VOL_MIN                 0
#define MOSAICO_SPEC_VOL_MAX                 100
#define MOSAICO_SPEC_VOL_DEFAULT             75      /* Clear speech on the compact speaker. */

/* ---- Settings panel (04) ---- */
#define MOSAICO_SPEC_PANEL_OPEN_RATIO        0.11041667f   /* Native panel pull distance divided by 480. */
#define MOSAICO_SPEC_PANEL_OPEN_PX           53     /* Native finger travel required to open. */
#define MOSAICO_SPEC_PANEL_CLOSE_PX          53      /* Upward travel required to close. */
#define MOSAICO_SPEC_PANEL_SETTLE_MS         160     /* Release-to-open/close panel motion. */
#define MOSAICO_SPEC_PANEL_AUTOCLOSE_MS      0    /* Disabled: leave the panel only by explicit input. */
#define MOSAICO_SPEC_PANEL_GRAB_H            60      /* Centered 60x60 chevron target. */
#define MOSAICO_SPEC_PANEL_CONTENT_Y         60      /* Project controls start here. */
#define MOSAICO_SPEC_PANEL_FOOTER_Y          396     /* Fixed controls row. */
#define MOSAICO_SPEC_SLIDER_ROW_MIN_H        60      /* Minimum height of a panel slider's full-row drag area in px. */
/* The panel background has two opacities: MOTION while dragging and settling,
 * then SETTLED_ADD points more once settled; a MOTION above SETTLED_CAP settles at 100 (opaque), so panel
 * text never overlaps the status content underneath. The lower edge is a plain
 * straight line: never add a soft or tapered band. */
#define MOSAICO_SPEC_PANEL_OPA_MOTION_PCT    70      /* Opacity % while dragging or moving. */
#define MOSAICO_SPEC_PANEL_OPA_SETTLED_ADD   30      /* Percentage points added once settled. */
#define MOSAICO_SPEC_PANEL_OPA_SETTLED_CAP   100      /* A motion opacity above this settles straight to 100. */

/* ---- HUD feedback ---- */
#define MOSAICO_SPEC_HUD_FADE_MS             600     /* Brightness/volume edge bar fades out after release. */
#define MOSAICO_SPEC_HUD_COMMAND_HOLD_MS     1600    /* Readable feedback for programmatic controls. */
#define MOSAICO_SPEC_HUD_SCRIM_OPA           0       /* Keep the active app visible behind edge adjustments. */
#define MOSAICO_SPEC_HUD_CARD_OPA            132     /* Local contrast without a full-screen blackout. */
#define MOSAICO_SPEC_HUD_CARD_BORDER_OPA     72
#define MOSAICO_SPEC_DIM_MAX                 0.72f   /* Maximum dimming factor at the lowest brightness. */

/* ---- Physical keys (02; the lock key behaves like a Home button) ---- */
/* Three keys: the lock key AI-BUTTON/GPIO7 (the only one with system meaning:
 * a click goes back one level, sleeps at Home and wakes when off; a double
 * click goes Home; a hold starts hands-free voice), the action key BOOT/GPIO61
 * (no system meaning; raw edges go to the product) and the power key (handled
 * by the hardware power path). The two-key chord and on_key_double are retired:
 * new designs must not use them. */
#define MOSAICO_SPEC_KEY_HOLD_MS             550     /* Held at least this long = hold (lock key: hands-free AI voice). */
#define MOSAICO_SPEC_KEY_DBL_WINDOW_MS       450     /* Double-click window; a single click waits for it to close. */
#define MOSAICO_SPEC_PTT_PREROLL_MS          1000    /* The microphone ring buffer records from the press; a confirmed turn reads back (no clipped first word). */

/* ---- Accidental-touch guards (03, four rules) ---- */
#define MOSAICO_SPEC_WAKE_SUSPEND_MS         1000    /* Edge gestures pause after a wake (not after relighting mid-fade) against grip touches; applies to touch wakes too. */
#define MOSAICO_SPEC_TOUCH_JUMP_REJECT_PX    80      /* Touch jumps between samples beyond this are dropped (grip noise). */
/* Motion events (IMU, blowing) go to the content layer only; they must never pause a gesture. */

/* ---- Position dots (02, dot standard) ---- */
#define MOSAICO_SPEC_HINT_FADEOUT_MS         1000    /* Dots fade out this long after a swipe is released. */
#define MOSAICO_SPEC_STATUS_NAME_MS          3000    /* The page name stays in the middle of the status bar this long after a swipe settles. */
#define MOSAICO_SPEC_HINT_PROGRESSIVE_SHOTS  3       /* Progressive hints: the first N wakes show the dots, then never again. */
#define MOSAICO_SPEC_HINT_PROGRESSIVE_MS     3000    /* How long each progressive hint stays visible. */
#define MOSAICO_SPEC_HOMEBAR_VISIBLE_MS      3000    /* Home bar visibility after reveal or gesture release. */
#define MOSAICO_SPEC_HOMEBAR_IDLE_ALPHA      0.42f   /* Subtle idle Home indicator. */
#define MOSAICO_SPEC_HOMEBAR_ACTIVE_ALPHA    1.00f   /* Bright on a confirmed Home drag. */

/* Source compatibility for pre-8.3 products. The runtime ignores these values. */
#define MOSAICO_SPEC_BOOT_BRAND_MAX_MS       3000
#define MOSAICO_SPEC_BOOT_CONNECT_MAX_MS     30000
#define MOSAICO_SPEC_PROV_QR_BOOT_Y          108
#define MOSAICO_SPEC_PROV_QR_PANEL_Y         139

/* ---- Reset and network setup ---- */
#define MOSAICO_SPEC_RESET_HOLD_MS           3000    /* Factory-reset hold time (resets only once the fill is complete). */
#define MOSAICO_SPEC_PROV_DIM_MS             60000   /* An untouched setup screen dims to standby (touch restores it; the SoftAP keeps running). */
#define MOSAICO_SPEC_PROV_QR_CANVAS_PX       145     /* QR canvas = module count x an integer scale (29 x 5), measured with the SoftAP payload. */
#define MOSAICO_SPEC_PROV_QR_BORDER_PX       5       /* Completes the standards-safe four-module quiet zone. */
#define MOSAICO_SPEC_PROV_QR_OUTER_PX        155     /* Canvas plus the white border on both sides. */
#define MOSAICO_SPEC_PROV_QR_X             ((MOSAICO_SPEC_SCREEN_D - MOSAICO_SPEC_PROV_QR_OUTER_PX) / 2)

/* ---- Fonts: one Source Han family, generated for the current GSP roles ---- */
#define MOSAICO_SPEC_FONT_FAMILY             "Source Han Sans SC / Noto Sans SC (OFL)"
#define MOSAICO_SPEC_FONT_FILE               "SourceHanSansSC-Normal.otf"
#define MOSAICO_SPEC_FONT_SHA256             "7e5b7e586262f5e187c3397935b3a0dfbe28e08a916be0f60ec7fee2b50abd6d"
#define MOSAICO_SPEC_FONT_SIZE_EMPHASIS      20      /* System controls and setup emphasis. */
#define MOSAICO_SPEC_FONT_SIZE_BODY          24      /* System body and conversation fallback. */
#define MOSAICO_SPEC_FONT_SIZE_UNIT_NUM      24      /* Compact system units. */
#define MOSAICO_SPEC_FONT_SIZE_TITLE         36      /* System titles. */
#define MOSAICO_SPEC_FONT_SIZE_DATA_VALUE    64      /* System adjustment values. */
#define MOSAICO_SPEC_FONT_SIZE_HUD_NUM       104     /* System HUD values. */
#define MOSAICO_SPEC_FONT_SIZE_WORDMARK      56      /* Boot wordmark. */
#define MOSAICO_SPEC_FONT_MIN_TEXT_PX        20

/* ---- HUD bar style (02): a single bar (the square screen dropped the arc in v2.7.0) ---- */
#define MOSAICO_SPEC_HUD_BAR_H               224     /* Longer vertical capsule for clearer edge feedback. */
#define MOSAICO_SPEC_HUD_BAR_W               24      /* Capsule width at 480 px. */
#define MOSAICO_SPEC_HUD_BAR_INSET           64      /* Clear of the 48 px edge-origin band. */
#define MOSAICO_SPEC_HUD_CARD_W              280     /* Centred numeric readout, clear of both capsules. */
#define MOSAICO_SPEC_HUD_CARD_H              144
#define MOSAICO_SPEC_HUD_CARD_Y              ((MOSAICO_SPEC_SCREEN_D - MOSAICO_SPEC_HUD_CARD_H) / 2)

/* ---- Touch feedback baseline ---- */
#define MOSAICO_SPEC_FEEDBACK_FIRST_MS       100     /* Upper bound for the first visual response. */
#define MOSAICO_SPEC_PRESS_MS                80      /* Press scale animation time. */
#define MOSAICO_SPEC_PRESS_SCALE             0.97f   /* Press scale; the layout size does not change. */
#define MOSAICO_SPEC_RELEASE_MS              160     /* Release recovery, easeOutCubic. */
#define MOSAICO_SPEC_DRAG_COMMIT_MS          180     /* Committed drag settlement. */
#define MOSAICO_SPEC_REBOUND_MS              180     /* Rebound below the threshold (a new touch interrupts it at once). */
#define MOSAICO_SPEC_CANCEL_RESET_MS         120     /* Rollback when a hold is cancelled midway. */
#define MOSAICO_SPEC_HIT_GAP_MIN             11      /* Minimum gap between neighbouring hit areas in px. */

/* ---- Paused-gesture toast throttling ---- */
#define MOSAICO_SPEC_SUS_TOAST_SHOW_MS       800     /* Toast duration; at most once per window, and never a full-screen scrim. */
#define MOSAICO_SPEC_SUS_TOAST_COOLDOWN_MS   2000    /* Cooldown before the toast shows again. */

/* ---- Haptic feedback: Vibe Mode's crisp full-drive motor patterns. ---- */
#define MOSAICO_SPEC_HAPTIC_TICK_MS          10      /* Accepted tap/key acknowledgement (Vibe Mode 10 ms pulse). */
#define MOSAICO_SPEC_HAPTIC_TICK_PCT         100
#define MOSAICO_SPEC_HAPTIC_TICK_MIN_GAP_MS  35      /* Vibe Mode 35 ms cooldown for responsive keypad/slider ticks. */
#define MOSAICO_SPEC_HAPTIC_CLICK_MS         24      /* Positive completion (Vibe Mode 24 ms pulse). */
#define MOSAICO_SPEC_HAPTIC_CLICK_PCT        100
#define MOSAICO_SPEC_HAPTIC_DOUBLE_MS        14      /* Rejection/failure pulse length. */
#define MOSAICO_SPEC_HAPTIC_DOUBLE_GAP_MS    45
#define MOSAICO_SPEC_HAPTIC_DOUBLE_PCT       100
#define MOSAICO_SPEC_HAPTIC_ALERT_MS         40      /* Reminder/error pulse length (Vibe Mode 40/60/40 ms). */
#define MOSAICO_SPEC_HAPTIC_ALERT_GAP_MS     60
#define MOSAICO_SPEC_HAPTIC_ALERT_REPEAT     2
#define MOSAICO_SPEC_HAPTIC_ALERT_PCT        100
#define MOSAICO_SPEC_HAPTIC_MIN_GAP_MS       400     /* Minimum gap for repeated status patterns (haptics ignore the sounds switch). */

/* ---- Power (confirmed product behavior) ---- */
/* Screen off = a 150 ms fade of a black overlay, then the CO5300 stops
 * emitting (esp_lcd_panel_disp_on_off). The UI keeps running throughout, so
 * wake events are still drained. Four wake sources: touch, lock key, wake word and charger. */
#define MOSAICO_SPEC_IDLE_SLEEP_MS           900000  /* Fresh and migrated default: 15 min idle starts the fade on battery; a user-selected timeout also applies on a charger. */
#define MOSAICO_SPEC_WAKE_FIRST_FRAME_MS     300     /* Upper bound from wake to the first visible frame; the first input after off only wakes. */

/* ---- Colour roles (07): fixed meaning, theme-dependent values ---- */
/* System = the brand colour; activity = adjusting or in progress; danger =
 * irreversible actions only; status = online green / offline grey. The values
 * below are the device-tuned demo theme; a project must replace them
 * consistently with its own theme: */
#define MOSAICO_SPEC_COLOR_SYSTEM_DEMO       0xFF7A32 /* Primary actions. */
#define MOSAICO_SPEC_COLOR_ACTIVITY_DEMO     0x8CB8FF
#define MOSAICO_SPEC_COLOR_DANGER            0xFF5C63
#define MOSAICO_SPEC_COLOR_OK                0x83E3C4
#define MOSAICO_SPEC_COLOR_OFFLINE           0x8F98A8

#endif /* MOSAICO_SPEC_H */
