#!/bin/zsh
# Build the reference application and product template from committed sources,
# and validate both against the pinned esp-mosaico-utils Recovery bundle.
# --with-recovery is accepted for older callers; the check always runs now.
set -euo pipefail
case "${1:-}" in
  "") ;;
  --with-recovery) ;;
  --help|-h)
    print -- "Usage: $0 [--with-recovery]"
    print -- "Build application and template and validate the Recovery migration plan."
    exit 0 ;;
  *) print -u2 -- "Unknown argument: $1"; exit 2 ;;
esac
if (( $# > 1 )); then
  print -u2 -- "Usage: $0 [--with-recovery]"
  exit 2
fi
if [[ -n "${SDKCONFIG_DEFAULTS:-}" ]]; then
  print -u2 -- "Release gate rejects inherited SDKCONFIG_DEFAULTS; use committed project defaults"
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

MOSAICO_KEEP_RELEASE_BUILDS=${MOSAICO_KEEP_RELEASE_BUILDS:-0}

MOSAICO_RELEASE_STAGE_ROOT=${MOSAICO_RELEASE_STAGE_ROOT:-${TMPDIR:-/tmp}}

if [[ -z "${IDF_PATH:-}" ]]; then
  print -u2 -- "ESP-IDF is not active; source export.sh before running this gate"
  exit 2
fi

ROOT=${0:A:h:h}
python3 "$ROOT/tools/verify_release_metadata.py" "$ROOT" --release-gate
python3 "$ROOT/tools/verify_release_environment.py" "$ROOT" "$IDF_PATH"
python3 "$ROOT/tools/sync_mosaico_bsp.py" --verify

RELEASE_STAGE_PARENT=$MOSAICO_RELEASE_STAGE_ROOT
if [[ ! -d "$RELEASE_STAGE_PARENT" ]]; then
  print -u2 -- "Release stage parent does not exist: $RELEASE_STAGE_PARENT"
  exit 2
fi
BUILD_ROOT=$(mktemp -d "$RELEASE_STAGE_PARENT/mosaico-release-builds.XXXXXX")
SOURCE_ROOT="$BUILD_ROOT/source-reference-application"
PRODUCT_APPLICATION_SOURCE_ROOT="$BUILD_ROOT/source-product-application"
RELEASE_COMMIT=$(git -C "$ROOT" rev-parse --verify HEAD)

cleanup() {
  if [[ "$MOSAICO_KEEP_RELEASE_BUILDS" != "1" ]]; then
    rm -rf -- "$BUILD_ROOT"
  fi
}
trap cleanup EXIT

release_sources=("$SOURCE_ROOT" "$PRODUCT_APPLICATION_SOURCE_ROOT")
for release_source_root in "${release_sources[@]}"; do
  python3 "$ROOT/tools/materialize_release_source.py" \
    "$ROOT" "$release_source_root" --revision "$RELEASE_COMMIT"
  python3 "$release_source_root/tools/sync_mosaico_bsp.py" --verify
done
unset release_source_root

build_project() {
  local source_dir=$1
  local name=$2
  local lock_file=$3
  local profile=${4:-}
  local verify_runtime=${5:-1}
  local build_dir="$BUILD_ROOT/$name"
  local sdkconfig="$BUILD_ROOT/$name.sdkconfig"
  local profile_args=()
  if [[ -n "$profile" ]]; then
    profile_args=(-D "MOSAICO_BUILD_PROFILE=$profile")
  fi
  if [[ ! -f "$lock_file" ]]; then
    print -u2 -- "Missing committed dependency lock: $lock_file"
    return 1
  fi
  local lock_hash_before
  lock_hash_before=$(git -C "$ROOT" hash-object "$lock_file")
  (
    cd "$source_dir"
    python "$IDF_PATH/tools/idf.py" --preview -B "$build_dir" \
      -D IDF_TARGET=esp32s31 -D "SDKCONFIG=$sdkconfig" \
      ${profile_args[@]} build
  )
  python3 "$SOURCE_ROOT/tools/verify_retained_recovery_flash_guard.py" \
    "$build_dir"
  if [[ "$verify_runtime" == "1" ]]; then
    python3 "$ROOT/tools/verify_sdkconfig.py" \
      "$build_dir/config/sdkconfig.h" --profile "$profile"
  fi
  if [[ ! -f "$lock_file" ]] || \
      [[ "$(git -C "$ROOT" hash-object "$lock_file")" != "$lock_hash_before" ]]; then
    print -u2 -- "Dependency lock changed during isolated build: $lock_file"
    return 1
  fi
}

verify_release_isolation() {
  local build_dir=$1
  local lock_file=$2
  # ESP-Iris owns routine device I/O. Removed private USB debug and ESP Console
  # stacks stay forbidden in application release images.
  local forbidden='mosaico_debug_|esp_console_(init|cmd_register|run)|usb_lcd'
  local map_files=("$build_dir"/*.map(N))
  if (( ${#map_files} != 1 )); then
    print -u2 -- "Expected one application Map in $build_dir, found ${#map_files}"
    return 1
  fi
  if rg -n "$forbidden" "${map_files[1]}"; then
    print -u2 -- "Release image contains a removed USB debug symbol"
    return 1
  fi
  if [[ ! -f "$lock_file" ]]; then
    print -u2 -- "Missing dependency lock: $lock_file"
    return 1
  fi
}

verify_withcaps_delete_wrap() {
  local build_dir=$1
  local elf_name=$2
  local elf_file="$build_dir/$elf_name"
  local map_files=("$build_dir"/*.map(N))
  if [[ ! -f "$elf_file" ]] || (( ${#map_files} != 1 )); then
    print -u2 -- "Expected $elf_name and one Map for WithCaps wrapper evidence in $build_dir"
    return 1
  fi
  if ! rg -F -- '-Wl,--wrap=vTaskDeleteWithCaps' "$build_dir/build.ninja" >/dev/null; then
    print -u2 -- "Final link command is missing the WithCaps delete wrapper"
    return 1
  fi
  if ! rg -F -- '__wrap_vTaskDeleteWithCaps' "${map_files[1]}" >/dev/null; then
    print -u2 -- "Application Map is missing __wrap_vTaskDeleteWithCaps"
    return 1
  fi

  local nm_tool=${CROSS_COMPILE:-riscv32-esp-elf-}nm
  local objdump_tool=${CROSS_COMPILE:-riscv32-esp-elf-}objdump
  if ! command -v "$nm_tool" >/dev/null ||
     ! command -v "$objdump_tool" >/dev/null; then
    print -u2 -- "riscv32-esp-elf (ESP32-S31) nm/objdump tools are unavailable for linker evidence"
    return 1
  fi
  local wrapper_count
  wrapper_count=$("$nm_tool" --defined-only "$elf_file" |
    awk '$3 == "__wrap_vTaskDeleteWithCaps" { count++ } END { print count + 0 }')
  if [[ "$wrapper_count" != "1" ]]; then
    print -u2 -- "Expected one defined WithCaps wrapper, found $wrapper_count"
    return 1
  fi
  local httpd_disassembly
  httpd_disassembly=$("$objdump_tool" -d --disassemble=httpd_thread \
    "$elf_file")
  if ! print -r -- "$httpd_disassembly" |
       rg -F -- '<__wrap_vTaskDeleteWithCaps>' >/dev/null; then
    print -u2 -- "esp_http_server httpd_thread does not call the WithCaps wrapper"
    return 1
  fi
}

verify_reference_artifacts() {
  local build_dir=$1
  local suffix
  for suffix in bin elf; do
    if [[ ! -f "$build_dir/esp_mosaico.$suffix" ]]; then
      print -u2 -- "Missing canonical esp_mosaico.$suffix artifact in $build_dir"
      return 1
    fi
  done
}

build_project "$SOURCE_ROOT" reference-application \
  "$SOURCE_ROOT/dependencies.lock" application
verify_release_isolation "$BUILD_ROOT/reference-application" \
  "$SOURCE_ROOT/dependencies.lock"
verify_reference_artifacts "$BUILD_ROOT/reference-application"
verify_withcaps_delete_wrap "$BUILD_ROOT/reference-application" "esp_mosaico.elf"

build_project "$PRODUCT_APPLICATION_SOURCE_ROOT/examples/product_template" \
  product-template-application \
  "$PRODUCT_APPLICATION_SOURCE_ROOT/examples/product_template/dependencies.lock" application
verify_release_isolation "$BUILD_ROOT/product-template-application" \
  "$PRODUCT_APPLICATION_SOURCE_ROOT/examples/product_template/dependencies.lock"
verify_withcaps_delete_wrap "$BUILD_ROOT/product-template-application" \
  "mosaico_product_template.elf"

# The Recovery is esp-mosaico-utils' reviewed bundle, never built here; check
# that both applications and their resources fit it exactly.
for application_build in reference-application product-template-application; do
  python3 "$SOURCE_ROOT/tools/migrate_to_utils_recovery.py" \
    --application-build "$BUILD_ROOT/$application_build" --check-build
done
python3 "$ROOT/tools/verify_release_environment.py" "$ROOT" "$IDF_PATH"
python3 "$ROOT/tools/sync_mosaico_bsp.py" --verify
if [[ "$(git -C "$ROOT" rev-parse --verify HEAD)" != "$RELEASE_COMMIT" ]]; then
  print -u2 -- "Mosaico IDEA SDK HEAD changed while the release gate was running"
  exit 1
fi

if [[ "$MOSAICO_KEEP_RELEASE_BUILDS" == "1" ]]; then
  print -- "FIRMWARE BUILD GATE PASS: $BUILD_ROOT"
else
  print -- "FIRMWARE BUILD GATE PASS: temporary build trees will be removed"
fi
