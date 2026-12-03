#!/bin/sh
# Resident kernel verifier corpus.
#
# Runnable from the repository root:
#   sh tests/resident_kernel/verifier/run-tests.sh
#
# Every stage runs, all failures are reported together, and the script exits
# non-zero if any stage fails. Build output goes to a scratch directory, never
# into the worktree.
#
# Compiling the kernel with three sanitizer configurations costs minutes on a
# loaded host, so instrumented binaries are cached under a key that hashes the
# exact kernel, public headers, corpus, probe files, compiler identity and flags.
# Any input change misses the cache and rebuilds. VERIFIER_NO_CACHE=1 forces a
# clean build of every stage.
set -u

here=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
workspace=$(CDPATH= cd -- "$here/../../.." && pwd)
cxx=${CXX:-g++}
include="$workspace/experiments/native_core/include"
kernel="$workspace/experiments/native_core/kernel/resident.cpp"
corpus="$here/resident_verifier_test.cpp"
ff=${PAL_NATIVE_FF_INCLUDE_DIR:-}
if [ -z "$ff" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_FF_INCLUDE_DIR is empty.' \
        'The kernel reduces on the pinned Flux Foundry uv_executor (eedb15cf...); point this' \
        'at that pinned tree. The corpus never substitutes another executor.' >&2
    exit 2
fi
jj=${PAL_NATIVE_JACQUARD_INCLUDE_DIR:-}
if [ -z "$jj" ]; then
    printf '%s\n' \
        'input blocker: PAL_NATIVE_JACQUARD_INCLUDE_DIR is empty.' \
        'The phase relation is rendered from the Jacquard DSL (d5296bb...); point this at' \
        'that pinned include tree. The corpus never substitutes a hand-written table.' >&2
    exit 2
fi
scratch=${VERIFIER_SCRATCH:-${TMPDIR:-/tmp}/pal_native_resident_verifier.$$}
cache_root=${VERIFIER_CACHE:-${TMPDIR:-/tmp}/pal_native_resident_verifier_cache}

mkdir -p "$scratch"
status=0
failed=''

use_cache=1
[ "${VERIFIER_NO_CACHE:-0}" = "1" ] && use_cache=0
command -v sha256sum >/dev/null 2>&1 || use_cache=0

record_failure() {
    printf 'FAILED: %s\n' "$1"
    failed="$failed $1"
    status=1
}

run_stage() {
    name=$1
    shift
    printf '== %s\n' "$name"
    if ! "$@"; then
        record_failure "$name"
    fi
}

cache_key() {
    {
        printf 'flags:%s\n' "$1"
        "$cxx" --version 2>/dev/null | head -1
        cat "$include/pal_native/resident.hpp" "$include/pal_native/effects.hpp" "$include/pal_native/owner_work.hpp" "$include/pal_native/control_work.hpp" "$include/pal_native/receipt_sink.hpp" \
            "$kernel" "$corpus" "$(dirname "$kernel")/resident_phase.inc" \
            "$(dirname "$kernel")/turn_program_phase.inc" "$(dirname "$kernel")/foreground.hpp" "$(dirname "$kernel")/foreground_phase.inc" "$(dirname "$kernel")/timer_transfer_phase.inc" "$(dirname "$kernel")/resident_phase.hpp" "$jj/jacquard/machine.hpp"
        # The executor headers are inputs too: a changed pin must miss the cache.
        for header in flux_foundry/executor/uv_executor.h executor/uv_executor.h \
            flux_foundry/utility/close_gate.h utility/close_gate.h; do
            [ -f "$ff/$header" ] && cat "$ff/$header"
        done
    } | sha256sum | cut -d' ' -f1
}

# build_cached <stage name> <flags> : leaves the binary at "$scratch/<stage name>"
build_cached() {
    name=$1
    flags=$2
    output="$scratch/$name"
    if [ "$use_cache" = 1 ]; then
        entry="$cache_root/$name-$(cache_key "$flags")"
        if [ -f "$entry" ]; then
            cp "$entry" "$output" && printf '   cached build: %s\n' "$name"
            return 0
        fi
    fi
    # shellcheck disable=SC2086
    "$cxx" -std=c++20 $flags -pthread -I "$include" -I "$ff" -I "$jj" \
        -I "$(dirname "$kernel")" "$kernel" "$corpus" \
        -luv -o "$output" || return 1
    if [ "$use_cache" = 1 ]; then
        mkdir -p "$cache_root"
        cp "$output" "$entry.tmp.$$" && mv "$entry.tmp.$$" "$entry"
    fi
    return 0
}

have_sanitizer() {
    probe="$scratch/probe.cpp"
    printf 'int main() { return 0; }\n' > "$probe"
    "$cxx" -std=c++20 "$1" "$probe" -o "$scratch/probe.bin" >/dev/null 2>&1
}

timeout_bin=''
if command -v timeout >/dev/null 2>&1; then
    timeout_bin='timeout 300'
fi

stage_run() {
    name=$1
    [ -x "$scratch/$name" ] || return 1
    # shellcheck disable=SC2086
    $timeout_bin "$scratch/$name"
}

# ---- stage 1: focused behavioral corpus, warning clean --------------------
behavioral_flags='-O2 -Wall -Wextra -Wpedantic -Werror'
run_stage 'warning-clean behavioral build' build_cached behavioral "$behavioral_flags"
if [ -x "$scratch/behavioral" ]; then
    run_stage 'behavioral corpus' stage_run behavioral
fi

# ---- stage 2: undefined-behaviour instrumented run -----------------------
# AddressSanitizer cannot initialise its shadow allocator in this sandbox (it
# fails identically for an empty program), so the memory-safety gap is reported
# and the strongest available substitute (UBSan, plus TSan below) is run.
asan_flags='-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer'
asan_usable() {
    have_sanitizer '-fsanitize=address,undefined' || return 1
    printf 'int main() { return 0; }\n' > "$scratch/asan_probe.cpp"
    "$cxx" -std=c++20 -fsanitize=address "$scratch/asan_probe.cpp" \
        -o "$scratch/asan_probe" >/dev/null 2>&1 || return 1
    "$scratch/asan_probe" >/dev/null 2>&1
}
if have_sanitizer '-fsanitize=address,undefined' && asan_usable; then
    run_stage 'asan+ubsan build' build_cached asan "$asan_flags"
    if [ -x "$scratch/asan" ]; then
        run_stage 'asan+ubsan corpus' env ASAN_OPTIONS=detect_leaks=1 \
            UBSAN_OPTIONS=print_stacktrace=1 "$scratch/asan"
    fi
else
    printf '== asan: shadow allocator unavailable in this environment (gap reported)\n'
fi

ubsan_flags='-g -O1 -fsanitize=undefined -fno-sanitize-recover=undefined'
if have_sanitizer '-fsanitize=undefined'; then
    run_stage 'ubsan build' build_cached ubsan "$ubsan_flags"
    if [ -x "$scratch/ubsan" ]; then
        run_stage 'ubsan corpus' env UBSAN_OPTIONS=print_stacktrace=1 \
            "$scratch/ubsan"
    fi
fi

# ---- stage 3: thread sanitizer, required for the concurrency risk ---------
tsan_flags='-g -O1 -fsanitize=thread'
if have_sanitizer '-fsanitize=thread'; then
    run_stage 'tsan build' build_cached tsan "$tsan_flags"
    if [ -x "$scratch/tsan" ]; then
        run_stage 'tsan corpus' env TSAN_OPTIONS=halt_on_error=0:second_deadlock_stack=1 \
            "$scratch/tsan"
    fi
else
    printf '== tsan: unavailable in this environment (gap reported)\n'
fi

# ---- stage 4: positive consumer compile probe ----------------------------
build_consumer() {
    "$cxx" -std=c++20 -Wall -Wextra -Wpedantic -Werror -I "$include" \
        -c "$here/compile_probe_consumer.cpp" -o "$scratch/consumer.o"
}
run_stage 'consumer compile probe' build_consumer

# ---- stage 5: rejected uses must not compile -----------------------------
reject_probe() {
    probe_file=$1
    label=$2
    output="$scratch/reject.log"
    if "$cxx" -std=c++20 -I "$include" -c "$probe_file" -o "$scratch/reject.o" > "$output" 2>&1; then
        printf 'rejected use compiled unexpectedly: %s\n' "$label"
        return 1
    fi
    if ! grep -q 'Resident' "$output"; then
        printf 'rejected use failed for an unrelated reason: %s\n' "$label"
        sed -n '1,20p' "$output"
        return 1
    fi
    printf 'rejected as required: %s\n' "$label"
}
run_stage 'reject copy construction' reject_probe "$here/compile_probe_rejects_copy.cpp" 'Resident copy'
run_stage 'reject detached construction' reject_probe "$here/compile_probe_rejects_default.cpp" 'Resident default'

printf '\n'
if [ "$status" -ne 0 ]; then
    printf 'resident kernel verifier: failed stages:%s\n' "$failed"
    exit 1
fi
printf 'resident kernel verifier: all stages passed\n'
exit 0
