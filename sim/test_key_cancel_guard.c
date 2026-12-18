#include <assert.h>
#include <stdbool.h>
#include <stdint.h>

#include "mosaico_key_cancel_guard.h"

#define SETTLE_MS 1000u
#define FAIL_SAFE_MS 5000u

static void test_cancel_before_late_down(void)
{
    mosaico_key_cancel_guard_t guard = {0};
    mosaico_key_cancel_guard_arm(&guard, 100u, SETTLE_MS, FAIL_SAFE_MS);

    assert(mosaico_key_cancel_guard_consume(
            &guard, 0x01u, true, true, 300u, SETTLE_MS));
    assert(guard.physical_mask == 0x01u);
    assert(!mosaico_key_cancel_guard_expire(&guard, 1100u));
    assert(mosaico_key_cancel_guard_consume(
            &guard, 0x01u, false, true, 1200u, SETTLE_MS));
    assert(guard.physical_mask == 0u);
    assert(!mosaico_key_cancel_guard_expire(&guard, 2199u));
    assert(mosaico_key_cancel_guard_expire(&guard, 2200u));
}

static void test_composite_release_and_first_new_down(void)
{
    mosaico_key_cancel_guard_t guard = {0};
    assert(!mosaico_key_cancel_guard_consume(
            &guard, 0x01u, true, true, 10u, SETTLE_MS));
    assert(!mosaico_key_cancel_guard_consume(
            &guard, 0x02u, true, true, 20u, SETTLE_MS));
    assert(guard.physical_mask == 0x03u);

    mosaico_key_cancel_guard_arm(&guard, 30u, SETTLE_MS, FAIL_SAFE_MS);
    assert(mosaico_key_cancel_guard_consume(
            &guard, 0x01u, false, true, 100u, SETTLE_MS));
    assert(guard.physical_mask == 0u);

    /* No tick is required before input dispatch at the exact deadline. */
    assert(!mosaico_key_cancel_guard_consume(
            &guard, 0x02u, true, true, 1100u, SETTLE_MS));
    assert(!guard.suppressed);
    assert(guard.physical_mask == 0x02u);
}

static void test_lost_up_has_a_bounded_fail_safe(void)
{
    mosaico_key_cancel_guard_t guard = {0};
    assert(!mosaico_key_cancel_guard_consume(
            &guard, 0x01u, true, false, 100u, SETTLE_MS));
    mosaico_key_cancel_guard_arm(&guard, 200u, SETTLE_MS, FAIL_SAFE_MS);
    assert(!mosaico_key_cancel_guard_expire(&guard, 5199u));
    assert(mosaico_key_cancel_guard_expire(&guard, 5200u));
    assert(guard.physical_mask == 0u);
}

static void test_deadlines_wrap(void)
{
    mosaico_key_cancel_guard_t guard = {0};
    const uint32_t now = UINT32_MAX - 500u;
    mosaico_key_cancel_guard_arm(&guard, now, SETTLE_MS, FAIL_SAFE_MS);
    assert(!mosaico_key_cancel_guard_expire(&guard, 498u));
    assert(mosaico_key_cancel_guard_expire(&guard, 499u));
}

static void test_product_release_pairing(void)
{
    /* Non-exclusive key policies always report the release to the product;
     * an exclusive policy reports it only for a product-owned press. */
    assert(mosaico_key_cancel_product_release_mask(
            0x03u, false, false) == 0x03u);
    assert(mosaico_key_cancel_product_release_mask(
            0x03u, true, true) == 0x03u);
    assert(mosaico_key_cancel_product_release_mask(
            0x03u, false, true) == 0u);
}

int main(void)
{
    test_cancel_before_late_down();
    test_composite_release_and_first_new_down();
    test_lost_up_has_a_bounded_fail_safe();
    test_deadlines_wrap();
    test_product_release_pairing();
    return 0;
}
