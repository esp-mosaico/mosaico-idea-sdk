#pragma once

/* Untyped (MALLOC_CAP_8BIT-only) aligned requests at least this large try
 * PSRAM first; mosaico_wake_sr_alloc.c. ESP-SR's input ring is 51,200 bytes,
 * its largest table 4,096. */
#define MOSAICO_WAKE_SR_PSRAM_FIRST_BYTES (16u * 1024u)
