#!/bin/bash
#
# Asynchronous IO in file mode via io_uring ("--iouring" with "--iodepth").
#
# The io_uring engine is the alternative to libaio for an "--iodepth" greater
# than 1. As in asyncio-filemode.t, the operations log proves which engine ran:
# io_uring logs its operations as uringwrite/uringread, so a run must show those
# and none of the libaio (aiowrite/aioread) or synchronous (pwrite/pread) names.
#
# Skips without liburing in the build and where the kernel disables io_uring for
# unprivileged users (sysctl kernel.io_uring_disabled), because elbencho then
# fails at the ring setup by design.

source "$(dirname "$(readlink -f "$0")")/../lib/testlib.sh" || exit 1

require_build_feature liburing

IO_URING_DISABLED="/proc/sys/kernel/io_uring_disabled"

if [ -r "$IO_URING_DISABLED" ] && [ "$(cat "$IO_URING_DISABLED")" != "0" ]; then
    tap_skip_all "io_uring is disabled on this host (kernel.io_uring_disabled)"
fi

NUM_THREADS=2
IO_DEPTH=4
FILE_SIZE=$((4 * 1024 * 1024))
BLOCK_SIZE=$((64 * 1024))

EXPECTED_FILES=2
EXPECTED_BYTES=$((EXPECTED_FILES * FILE_SIZE))
EXPECTED_BLOCKS=$((EXPECTED_BYTES / BLOCK_SIZE))

# Random IO case: 13 files of 1MiB in 4KiB blocks, spread over 4 threads. The
# number of blocks is a multiple of the thread count, so all of them are used.
RAND_THREADS=4
RAND_FILES=13
RAND_FILE_SIZE=$((1024 * 1024))
RAND_BLOCK_SIZE=$((4 * 1024))
RAND_BYTES=$((RAND_FILES * RAND_FILE_SIZE))

test_init
tap_plan 18

DATA_DIR="$TEST_DIR/data"
BENCH_PATHS="$DATA_DIR/file[1-2]"
RAND_PATHS="$DATA_DIR/testfile[1-$RAND_FILES]"

mkdir -p "$DATA_DIR"

################## Asynchronous write ##################

OPSLOG="$TEST_DIR/uringwrite.opslog"

run_elbencho uringwrite \
    -w \
    -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE --iodepth $IO_DEPTH --iouring \
    --verify 1 --blockvarpct 0 \
    --opslog "$OPSLOG" \
    "$BENCH_PATHS"
assert_ok $? "io_uring write phase with an io depth of $IO_DEPTH succeeds"

assert_eq "$(json_config "$ELB_JSON" WRITE io_depth)" "$IO_DEPTH" \
    "write phase result confirms the given io depth"
assert_eq "$(json_value "$ELB_JSON" WRITE last_done bytes)" "$EXPECTED_BYTES" \
    "write phase reports $EXPECTED_BYTES written bytes"
assert_eq "$(unique_file_sizes "$DATA_DIR")" "$FILE_SIZE" \
    "both files have a size of $FILE_SIZE bytes"

assert_eq "$(opslog_count "$OPSLOG" uringwrite)" "$EXPECTED_BLOCKS" \
    "the operations log has $EXPECTED_BLOCKS completed uringwrite operations"
assert_eq "$(( $(opslog_count "$OPSLOG" aiowrite) + $(opslog_count "$OPSLOG" pwrite) ))" "0" \
    "the operations log has no libaio or synchronous write operation"
assert_eq "$(opslog_error_count "$OPSLOG")" "0" \
    "no operation was logged as failed"

################## Asynchronous read ##################

OPSLOG="$TEST_DIR/uringread.opslog"

run_elbencho uringread \
    -r \
    -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE --iodepth $IO_DEPTH --iouring \
    --verify 1 --blockvarpct 0 \
    --opslog "$OPSLOG" \
    "$BENCH_PATHS"
assert_ok $? "io_uring read phase with data verification succeeds"

assert_eq "$(json_value "$ELB_JSON" READ last_done bytes)" "$EXPECTED_BYTES" \
    "read phase reports $EXPECTED_BYTES read bytes"
assert_eq "$(opslog_count "$OPSLOG" uringread)" "$EXPECTED_BLOCKS" \
    "the operations log has $EXPECTED_BLOCKS completed uringread operations"
assert_eq "$(( $(opslog_count "$OPSLOG" aioread) + $(opslog_count "$OPSLOG" pread) ))" "0" \
    "the operations log has no libaio or synchronous read operation"

################## Option checks ##################

run_elbencho depth1 \
    -w \
    -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE --iodepth 1 --iouring \
    "$BENCH_PATHS" > /dev/null 2>&1
assert_nok $? "io_uring with an io depth of 1 is rejected"
assert_match "$(cat "$ELB_OUT")" 'requires "--iodepth" greater than 1' \
    "the error names the io depth requirement"

################## Direct, random, asynchronous and preallocated ##################

if fs_supports_directio "$TEST_DIR"; then

    run_elbencho directrand \
        -w \
        -t $RAND_THREADS -s $RAND_FILE_SIZE -b $RAND_BLOCK_SIZE \
        --rand --direct --iodepth 2 --iouring --preallocfile \
        "$RAND_PATHS"
    assert_ok $? "random direct IO write via io_uring with an io depth of 2 succeeds"

    assert_eq "$(json_config "$ELB_JSON" WRITE direct_io)" "true" \
        "write phase result confirms direct IO"
    assert_eq "$(json_config "$ELB_JSON" WRITE random_offsets)" "true" \
        "write phase result confirms random offsets"
    assert_eq "$(json_config "$ELB_JSON" WRITE io_depth)" "2" \
        "write phase result confirms the io depth of 2"
    assert_eq "$(json_value "$ELB_JSON" WRITE last_done bytes)" "$RAND_BYTES" \
        "write phase reports $RAND_BYTES written bytes"

else
    tap_skip "random direct IO write via io_uring with an io depth of 2 succeeds"
    tap_skip "write phase result confirms direct IO"
    tap_skip "write phase result confirms random offsets"
    tap_skip "write phase result confirms the io depth of 2"
    tap_skip "write phase reports the expected number of written bytes"
fi
