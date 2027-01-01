#!/bin/bash
#
# Journaled data verification with GPU-direct storage access.
#
# With "--gpudirect" the file data moves between the file and GPU memory without
# a host copy, so the journal's expected content is generated and checked in GPU
# memory too (in builds with the "gpuverify" feature, otherwise through a host
# copy). Per I/O engine (synchronous, then "--iodepth" above 1 through the batch
# interface of the GPU-direct file API): a journaled write, a read back, a
# random read/write mix that rewrites part of the blocks and thereby advances
# their generation, and another read. A read of the same files without a GPU has
# to verify as well, which shows that the content generated in GPU memory is
# exactly what the host generates. Finally a single modified byte has to be
# reported at its exact offset.
# Skips without a GPU build or a GPU, without the GPU-direct file API in the
# build or without direct IO on the test file system. The buffers are small, so
# that the GPU can be in use by other programs at the same time.

source "$(dirname "$(readlink -f "$0")")/../lib/testlib.sh" || exit 1
source "$ELBENCHO_TEST_LIB/gpu.sh" || exit 1
source "$ELBENCHO_TEST_LIB/journal.sh" || exit 1

NUM_THREADS=2
IO_DEPTH=4 # for the asynchronous round
FILE_SIZE=$((4 * 1024 * 1024))
BLOCK_SIZE=$((64 * 1024))

EXPECTED_FILES=2
EXPECTED_BLOCKS=$((EXPECTED_FILES * FILE_SIZE / BLOCK_SIZE))

# A single byte in the middle of the first file, inside an IO block and inside a
# journal block.
CORRUPT_OFFSET=$((2 * 1024 * 1024 + 4097))

require_gpu
require_build_feature "$GPUFILE_FEATURE"

test_init

DATA_DIR="$TEST_DIR/data"
mkdir -p "$DATA_DIR"

if ! fs_supports_directio "$DATA_DIR"; then
    tap_skip_all "the test file system does not support direct IO"
fi

tap_plan 16

# run_journaled TAG JOURNALDIR IODEPTH ARGS...
# One GPU-direct phase over the two files of the given round.
run_journaled()
{
    local tag="$1"
    local journaldir="$2"
    local iodepth="$3"
    shift 3

    run_elbencho "$tag" \
        --gpudirect --gpuids "$GPU_ID" --iodepth "$iodepth" \
        -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE \
        --journaldir "$journaldir" \
        "$@"
}

for iodepth in 1 $IO_DEPTH; do

    # Quoted, so that elbencho itself expands the number range in the brackets.
    BENCH_PATHS="$DATA_DIR/depth$iodepth-file[1-2]"
    JOURNAL_DIR="$TEST_DIR/journal$iodepth"
    OPSLOG="$TEST_DIR/read$iodepth.opslog"
    mkdir -p "$JOURNAL_DIR"

    if [ "$iodepth" = "1" ]; then
        READ_OP="$GPUFILE_READ_OP"
    else
        READ_OP="$GPUFILE_BATCH_READ_OP"
    fi

    run_journaled "write$iodepth" "$JOURNAL_DIR" $iodepth -w "$BENCH_PATHS"
    assert_ok $? "journaled write from GPU memory succeeds with IO depth $iodepth"

    run_journaled "read$iodepth" "$JOURNAL_DIR" $iodepth -r --opslog "$OPSLOG" "$BENCH_PATHS"
    assert_ok $? "journaled read into GPU memory verifies with IO depth $iodepth"
    assert_eq "$(opslog_count "$OPSLOG" "$READ_OP")" "$EXPECTED_BLOCKS" \
        "operations log shows $EXPECTED_BLOCKS completed $READ_OP calls"

    run_journaled "rwmix$iodepth" "$JOURNAL_DIR" $iodepth -w --rand --rwmixpct 50 "$BENCH_PATHS"
    assert_ok $? "journaled random read/write mix verifies with IO depth $iodepth"

    run_journaled "reread$iodepth" "$JOURNAL_DIR" $iodepth -r "$BENCH_PATHS"
    assert_ok $? "journaled read after the rewrites verifies with IO depth $iodepth"

    run_elbencho "hostread$iodepth" \
        -r -t $NUM_THREADS -s $FILE_SIZE -b $BLOCK_SIZE \
        --journaldir "$JOURNAL_DIR" \
        "$BENCH_PATHS"
    assert_ok $? "the same files verify in a read without a GPU (IO depth $iodepth round)"

    corrupt_file_byte "$DATA_DIR/depth$iodepth-file1" $CORRUPT_OFFSET

    run_journaled "corruptread$iodepth" "$JOURNAL_DIR" $iodepth -r "$BENCH_PATHS" > /dev/null 2>&1
    assert_nok $? "the corrupted byte is detected with IO depth $iodepth"
    assert_eq "$(grep -oP 'Journal data verification failed\. Offset: \K[0-9]+' "$ELB_OUT" | head -1)" \
        "$CORRUPT_OFFSET" \
        "the failure names exactly the offset of the corrupted byte with IO depth $iodepth"
done
