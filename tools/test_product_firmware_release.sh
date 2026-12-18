#!/bin/zsh
# Build one standalone product from isolated committed product and baseline objects.
set -euo pipefail
PRODUCT_ARGUMENT=""
for argument in "$@"; do
  case "$argument" in
    # Accepted for older callers: the Recovery migration plan is always
    # checked now, and the Recovery itself is never built here.
    --with-recovery) ;;
    --help|-h)
      print -- "Usage: $0 [PRODUCT_ROOT] [--with-recovery]"
      print -- "Build the pinned product and validate its Recovery migration plan."
      exit 0 ;;
    -*) print -u2 -- "Unknown argument: $argument"; exit 2 ;;
    *)
      if [[ -n "$PRODUCT_ARGUMENT" ]]; then
        print -u2 -- "Only one product root is accepted"; exit 2
      fi
      PRODUCT_ARGUMENT=$argument ;;
  esac
done
if [[ -n "${SDKCONFIG_DEFAULTS:-}" ]]; then
  print -u2 -- "Release gate rejects inherited SDKCONFIG_DEFAULTS; use committed product defaults"
  exit 2
fi
unset SDKCONFIG_DEFAULTS
for git_env_name in ${(k)parameters}; do
  [[ "$git_env_name" == GIT_* ]] && unset "$git_env_name"
done
unset git_env_name
export GIT_NO_REPLACE_OBJECTS=1
export GIT_ATTR_NOSYSTEM=1
export PYTHONDONTWRITEBYTECODE=1
export IDF_COMPONENT_STRICT_CHECKSUM=1
export IDF_COMPONENT_OVERWRITE_MANAGED_COMPONENTS=0
export IDF_COMPONENT_SUPPRESS_UNKNOWN_FILE_WARNINGS=0

MOSAICO_KEEP_PRODUCT_RELEASE_BUILD=${MOSAICO_KEEP_PRODUCT_RELEASE_BUILD:-0}

if [[ -z "${IDF_PATH:-}" ]]; then
  print -u2 -- "ESP-IDF is not active; source export.sh before running this gate"
  exit 2
fi

PRODUCT_ROOT=${PRODUCT_ARGUMENT:-$PWD}
PRODUCT_ROOT=${PRODUCT_ROOT:A}
LOCAL_BASELINE="$PRODUCT_ROOT/third_party/mosaico-idea-sdk"

if [[ ! -f "$LOCAL_BASELINE/cmake/mosaico_baseline.cmake" ]]; then
  print -u2 -- "Initialize the committed baseline first: git submodule update --init --recursive"
  exit 2
fi

python3 "$LOCAL_BASELINE/tools/verify_product_baseline.py" "$PRODUCT_ROOT"
python3 "$LOCAL_BASELINE/tools/verify_product_version_metadata.py" \
  --release-gate "$PRODUCT_ROOT"
python3 "$LOCAL_BASELINE/tools/verify_release_metadata.py" \
  --release-gate "$LOCAL_BASELINE"
# Native GSP scene, geometry and font contracts are checked during configure.
python3 "$LOCAL_BASELINE/tools/verify_release_environment.py" \
  "$LOCAL_BASELINE" "$IDF_PATH"
python3 "$LOCAL_BASELINE/tools/sync_mosaico_bsp.py" --verify

PRODUCT_COMMIT=$(git -C "$PRODUCT_ROOT" rev-parse --verify 'HEAD^{commit}')
BASELINE_COMMIT=$(git -C "$LOCAL_BASELINE" rev-parse --verify 'HEAD^{commit}')
BUILD_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/mosaico-product-release.XXXXXX")
SOURCE_ROOT="$BUILD_ROOT/source-application"
APPLICATION_BUILD="$BUILD_ROOT/build-application"
APPLICATION_SDKCONFIG="$BUILD_ROOT/sdkconfig.application"

cleanup() {
  if [[ "$MOSAICO_KEEP_PRODUCT_RELEASE_BUILD" != "1" ]]; then
    rm -rf -- "$BUILD_ROOT"
  fi
}
trap cleanup EXIT

verify_snapshot_unchanged() {
  local label=$1
  local source_root=$2
  local baseline_root=$3
  local product_head baseline_head product_status baseline_status
  if ! product_head=$(git -C "$source_root" rev-parse --verify 'HEAD^{commit}') || \
     ! baseline_head=$(git -C "$baseline_root" rev-parse --verify 'HEAD^{commit}') || \
     ! product_status=$(git -C "$source_root" status --porcelain \
        --untracked-files=all --ignore-submodules=untracked) || \
     ! baseline_status=$(git -C "$baseline_root" status --porcelain \
        --untracked-files=all); then
    print -u2 -- "$label isolated source integrity query failed"
    return 1
  fi
  if [[ "$product_head" != "$PRODUCT_COMMIT" ]] || \
     [[ "$baseline_head" != "$BASELINE_COMMIT" ]] || \
     [[ -n "$product_status" ]] || [[ -n "$baseline_status" ]]; then
    print -u2 -- "$label isolated committed source changed during the release build"
    return 1
  fi
}

python3 "$LOCAL_BASELINE/tools/materialize_product_release.py" \
  "$PRODUCT_ROOT" "$SOURCE_ROOT"
ISOLATED_BASELINE="$SOURCE_ROOT/third_party/mosaico-idea-sdk"
python3 "$ISOLATED_BASELINE/tools/sync_mosaico_bsp.py" --verify
verify_snapshot_unchanged application "$SOURCE_ROOT" "$ISOLATED_BASELINE"

APPLICATION_LOCK_FILE="$SOURCE_ROOT/dependencies.lock"
if [[ ! -f "$APPLICATION_LOCK_FILE" ]]; then
  print -u2 -- "Missing committed product dependency lock in an isolated profile source"
  exit 1
fi
APPLICATION_LOCK_HASH_BEFORE=$(git -C "$SOURCE_ROOT" hash-object "$APPLICATION_LOCK_FILE")

build_product_profile() {
  local profile=$1
  local source_root=$2
  local baseline_root=$3
  local build_dir=$4
  local sdkconfig_path=$5
  python "$IDF_PATH/tools/idf.py" -C "$source_root" -B "$build_dir" \
    --preview -D IDF_TARGET=esp32s31 -D "SDKCONFIG=$sdkconfig_path" \
    -D "MOSAICO_BUILD_PROFILE=$profile" build
  python3 "$baseline_root/tools/verify_retained_recovery_flash_guard.py" \
    "$build_dir"
  python3 "$baseline_root/tools/verify_sdkconfig.py" \
    "$build_dir/config/sdkconfig.h" --allow-product-nimble \
    --profile "$profile"
}

build_product_profile application "$SOURCE_ROOT" "$ISOLATED_BASELINE" \
  "$APPLICATION_BUILD" "$APPLICATION_SDKCONFIG"
if [[ ! -f "$APPLICATION_LOCK_FILE" ]] || \
   [[ "$(git -C "$SOURCE_ROOT" hash-object "$APPLICATION_LOCK_FILE")" != \
      "$APPLICATION_LOCK_HASH_BEFORE" ]] || \
   ! git -C "$SOURCE_ROOT" diff --quiet -- dependencies.lock; then
  print -u2 -- "Application dependency lock changed during the isolated build"
  exit 1
fi
if [[ -e "$SOURCE_ROOT/sdkconfig" || -e "$SOURCE_ROOT/sdkconfig.old" ]]; then
  print -u2 -- "Release build wrote sdkconfig state into the isolated source tree"
  exit 1
fi

# The product must fit the pinned esp-mosaico-utils Recovery bundle exactly;
# the Recovery itself is esp-mosaico-utils' reviewed image, never built here.
python3 "$ISOLATED_BASELINE/tools/migrate_to_utils_recovery.py" \
  --application-build "$APPLICATION_BUILD" --check-build
python3 "$ISOLATED_BASELINE/tools/sync_mosaico_bsp.py" --verify
verify_snapshot_unchanged application "$SOURCE_ROOT" "$ISOLATED_BASELINE"

python3 "$LOCAL_BASELINE/tools/verify_product_baseline.py" "$PRODUCT_ROOT"
python3 "$LOCAL_BASELINE/tools/verify_product_version_metadata.py" \
  --release-gate "$PRODUCT_ROOT"
python3 "$LOCAL_BASELINE/tools/verify_release_metadata.py" \
  --release-gate "$LOCAL_BASELINE"
python3 "$LOCAL_BASELINE/tools/verify_release_environment.py" \
  "$LOCAL_BASELINE" "$IDF_PATH"
python3 "$LOCAL_BASELINE/tools/sync_mosaico_bsp.py" --verify
if [[ "$(git -C "$PRODUCT_ROOT" rev-parse --verify 'HEAD^{commit}')" != \
      "$PRODUCT_COMMIT" ]]; then
  print -u2 -- "Product HEAD changed while the release gate was running"
  exit 1
fi
if [[ "$(git -C "$LOCAL_BASELINE" rev-parse --verify 'HEAD^{commit}')" != \
      "$BASELINE_COMMIT" ]]; then
  print -u2 -- "Pinned baseline HEAD changed while the release gate was running"
  exit 1
fi

if [[ "$MOSAICO_KEEP_PRODUCT_RELEASE_BUILD" == "1" ]]; then
  print -- "PRODUCT FIRMWARE RELEASE GATE PASS: $BUILD_ROOT"
else
  print -- "PRODUCT FIRMWARE RELEASE GATE PASS: temporary build tree will be removed"
fi
