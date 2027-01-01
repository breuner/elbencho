#!/bin/bash
#
# Warm-up period of a benchmark phase ("--ramp").
#
# The warm-up time is part of the phase time, so the assertions compare the
# measured window against an otherwise identical reference run.

source "$(dirname "$(readlink -f "$0")")/../lib/testlib.sh" || exit 1

NUM_THREADS=2
NUM_FILES=8
FILE_SIZE=$((1024 * 1024))
BLOCK_SIZE=$((256 * 1024))

TIME_LIMIT=6
RAMP_SECS=3
MEASURED_SECS=$(( TIME_LIMIT - RAMP_SECS ))

# The phase end is only detected in the next live stats interval or wait cycle.
TIMING_SLACK_MS=2000

LIVE_INTERVAL_MS=500

test_init
tap_plan 34

DATA_DIR="$TEST_DIR/data"
mkdir -p "$DATA_DIR"

REF_LIVECSV="$TEST_DIR/reference-live.csv"
RAMP_LIVECSV="$TEST_DIR/ramp-live.csv"

################## Argument guards ##################

run_elbencho ramp-equals-timelimit \
    -w -t 1 -N 1 -s $FILE_SIZE --timelimit $TIME_LIMIT --ramp $TIME_LIMIT "$DATA_DIR"
assert_nok $? "a warm-up time that is not shorter than the time limit is rejected"

run_elbencho ramp-above-timelimit \
    -w -t 1 -N 1 -s $FILE_SIZE --timelimit $TIME_LIMIT --ramp $(( TIME_LIMIT + 1 )) "$DATA_DIR"
assert_nok $? "a warm-up time above the time limit is rejected"
assert_match "$(cat "$ELB_OUT")" '"--ramp" has to be smaller than "--timelimit"' \
    "the rejected run explains that the warm-up time exceeds the time limit"

for INVALID_RAMP in -1 99999999999; do
    run_elbencho "ramp-invalid-$INVALID_RAMP" \
        -w -t 1 -s $FILE_SIZE -b $BLOCK_SIZE --ramp "$INVALID_RAMP" "$TEST_DIR/invalidramp"
    assert_nok $? "an invalid warm-up time of $INVALID_RAMP is rejected"
    assert_match "$(cat "$ELB_OUT")" '"--ramp" may not be negative or larger than' \
        "the rejected run explains that $INVALID_RAMP is no valid warm-up time"
done

################## Dataset for the timed runs ##################

# The dirs are created in their own run, because the timed runs below loop
# infinitely and would spend their whole time limit in the mkdirs phase.
run_elbencho prepare-dirs -d -t $NUM_THREADS -n 1 "$DATA_DIR"
assert_ok $? "creating the benchmark dirs succeeds"

################## Reference run without a warm-up period ##################

run_elbencho reference \
    -w -t $NUM_THREADS -n 1 -N $NUM_FILES -s $FILE_SIZE -b $BLOCK_SIZE \
    --infloop --timelimit $TIME_LIMIT \
    --liveint $LIVE_INTERVAL_MS --livecsv "$REF_LIVECSV" \
    "$DATA_DIR"
assert_ok $? "the reference run without a warm-up period succeeds"

REF_ELAPSED_MS="$(json_value "$ELB_JSON" WRITE last_done elapsed_time_ms)"

assert_ge "$REF_ELAPSED_MS" $(( TIME_LIMIT * 1000 )) \
    "the reference run measures the full time limit of ${TIME_LIMIT}s"

REF_LIVECSV_MAX_MS="$(livecsv_max_runtime_ms "$REF_LIVECSV")"

assert_ge "$REF_LIVECSV_MAX_MS" $(( (TIME_LIMIT - 1) * 1000 )) \
    "the live csv of the reference run covers the whole phase"

################## Same run with a warm-up period ##################

run_elbencho ramp \
    -w -t $NUM_THREADS -n 1 -N $NUM_FILES -s $FILE_SIZE -b $BLOCK_SIZE \
    --infloop --timelimit $TIME_LIMIT --ramp $RAMP_SECS \
    --liveint $LIVE_INTERVAL_MS --livecsv "$RAMP_LIVECSV" --lathisto \
    "$DATA_DIR"
assert_ok $? "the same run with a ${RAMP_SECS}s warm-up period succeeds"

RAMP_ELAPSED_MS="$(json_value "$ELB_JSON" WRITE last_done elapsed_time_ms)"
RAMP_BYTES="$(json_value "$ELB_JSON" WRITE last_done bytes)"
RAMP_IO_OPS="$(json_latency_histogram_sum "$ELB_JSON" WRITE IO)"

assert_ge "$RAMP_ELAPSED_MS" $(( MEASURED_SECS * 1000 - 1000 )) \
    "the warm-up run measures the remaining ${MEASURED_SECS}s of its time limit"
assert_le "$RAMP_ELAPSED_MS" $(( REF_ELAPSED_MS - RAMP_SECS * 1000 + TIMING_SLACK_MS )) \
    "the warm-up run measures about ${RAMP_SECS}s less than the reference run"

assert_gt "$RAMP_BYTES" 0 \
    "the warm-up run still reports the data of its measured window"

# Every I/O is one block, so this only matches if the histogram was reset with
# the counters.
assert_eq "$(( RAMP_IO_OPS * BLOCK_SIZE ))" "$RAMP_BYTES" \
    "the latency histogram holds exactly the I/Os of the measured window"

RAMP_LIVECSV_MIN_MS="$(livecsv_min_runtime_ms "$RAMP_LIVECSV")"
RAMP_LIVECSV_MAX_MS="$(livecsv_max_runtime_ms "$RAMP_LIVECSV")"

assert_eq "$(livecsv_bad_rows "$RAMP_LIVECSV")" 0 \
    "the live csv of the warm-up run is well formed"
# The runtime column stays relative to the phase start, but intervals that still
# hold warm-up data are not written, so the first row ends after the warm-up.
assert_ge "$RAMP_LIVECSV_MIN_MS" $(( RAMP_SECS * 1000 )) \
    "the live csv of the warm-up run holds no interval of the warm-up period"
assert_ge "$RAMP_LIVECSV_MAX_MS" $(( (TIME_LIMIT - 1) * 1000 )) \
    "the live csv of the warm-up run still ends at the end of the phase"

################## Warm-up of a read/write mix ##################

RWMIX_PCT=50
RWMIX_PHASE="RWMIX$RWMIX_PCT"

run_elbencho rwmix-ramp \
    -w -t $NUM_THREADS -n 1 -N $NUM_FILES -s $FILE_SIZE -b $BLOCK_SIZE \
    --infloop --timelimit $TIME_LIMIT --ramp $RAMP_SECS --rwmixpct $RWMIX_PCT \
    "$DATA_DIR"
assert_ok $? "a read/write mix with a ${RAMP_SECS}s warm-up period succeeds"

RWMIX_ELAPSED_MS="$(json_value "$ELB_JSON" "$RWMIX_PHASE" last_done elapsed_time_ms)"
RWMIX_WRITE_BYTES="$(json_value "$ELB_JSON" "$RWMIX_PHASE" last_done bytes)"
RWMIX_READ_BYTES="$(json_value_rwmix "$ELB_JSON" "$RWMIX_PHASE" last_done bytes)"
RWMIX_TOTAL_BYTES=$(( RWMIX_WRITE_BYTES + RWMIX_READ_BYTES ))

assert_le "$RWMIX_ELAPSED_MS" $(( MEASURED_SECS * 1000 + TIMING_SLACK_MS )) \
    "the read/write mix does not measure the warm-up period"
assert_ge "$(( RWMIX_READ_BYTES * 100 ))" "$(( RWMIX_TOTAL_BYTES * (RWMIX_PCT - 15) ))" \
    "the read share of the measured window is about ${RWMIX_PCT}% (lower bound)"
assert_le "$(( RWMIX_READ_BYTES * 100 ))" "$(( RWMIX_TOTAL_BYTES * (RWMIX_PCT + 15) ))" \
    "the read share of the measured window is about ${RWMIX_PCT}% (upper bound)"

############## Warm-up of a count-based workload without a time limit ##########
#
# The write throttle makes the duration predictable and longer than the warm-up.

THROTTLED_FILES=4
THROTTLED_FILE_SIZE=$((1024 * 1024))
THROTTLED_RATE=$((1024 * 1024))
THROTTLED_RAMP=2
THROTTLED_SLACK_MS=1000 # (throttled, so no phase end detection lag involved)

THROTTLED_DIR="$TEST_DIR/throttled"
mkdir -p "$THROTTLED_DIR"

run_elbencho throttled-prepare-dirs -d -t $NUM_THREADS -n 1 "$THROTTLED_DIR"
assert_ok $? "creating the dirs of the throttled workload succeeds"

run_elbencho throttled-reference \
    -w -t $NUM_THREADS -n 1 -N $THROTTLED_FILES -s $THROTTLED_FILE_SIZE -b $BLOCK_SIZE \
    --limitwrite $THROTTLED_RATE \
    "$THROTTLED_DIR"
assert_ok $? "the throttled reference run without a warm-up period succeeds"

THROTTLED_REF_ELAPSED_MS="$(json_value "$ELB_JSON" WRITE last_done elapsed_time_ms)"

run_elbencho throttled-ramp \
    -w -t $NUM_THREADS -n 1 -N $THROTTLED_FILES -s $THROTTLED_FILE_SIZE -b $BLOCK_SIZE \
    --limitwrite $THROTTLED_RATE --ramp $THROTTLED_RAMP \
    "$THROTTLED_DIR"
assert_ok $? "--ramp without --timelimit works for a count-based workload"

THROTTLED_RAMP_ELAPSED_MS="$(json_value "$ELB_JSON" WRITE last_done elapsed_time_ms)"
THROTTLED_RAMP_BYTES="$(json_value "$ELB_JSON" WRITE last_done bytes)"

assert_gt "$THROTTLED_RAMP_BYTES" 0 \
    "the count-based warm-up run reports the data of its measured window"
assert_le "$THROTTLED_RAMP_ELAPSED_MS" \
    $(( THROTTLED_REF_ELAPSED_MS - THROTTLED_RAMP * 1000 + THROTTLED_SLACK_MS )) \
    "the count-based warm-up run measures about ${THROTTLED_RAMP}s less than its reference run"

################## Workload shorter than the warm-up period ##################

QUICK_FILE="$TEST_DIR/quickfile"
QUICK_RAMP=5

run_elbencho quick-workload-ramp \
    -w -t 1 -s $FILE_SIZE -b $BLOCK_SIZE --ramp $QUICK_RAMP "$QUICK_FILE"
assert_nok $? "a workload that is through before the end of the warm-up period fails"
assert_match "$(cat "$ELB_OUT")" \
    'ERROR: A worker completed its workload before the end of the "--ramp" warm-up period' \
    "the failed run explains that its workload did not outlast the warm-up period"

# The tiny file of one thread is written during the warm-up, while the big file
# of the other thread keeps it busy until the time limit.
UNEVEN_DIR="$TEST_DIR/uneven"
UNEVEN_TREEFILE="$TEST_DIR/uneven-tree.txt"
mkdir -p "$UNEVEN_DIR"

cat > "$UNEVEN_TREEFILE" <<TREEFILE_EOF
d sub
f $BLOCK_SIZE sub/tiny
f $(( 16 * 1024 * 1024 )) sub/big
TREEFILE_EOF

run_elbencho uneven-prepare-dirs -d -t 2 --treefile "$UNEVEN_TREEFILE" "$UNEVEN_DIR"
assert_ok $? "creating the dirs of the uneven workload succeeds"

run_elbencho uneven-workload-timelimit-ramp \
    -w -t 2 -b $BLOCK_SIZE --treefile "$UNEVEN_TREEFILE" --sharesize $(( 32 * 1024 * 1024 )) \
    --limitwrite $THROTTLED_RATE --timelimit 4 --ramp 2 \
    "$UNEVEN_DIR"
assert_nok $? "a thread that is through during the warm-up fails the phase despite the time limit"
assert_match "$(cat "$ELB_OUT")" \
    'ERROR: A worker completed its workload before the end of the "--ramp" warm-up period' \
    "the failed run explains that a thread was through during the warm-up"

ALL_PHASES_DIR="$TEST_DIR/allphases"
mkdir -p "$ALL_PHASES_DIR"

run_elbencho all-phases-ramp \
    -d -w -r -D -F -t $NUM_THREADS -n 1 -N $THROTTLED_FILES \
    -s $THROTTLED_FILE_SIZE -b $BLOCK_SIZE \
    --limitwrite $THROTTLED_RATE --limitread $THROTTLED_RATE --ramp $THROTTLED_RAMP \
    "$ALL_PHASES_DIR"
assert_ok $? "the short preparation and cleanup phases of a full run have no warm-up period"
