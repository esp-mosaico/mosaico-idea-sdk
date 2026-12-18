#!/usr/bin/env bash
# Source this file so the caller uses the exact IDF's exported Python and tools.
set -euo pipefail

mosaico_ci_root="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$mosaico_ci_root"
[[ "$(uname -s)" == Linux && "$(uname -m)" == x86_64 ]] || { echo "CI requires Linux amd64 (the GSP lock has no Linux arm64 tools)" >&2; return 1; }
if [[ "${CI:-}" == true && ( "${CI_DISPOSABLE_ENVIRONMENT:-}" != true || -z "${CI_JOB_IMAGE:-}" ) ]]; then
    echo "CI requires a disposable container executor using the configured image; shell/SSH executors are unsupported" >&2
    return 1
fi
# The pinned minimal Ubuntu image is also used for local clean acceptance.
# Install all host prerequisites here; do not inherit an unrelated IDF image's
# toolchain or depend on runner host libraries.
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y --no-install-recommends \
    ca-certificates git python3 python3-venv python3-pip build-essential \
    cmake ninja-build ccache flex bison gperf libffi-dev libssl-dev dfu-util \
    libusb-1.0-0 libudev1 patch libsdl2-2.0-0 libgl1 libegl1 libxkbcommon0
# Gitlinks remain exact; the public GitHub submodule needs no runner SSH key.
git submodule sync --recursive
git -c url.https://github.com/.insteadOf=git@github.com: submodule update --init --recursive --depth=1
export MOSAICO_CI_CACHE="${MOSAICO_CI_CACHE:-$mosaico_ci_root/.cache/ci}"
export IDF_TOOLS_PATH="${IDF_TOOLS_PATH:-$MOSAICO_CI_CACHE/idf-tools}"
export ESP_GSP_TOOLS_CACHE="$MOSAICO_CI_CACHE/gsp-tools"
export GSP_TOOLS_CACHE_DIR="$ESP_GSP_TOOLS_CACHE"
mosaico_ci_idf_commit="$(python3 -c 'import sys; sys.path.insert(0, "tools"); from verify_release_environment import ESP_IDF_MASTER_COMMIT; print(ESP_IDF_MASTER_COMMIT)')"
mosaico_ci_idf="$MOSAICO_CI_CACHE/esp-idf-${mosaico_ci_idf_commit:0:12}"
python3 tools/setup_pinned_idf.py --download --commit "$mosaico_ci_idf_commit" --target "$mosaico_ci_idf"
"$mosaico_ci_idf/install.sh" esp32s31
source "$mosaico_ci_idf/export.sh"
python -m pip install --disable-pip-version-check -r tools/ci/requirements.txt
python tools/ci/install_gsp_tools.py
python tools/check_gsp_tools.py
