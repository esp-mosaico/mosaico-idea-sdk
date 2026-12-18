/**
 * mosaico_haptic.h — haptic feedback patterns (vibration motor).
 *
 * Stable hook payload values; append only. The pattern timings live in the
 * design truth (mosaico_spec.h MOSAICO_SPEC_HAPTIC_*); the board layer renders them on
 * the motor PWM without blocking the caller. Haptics are an independent
 * physical channel: they are deliberately NOT gated by the sounds
 * preference. The independent haptic-feedback preference gates the runtime's
 * central chrome_haptic() funnel.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    /* Light tick: an accepted tap or physical-key acknowledgement. */
    MOSAICO_HAPTIC_TICK = 0,
    /* Positive completion: wake word accepted, provisioning done, charger. */
    MOSAICO_HAPTIC_CLICK,
    /* Negative double pulse: refused action or reported failure. */
    MOSAICO_HAPTIC_DOUBLE,
    /* Product reminder: strong triple pulse (mosaico_rt_haptic; the product
     * applies its own quiet-mode policy before requesting it). */
    MOSAICO_HAPTIC_ALERT,
    MOSAICO_HAPTIC_COUNT,
} mosaico_haptic_t;

#ifdef __cplusplus
}
#endif
