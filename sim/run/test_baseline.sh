#!/bin/zsh
# Release gate for the reusable system interaction baseline.
set -euo pipefail

cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
ROUNDS=${1:-1}
if ! [[ "$ROUNDS" =~ '^[0-9]+$' ]] || (( ROUNDS < 1 )); then
    echo "release gate requires a positive integer round count" >&2
    exit 2
fi

cmake -S "$ROOT/sim" -B "$ROOT/sim/build"
cmake --build "$ROOT/sim/build" -j8
# The voice model/contract suites, board contracts and release-source gates
# are registered CTest tests, so this one run reports every failure together
# instead of stopping at the first script under set -e.
ctest --test-dir ../build --output-on-failure

# Positive control. The check below is absence-based: if the runtime entry
# points are ever renamed, the pattern stops matching anything, rg exits 1 and
# the boundary rule silently stops being enforced. Prove the pattern still
# matches the framework runtime before trusting a negative result.
if ! rg -q 'mosaico_rt_(init|tick|touch|key|sense|boot_begin|prov_step|voice_event|go_home|set_off|show_guide)\(' "$ROOT/components/mosaico_core"; then
    echo "PRODUCT BOUNDARY FAIL: the boundary pattern no longer matches the"
    echo "framework runtime, so the check below cannot detect anything."
    echo "Update the pattern together with the runtime entry-point names."
    exit 1
fi

if rg -n 'mosaico_rt_(init|tick|touch|key|sense|boot_begin|prov_step|voice_event|go_home|set_off|show_guide)\(' \
    "$ROOT/main" "$ROOT/examples/product_template/main"; then
    echo "PRODUCT BOUNDARY FAIL: product code injects system interaction directly"
    exit 1
fi
echo "PRODUCT BOUNDARY PASS"

# The UI on the runtime: every round replays the runtime's evidence script on
# GSP (tools/gsp_runtime_run.py: its captures, contact sheets and the event
# sequence it must produce). It skips (77) where the pinned GSP tools or the
# esp-gsp package are absent; a release gate does not accept a skip.
for round in $(seq 1 "$ROUNDS"); do
    echo "=== baseline round ${round}/${ROUNDS} ==="
    python3 "$ROOT/tools/gsp_runtime_run.py" --out "$ROOT/sim/build/baseline-r${round}" \
        --build-dir "$ROOT/sim/build/gsp_backend"
done

echo "BASELINE PASS (${ROUNDS} rounds)"
