#!/bin/bash
#
# File writes and reads through GPU memory, with data verification.
#
# Three rounds over shared files in file mode, each a write with "--verify" and a
# read back with the integrity check: first with the GPU buffers only
# ("--gpuids", elbencho copies between its host buffers and the GPU around each
# file I/O), then with GPU-direct storage access ("--gpudirect", the GPU-direct
# file API cuFile or hipFile moves the data between the file and the GPU memory
# without a host copy), and then again asynchronously ("--iodepth" above 1 goes
# through the batch interface of that API). The operations log of the read phase
# confirms which I/O call was used. Skips without a GPU build or a GPU; the two
# GPU-direct rounds skip without the file API in the build or without direct IO
# on the test file system.
# With GPU-direct storage access the data never passes host memory, so elbencho
# also generates and checks the "--verify" pattern in GPU memory (in builds with
# the "gpuverify" feature, otherwise through a host copy). A verification that
# never fails is worthless, so the last part modifies a single byte of a file
# and expects the GPU-direct read to report exactly that offset.
# The buffers are small (a few MiB per thread), so that the GPU can be in use
# by other programs at the same time.

source "$(dirname "$(readlink -f "$0")")/../lib/testlib.sh" || exit 1
source "$ELBENCHO_TEST_LIB/gpu.sh" || exit 1
source "$ELBENCHO_TEST_LIB/journal.sh" || exit 1 # for corrupt_file_byte

NUM_THREADS=2
IO_DEPTH=4 # for the asynchronous GPU-direct round
FILE_SIZE=$((4 * 1024 * 1024))
BLOCK_SIZE=$((1024 * 1024))

EXPECTED_FILES=2
EXPECTED_BYTES=$((EXPECTED_FILES * FILE_SIZE))
EXPECTED_BLOCKS=$((EXPECTED_BYTES / BLOCK_SIZE))

# A single byte in the second block of the first file.
CORRUPT_OFFSET=$((BLOCK_SIZE + 4097))

# Matches the message of postReadIntegrityCheckVerifyBuf().
FAILURE_RE='Data verification failed\. Offset: [0-9]+; Expected value: [0-9]+; Actual value: [0-9]+'

require_gpu

test_init
tap_plan 21

DATA_DIR="$TEST_DIR/data"

mkdir -p "$DATA_DIR"

# Quoted, so that elbencho itself expands the number range in the brackets.
BENCH_PATHS="$DATA_DIR/file[1-2]"

# gpu_roundtrip MODE READ_OP ARGS...
#
# Writes the files from GPU memory with the given extra arguments and reads them
# back into GPU memory with a data integrity check. The read phase has to use the
# given I/O call for every block.
gpu_roundtrip()
{
    local mode="$1"
    local read_op="$2"
    shift 2

    local opslog="$TEST_DIR/read-$mode.opslog"

    run_elbencho "write-$mode" \
        "$@" --gpuids "$GPU_ID" \
        -w \
        -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE \
        --verify 1 --blockvarpct 0 \
        "$BENCH_PATHS"
    assert_ok $? "$mode: write phase of $EXPECTED_FILES files from GPU memory succeeds"

    assert_eq "$(json_value "$ELB_JSON" WRITE last_done bytes)" "$EXPECTED_BYTES" \
        "$mode: write phase reports $EXPECTED_BYTES written bytes"

    run_elbencho "read-$mode" \
        "$@" --gpuids "$GPU_ID" \
        -r \
        -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE \
        --verify 1 \
        --opslog "$opslog" \
        "$BENCH_PATHS"
    assert_ok $? "$mode: read phase into GPU memory with data integrity check succeeds"

    assert_eq "$(json_value "$ELB_JSON" READ last_done bytes)" "$EXPECTED_BYTES" \
        "$mode: read phase reports $EXPECTED_BYTES read bytes"
    assert_eq "$(opslog_count "$opslog" "$read_op")" "$EXPECTED_BLOCKS" \
        "$mode: operations log shows $EXPECTED_BLOCKS completed $read_op calls"
}

################## GPU buffers with host copies ##################

gpu_roundtrip gpucopy pread

################## GPU-direct storage access ##################

if ! has_build_feature "$GPUFILE_FEATURE"; then
    gpudirect_skip="elbencho was built without \"$GPUFILE_FEATURE\" support"
elif ! fs_supports_directio "$DATA_DIR"; then
    gpudirect_skip="the test file system does not support direct IO"
fi

if [ -n "$gpudirect_skip" ]; then
    for i in 1 2 3 4 5; do
        tap_skip "gpudirect: $gpudirect_skip"
    done
    for i in 1 2 3 4 5; do
        tap_skip "gpudirect-async: $gpudirect_skip"
    done
    for i in 1 2 3 4 5 6; do
        tap_skip "gpudirect corruption: $gpudirect_skip"
    done
else
    gpu_roundtrip gpudirect "$GPUFILE_READ_OP" --gpudirect

    ################## Asynchronous GPU-direct storage access ##################

    gpu_roundtrip gpudirect-async "$GPUFILE_BATCH_READ_OP" --gpudirect --iodepth $IO_DEPTH

    ################## Corruption is detected in GPU memory ##################

    corrupt_file_byte "$DATA_DIR/file1" $CORRUPT_OFFSET

    for iodepth in 1 $IO_DEPTH; do
        run_elbencho "corruptread$iodepth" \
            --gpudirect --gpuids "$GPU_ID" --iodepth $iodepth \
            -r \
            -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE \
            --verify 1 \
            "$BENCH_PATHS" > /dev/null 2>&1
        assert_nok $? "the corrupted byte is detected with IO depth $iodepth"

        assert_match "$(cat "$ELB_OUT")" "$FAILURE_RE" \
            "the corruption is reported as a verification failure with IO depth $iodepth"
        assert_eq "$(grep -oP 'Data verification failed\. Offset: \K[0-9]+' "$ELB_OUT" | head -1)" \
            "$CORRUPT_OFFSET" \
            "the failure names exactly the offset of the corrupted byte with IO depth $iodepth"
    done
fi
