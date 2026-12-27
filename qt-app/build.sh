#!/usr/bin/env bash
# Linux (and other Unix) counterpart of build.ps1: build the Rust bridge, then
# the Qt shell, and optionally the Rust + Qt regression suites.
#
# Requires: Rust (cargo), a C++17 compiler, make, and Qt 6 (qtbase + qtsvg)
# with qmake6 or qmake on PATH. Set QMAKE to pick a specific qmake.
# macOS: builds Vellora.app; --universal builds it for Apple silicon and Intel
# (needs the aarch64-apple-darwin and x86_64-apple-darwin Rust targets).
#
# Usage: qt-app/build.sh [--debug] [--clean] [--test] [--universal]
#                        [--build-root DIR] [--cargo-target-dir DIR] [--jobs N]
set -euo pipefail

project="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
native="$(dirname "$project")"
spec=release
clean=0
run_tests=0
build_only=0
run_only=0
universal=0
macos=0
[[ "$(uname -s)" == Darwin ]] && macos=1
build_root=""
cargo_target_dir="${CARGO_TARGET_DIR:-}"
jobs="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)"

while [[ $# -gt 0 ]]; do
  case "$1" in
    --debug) spec=debug ;;
    --clean) clean=1 ;;
    --test) run_tests=1 ;;
    --build-only) build_only=1 ;;
    --run-only) run_only=1 ;;
    --universal) universal=1 ;;
    --build-root) build_root="$2"; shift ;;
    --cargo-target-dir) cargo_target_dir="$2"; shift ;;
    --jobs|-j) jobs="$2"; shift ;;
    -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}"; exit 0 ;;
    *) echo "Unknown option: $1" >&2; exit 2 ;;
  esac
  shift
done

[[ -n "$build_root" ]] || build_root="$native/target/qt-$spec"
[[ -n "$cargo_target_dir" ]] || cargo_target_dir="$native/target"
mkdir -p "$build_root" "$cargo_target_dir"
build_root="$(cd "$build_root" && pwd)"
cargo_target_dir="$(cd "$cargo_target_dir" && pwd)"
if [[ "$build_only" == 1 && "$run_only" == 1 ]]; then
  echo "--build-only and --run-only cannot be used together." >&2
  exit 2
fi

if [[ "$run_only" == 0 ]]; then
if [[ -z "${QMAKE:-}" ]]; then
  if command -v qmake6 >/dev/null 2>&1; then QMAKE=qmake6
  elif command -v qmake >/dev/null 2>&1; then QMAKE=qmake
  else echo "qmake6/qmake not found; install Qt 6 or set QMAKE." >&2; exit 1
  fi
fi
qt_version="$("$QMAKE" -query QT_VERSION)"
if [[ "${qt_version%%.*}" != 6 ]]; then
  echo "Qt 6 is required; $QMAKE reports Qt $qt_version." >&2
  exit 1
fi
echo "Qt: $qt_version ($QMAKE); output: $build_root"

export CARGO_TARGET_DIR="$cargo_target_dir"
cargo_args=(build --manifest-path "$native/Cargo.toml" --locked -p vellora-bridge)
[[ "$spec" == release ]] && cargo_args+=(--release)
qmake_extra=()
if [[ "${VELLORA_CCACHE:-0}" == 1 ]] && command -v ccache >/dev/null 2>&1; then
  if [[ "$macos" == 1 ]]; then
    cc_bin="$(xcrun --find clang 2>/dev/null || command -v clang)"
    cxx_bin="$(xcrun --find clang++ 2>/dev/null || command -v clang++)"
  else
    cc_bin="$(command -v gcc || command -v cc)"
    cxx_bin="$(command -v g++ || command -v c++)"
  fi
  qmake_extra+=("QMAKE_CC=ccache $cc_bin" "QMAKE_CXX=ccache $cxx_bin" "QMAKE_LINK=$cxx_bin")
fi
if [[ "$universal" == 1 ]]; then
  [[ "$macos" == 1 ]] || { echo "--universal is for macOS only." >&2; exit 2; }
  cargo "${cargo_args[@]}" --target aarch64-apple-darwin &
  pid_arm64=$!
  cargo "${cargo_args[@]}" --target x86_64-apple-darwin &
  pid_x64=$!
  rc_arm64=0
  rc_x64=0
  wait "$pid_arm64" || rc_arm64=$?
  wait "$pid_x64" || rc_x64=$?
  if [[ "$rc_arm64" != 0 || "$rc_x64" != 0 ]]; then
    echo "Universal Rust bridge build failed (arm64=$rc_arm64, x86_64=$rc_x64)." >&2
    exit 1
  fi
  bridge="$cargo_target_dir/universal/$spec"
  mkdir -p "$bridge"
  lipo -create -output "$bridge/libvellora_bridge.a" \
    "$cargo_target_dir/aarch64-apple-darwin/$spec/libvellora_bridge.a" \
    "$cargo_target_dir/x86_64-apple-darwin/$spec/libvellora_bridge.a"
  qmake_extra+=('QMAKE_APPLE_DEVICE_ARCHS=x86_64 arm64')
else
  cargo "${cargo_args[@]}"
  bridge="$cargo_target_dir/$spec"
fi
[[ -f "$bridge/libvellora_bridge.a" ]] || { echo "Missing newly built bridge: $bridge" >&2; exit 1; }

if [[ "$run_tests" == 1 ]]; then
  cargo test --manifest-path "$native/Cargo.toml" --locked -p vellora-core -p vellora-md -p vellora-bridge
fi

build_qt_project() {
  local pro="$1" output="$2" test_hooks="${3:-0}" make_jobs="${4:-$jobs}" extra_arg="${5:-}" defines bundle=()
  mkdir -p "$output"
  (
    cd "$output"
    # Let the generated makefile clean only its own outputs. Never glob sources.
    if [[ "$clean" == 1 && -f Makefile ]]; then make clean; fi
    if [[ "$test_hooks" == 1 ]]; then defines='DEFINES+=VELLORA_ENABLE_TEST_HOOKS'
    else defines='DEFINES-=VELLORA_ENABLE_TEST_HOOKS'; fi
    # The suites launch the hook-enabled app as ../test-app/Vellora on macOS.
    [[ "$macos" == 1 && "$test_hooks" == 1 ]] && bundle=('CONFIG-=app_bundle')
    "$QMAKE" "$pro" "$defines" "CONFIG+=$spec" 'CONFIG-=debug_and_release' "BRIDGE_DIR=$bridge" \
      ${PREFIX:+"PREFIX=$PREFIX"} ${extra_arg:+"$extra_arg"} ${qmake_extra[@]+"${qmake_extra[@]}"} ${bundle[@]+"${bundle[@]}"}
    make -j"$make_jobs"
  )
}

# Build independent qmake projects concurrently (bash 3.2-compatible for macOS).
# Each entry is "pro|output|test_hooks".
build_qt_projects_parallel() {
  local limit="$1" make_jobs="$2"
  shift 2
  (( limit < 1 )) && limit=1
  (( make_jobs < 1 )) && make_jobs=1
  local pids=() labels=() logs=() exits=() failed=()
  local entry pro output hooks log exit_file idx pid new_pids new_labels new_logs new_exits status
  reap_finished() {
    local block="${1:-0}"
    while [[ ${#pids[@]} -gt 0 ]]; do
      local reaped=0
      new_pids=(); new_labels=(); new_logs=(); new_exits=()
      for (( idx=0; idx<${#pids[@]}; idx++ )); do
        pid="${pids[$idx]}"
        exit_file="${exits[$idx]}"
        if [[ -f "$exit_file" ]]; then
          wait "$pid" || true
          status="$(cat "$exit_file")"
          rm -f "$exit_file"
          echo "==> Built ${labels[$idx]} (exit $status)"
          [[ -f "${logs[$idx]}" ]] && cat "${logs[$idx]}"
          [[ "$status" == 0 ]] || failed+=("${labels[$idx]}: $status")
          reaped=1
        else
          new_pids+=("$pid")
          new_labels+=("${labels[$idx]}")
          new_logs+=("${logs[$idx]}")
          new_exits+=("$exit_file")
        fi
      done
      pids=("${new_pids[@]+"${new_pids[@]}"}")
      labels=("${new_labels[@]+"${new_labels[@]}"}")
      logs=("${new_logs[@]+"${new_logs[@]}"}")
      exits=("${new_exits[@]+"${new_exits[@]}"}")
      if [[ "$block" == 0 || "$reaped" == 1 || ${#pids[@]} -eq 0 ]]; then
        break
      fi
      sleep 0.1
    done
  }
  for entry in "$@"; do
    while [[ ${#pids[@]} -ge "$limit" ]]; do
      reap_finished 1
    done
    IFS='|' read -r pro output hooks extra_arg <<<"$entry"
    mkdir -p "$output"
    log="$output/build.log"
    exit_file="$output/.build.exit"
    rm -f "$exit_file" "$exit_file.tmp"
    (
      set +e
      build_qt_project "$pro" "$output" "${hooks:-0}" "$make_jobs" "${extra_arg:-}" >"$log" 2>&1
      rc=$?
      printf '%s\n' "$rc" >"$exit_file.tmp"
      mv -f "$exit_file.tmp" "$exit_file"
    ) &
    pids+=("$!")
    labels+=("$pro")
    logs+=("$log")
    exits+=("$exit_file")
  done
  while [[ ${#pids[@]} -gt 0 ]]; do
    reap_finished 1
  done
  if [[ ${#failed[@]} -gt 0 ]]; then
    printf 'Qt build failed: %s\n' "${failed[*]}" >&2
    exit 1
  fi
}

# The math renderer, built once and linked by the app and every suite.
microtex_dir="$build_root/microtex"
microtex_lib="$microtex_dir/libmicrotex.a"
if [[ "${VELLORA_REUSE_MICROTEX:-0}" == 1 && "$clean" == 0 && -s "$microtex_lib" ]]; then
  echo "==> Reusing cached MicroTeX library: $microtex_lib"
else
  build_qt_project "$native/third_party/microtex/microtex.pro" "$microtex_dir"
fi
if [[ "$run_tests" == 1 ]]; then
  core_conc=2
  (( jobs < 2 )) && core_conc=1
  core_make_jobs=$(( (jobs + core_conc - 1) / core_conc ))
  # Build the shared static libraries once concurrently (app-common is linked
  # by both app and test-app; test-lib-docview is linked by test-lib-app suites
  # too), then build the tiny 3-file app and test-app executables concurrently.
  build_qt_projects_parallel "$core_conc" "$core_make_jobs" \
    "$project/vellora_common.pro|$build_root/app-common|0" \
    "$project/tests/test_lib_docview.pro|$build_root/test-lib-docview|0" \
    "$project/tests/test_lib_app.pro|$build_root/test-lib-app|0"
  build_qt_projects_parallel "$core_conc" "$core_make_jobs" \
    "$project/vellora.pro|$build_root/app|0|VELLORA_APP_COMMON_LIB=1" \
    "$project/vellora.pro|$build_root/test-app|1|VELLORA_APP_COMMON_LIB=1"
else
  build_qt_project "$project/vellora.pro" "$build_root/app"
fi
if [[ "$macos" == 1 ]]; then exe="$build_root/app/Vellora.app/Contents/MacOS/Vellora"
else exe="$build_root/app/vellora"; fi
[[ -x "$exe" ]] || { echo "Missing built app: $exe" >&2; exit 1; }
fi

if [[ "$run_tests" == 1 ]]; then
  # project:output directory:executable, the same suites as build.ps1.
  # Slowest suites listed first (LPT scheduling) for parallel execution.
  suites=(
    "regressions:tests:vellora-regressions"
    "conflict_regressions:conflict-tests:vellora-conflict-regressions"
    "i18n_regressions:i18n-tests:vellora-i18n-regressions"
    "settings_regressions:settings-tests:vellora-settings-regressions"
    "wikilink_regressions:wikilink-tests:vellora-wikilink-regressions"
    "document_stats_regressions:document-stats-tests:vellora-document-stats-regressions"
    "code_copy_regressions:code-copy-tests:vellora-code-copy-regressions"
    "chrome_ui_regressions:chrome-ui-tests:vellora-chrome-ui-regressions"
    "ime_raw_regressions:ime-raw-tests:vellora-ime-raw-regressions"
    "file_tree_regressions:file-tree-tests:vellora-file-tree-regressions"
    "focused_ui_feedback:focused-ui-tests:vellora-focused-ui-feedback"
    "fidelity_regressions:fidelity-tests:vellora-fidelity-regressions"
    "theme_regressions:theme-tests:vellora-theme-regressions"
    "rename_regressions:rename-tests:vellora-rename-regressions"
    "tab_regressions:tab-tests:vellora-tab-regressions"
    "body_layout_regressions:body-layout-tests:vellora-body-layout-regressions"
    "accessibility_regressions:accessibility-tests:vellora-accessibility-regressions"
    "serialization_regressions:serialization-tests:vellora-serialization-regressions"
    "feedback_document_regressions:feedback-document-tests:vellora-feedback-document-regressions"
    "chrome_accessibility_regressions:chrome-accessibility-tests:vellora-chrome-accessibility-regressions"
    "parity_document_regressions:parity-document-tests:vellora-parity-document-regressions"
    "highlight_parity:highlight-parity-tests:vellora-highlight-parity"
  )
  # VELLORA_QT_SUITES="regressions theme_regressions" limits the run.
  selected="${VELLORA_QT_SUITES:-}"
  suite_build_entries=()
  active_suites=()
  for suite in "${suites[@]}"; do
    IFS=: read -r pro out _ <<<"$suite"
    [[ -z "$selected" || " $selected " == *" $pro "* ]] || continue
    suite_build_entries+=("$project/tests/$pro.pro|$build_root/$out|0")
    active_suites+=("$suite")
  done
  if [[ "$run_only" == 0 && ${#suite_build_entries[@]} -gt 0 ]]; then
    suite_conc="$jobs"
    (( suite_conc > 4 )) && suite_conc=4
    build_qt_projects_parallel "$suite_conc" 1 "${suite_build_entries[@]}"
  fi
  if [[ "$build_only" == 1 ]]; then
    echo "Built (build-only): $exe"
    exit 0
  fi
  failed=()
  export QT_QPA_PLATFORM="${QT_QPA_PLATFORM:-offscreen}"
  # macOS: /var/folders (the temp folder) is a symlink to /private/var, and the
  # core reports the resolved spelling; give the suites the resolved one too.
  if [[ "$macos" == 1 ]]; then
    TMPDIR="$(cd "${TMPDIR:-/tmp}" && pwd -P)/"
    export TMPDIR
  fi
  default_test_jobs=$(( jobs > 1 ? jobs - 1 : 1 ))
  test_jobs="${VELLORA_TEST_JOBS:-$default_test_jobs}"
  (( test_jobs > 3 )) && test_jobs=3
  (( test_jobs < 1 )) && test_jobs=1
  t_pids=() t_pros=() t_outs=() t_exits=()
  reap_tests() {
    local block="${1:-0}"
    while [[ ${#t_pids[@]} -gt 0 ]]; do
      local reaped=0 idx pid status exit_file
      local np=() npro=() nout=() nexit=()
      for (( idx=0; idx<${#t_pids[@]}; idx++ )); do
        pid="${t_pids[$idx]}"
        exit_file="${t_exits[$idx]}"
        if [[ -f "$exit_file" ]]; then
          wait "$pid" || true
          status="$(cat "$exit_file")"
          rm -f "$exit_file"
          if [[ -f "${t_outs[$idx]}/results.txt" ]]; then
            cat "${t_outs[$idx]}/results.txt"
          elif [[ -f "${t_outs[$idx]}/run.log" ]]; then
            cat "${t_outs[$idx]}/run.log"
          fi
          [[ "$status" == 0 ]] || failed+=("${t_pros[$idx]}: $status")
          reaped=1
        else
          np+=("$pid")
          npro+=("${t_pros[$idx]}")
          nout+=("${t_outs[$idx]}")
          nexit+=("$exit_file")
        fi
      done
      t_pids=("${np[@]+"${np[@]}"}")
      t_pros=("${npro[@]+"${npro[@]}"}")
      t_outs=("${nout[@]+"${nout[@]}"}")
      t_exits=("${nexit[@]+"${nexit[@]}"}")
      if [[ "$block" == 0 || "$reaped" == 1 || ${#t_pids[@]} -eq 0 ]]; then
        break
      fi
      sleep 0.1
    done
  }
  # Timing-sensitive suites (event-loop pause budget, sub-100ms animation frames,
  # async-index races) run serially after the parallel pool to avoid CPU contention flakes.
  parallel_suites=()
  serial_suites=()
  for suite in "${active_suites[@]+"${active_suites[@]}"}"; do
    IFS=: read -r pro _ _ <<<"$suite"
    if [[ "$pro" == "regressions" || "$pro" == "wikilink_regressions" || "$pro" == "parity_document_regressions" ]]; then
      serial_suites+=("$suite")
    else
      parallel_suites+=("$suite")
    fi
  done
  for suite in "${parallel_suites[@]+"${parallel_suites[@]}"}"; do
    IFS=: read -r pro out bin <<<"$suite"
    while [[ ${#t_pids[@]} -ge "$test_jobs" ]]; do
      reap_tests 1
    done
    output="$build_root/$out"
    exit_file="$output/.test.exit"
    rm -f "$exit_file" "$exit_file.tmp"
    (
      set +e
      "$output/$bin" -o "$output/results.xml,junitxml" -o "$output/results.txt,txt" >"$output/run.log" 2>&1
      rc=$?
      printf '%s\n' "$rc" >"$exit_file.tmp"
      mv -f "$exit_file.tmp" "$exit_file"
    ) &
    t_pids+=("$!")
    t_pros+=("$pro")
    t_outs+=("$output")
    t_exits+=("$exit_file")
  done
  while [[ ${#t_pids[@]} -gt 0 ]]; do
    reap_tests 1
  done
  for suite in "${serial_suites[@]+"${serial_suites[@]}"}"; do
    IFS=: read -r pro out bin <<<"$suite"
    output="$build_root/$out"
    set +e
    "$output/$bin" -o "$output/results.xml,junitxml" -o "$output/results.txt,txt"
    status=$?
    set -e
    [[ -f "$output/results.txt" ]] && cat "$output/results.txt"
    [[ "$status" == 0 ]] || failed+=("$pro: $status")
  done
  if [[ ${#failed[@]} -gt 0 ]]; then
    printf 'Qt regressions failed: %s\n' "${failed[*]}" >&2
    exit 1
  fi
fi
if [[ "$run_only" == 0 ]]; then echo "Built: $exe"; fi
