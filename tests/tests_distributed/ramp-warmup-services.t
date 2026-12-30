#!/bin/bash
#
# Warm-up period of a benchmark phase ("--ramp") in distributed mode.
#
# Each service times the warm-up of its own workers.

source "$(dirname "$(readlink -f "$0")")/../lib/testlib.sh" || exit 1

NUM_SERVICES=2
NUM_THREADS=2   # per service
FILE_SIZE=$((1024 * 1024))
BLOCK_SIZE=$((256 * 1024))

TIME_LIMIT=6
RAMP_SECS=3
MEASURED_SECS=$(( TIME_LIMIT - RAMP_SECS ))

# The phase end is only detected in the next wait cycle.
TIMING_SLACK_MS=2000

PORT1=""
PORT2=""
HOSTS=""
SERVICE_PIDS=""

# Start both services on two consecutive free ports, so that they can be given
# to the coordinator as a port range. Retries the whole sequence, because a port
# can be taken between the free port check and the actual bind.
start_services()
{
    local tries=0
    local pair
    local port
    local pid
    local allup

    while [ $tries -lt 5 ]; do
        tries=$((tries+1))

        pair=$(find_free_port_pair)
        if [ -z "$pair" ]; then
            return 1
        fi

        PORT1=${pair% *}
        PORT2=${pair#* }
        SERVICE_PIDS=""

        for port in "$PORT1" "$PORT2"; do
            "$ELBENCHO_TEST_BIN" --service --foreground --port "$port" \
                > "$TEST_DIR/service-$port.log" 2>&1 &

            pid=$!
            SERVICE_PIDS="$SERVICE_PIDS $pid"
            register_pid "$pid"

            trace_cmd "service start on port $port (attempt $tries)" \
                "$ELBENCHO_TEST_BIN" --service --foreground --port "$port"
            trace_add_log "$TEST_DIR/service-$port.log"
        done

        allup=1
        set -- $SERVICE_PIDS
        for port in "$PORT1" "$PORT2"; do
            if [ "$(wait_for_service "$1" "$TEST_DIR/service-$port.log" 10)" != "$port" ]; then
                allup=0
            fi
            shift
        done

        if [ $allup -eq 1 ]; then
            HOSTS="localhost:[$PORT1-$PORT2]"
            return 0
        fi

        tap_diag "Services did not come up on ports $PORT1 and $PORT2, retrying..."
        for pid in $SERVICE_PIDS; do
            kill -KILL "$pid" >/dev/null 2>&1
            wait "$pid" 2>/dev/null
        done
    done

    return 1
}

test_init
tap_plan 18

DATA_DIR="$TEST_DIR/data"
mkdir -p "$DATA_DIR"

################## Start both services ##################

start_services
if [ $? -ne 0 ]; then
    tap_bail "Unable to start two elbencho service instances on consecutive ports."
fi

tap_ok "both service instances are listening on ports $PORT1 and $PORT2"

################## Timed run with a warm-up period ##################

# The dirs are created in their own run, because the timed run below loops
# infinitely and would spend its whole time limit in the mkdirs phase.
run_elbencho prepare-dirs --hosts "$HOSTS" -d -t $NUM_THREADS -n 1 "$DATA_DIR"
assert_ok $? "creating the benchmark dirs through both services succeeds"

run_elbencho ramp \
    --hosts "$HOSTS" \
    -w -t $NUM_THREADS -n 1 -N 8 -s $FILE_SIZE -b $BLOCK_SIZE \
    --infloop --timelimit $TIME_LIMIT --ramp $RAMP_SECS --lathisto \
    "$DATA_DIR"
assert_ok $? "a ${RAMP_SECS}s warm-up period through both services succeeds"

RAMP_ELAPSED_MS="$(json_value "$ELB_JSON" WRITE last_done elapsed_time_ms)"
RAMP_BYTES="$(json_value "$ELB_JSON" WRITE last_done bytes)"
RAMP_IO_OPS="$(json_latency_histogram_sum "$ELB_JSON" WRITE IO)"

assert_ge "$RAMP_ELAPSED_MS" $(( MEASURED_SECS * 1000 - 1000 )) \
    "the services measure the remaining ${MEASURED_SECS}s of the time limit"
assert_le "$RAMP_ELAPSED_MS" $(( MEASURED_SECS * 1000 + TIMING_SLACK_MS )) \
    "the services do not measure the warm-up period"

assert_gt "$RAMP_BYTES" 0 \
    "the services still report the data of their measured window"

# Every I/O is one block, so this only matches if the services reset the
# histograms with the counters.
assert_eq "$(( RAMP_IO_OPS * BLOCK_SIZE ))" "$RAMP_BYTES" \
    "the latency histogram holds exactly the I/Os of the measured window"

################## Warm-up of a read/write mix ##################

RWMIX_PCT=50
RWMIX_PHASE="RWMIX$RWMIX_PCT"

run_elbencho rwmix-ramp \
    --hosts "$HOSTS" \
    -w -t $NUM_THREADS -n 1 -N 8 -s $FILE_SIZE -b $BLOCK_SIZE \
    --infloop --timelimit $TIME_LIMIT --ramp $RAMP_SECS --rwmixpct $RWMIX_PCT \
    "$DATA_DIR"
assert_ok $? "a read/write mix with a ${RAMP_SECS}s warm-up period through both services succeeds"

RWMIX_ELAPSED_MS="$(json_value "$ELB_JSON" "$RWMIX_PHASE" last_done elapsed_time_ms)"
RWMIX_WRITE_BYTES="$(json_value "$ELB_JSON" "$RWMIX_PHASE" last_done bytes)"
RWMIX_READ_BYTES="$(json_value_rwmix "$ELB_JSON" "$RWMIX_PHASE" last_done bytes)"
RWMIX_TOTAL_BYTES=$(( RWMIX_WRITE_BYTES + RWMIX_READ_BYTES ))

assert_le "$RWMIX_ELAPSED_MS" $(( MEASURED_SECS * 1000 + TIMING_SLACK_MS )) \
    "the services do not measure the warm-up period of the read/write mix"
assert_ge "$(( RWMIX_READ_BYTES * 100 ))" "$(( RWMIX_TOTAL_BYTES * (RWMIX_PCT - 15) ))" \
    "the read share of the measured window is about ${RWMIX_PCT}% (lower bound)"
assert_le "$(( RWMIX_READ_BYTES * 100 ))" "$(( RWMIX_TOTAL_BYTES * (RWMIX_PCT + 15) ))" \
    "the read share of the measured window is about ${RWMIX_PCT}% (upper bound)"

################## Workload shorter than the warm-up period ##################

run_elbencho quick-workload-ramp \
    --hosts "$HOSTS" \
    -w -t 1 -n 1 -N 1 -s $FILE_SIZE -b $BLOCK_SIZE --ramp 5 \
    "$DATA_DIR"
assert_nok $? "a workload that is through before the end of the warm-up period fails"
assert_match "$(cat "$ELB_OUT")" \
    'ERROR: A worker completed its workload before the end of the "--ramp" warm-up period' \
    "the failed run explains that its workload did not outlast the warm-up period"

# The tiny file of one thread is written during the warm-up, while the big file
# of another thread keeps it busy until the time limit.
UNEVEN_DIR="$TEST_DIR/uneven"
UNEVEN_TREEFILE="$TEST_DIR/uneven-tree.txt"
mkdir -p "$UNEVEN_DIR"

cat > "$UNEVEN_TREEFILE" <<TREEFILE_EOF
d sub
f $BLOCK_SIZE sub/tiny
f $(( 16 * 1024 * 1024 )) sub/big
TREEFILE_EOF

run_elbencho uneven-prepare-dirs --hosts "$HOSTS" -d -t $NUM_THREADS \
    --treefile "$UNEVEN_TREEFILE" "$UNEVEN_DIR"
assert_ok $? "creating the dirs of the uneven workload through both services succeeds"

run_elbencho uneven-workload-timelimit-ramp \
    --hosts "$HOSTS" \
    -w -t $NUM_THREADS -b $BLOCK_SIZE --treefile "$UNEVEN_TREEFILE" \
    --sharesize $(( 32 * 1024 * 1024 )) --limitwrite $(( 1024 * 1024 )) --timelimit 4 --ramp 2 \
    "$UNEVEN_DIR"
assert_nok $? "a thread that is through during the warm-up fails the phase despite the time limit"
assert_match "$(cat "$ELB_OUT")" \
    'ERROR: A worker completed its workload before the end of the "--ramp" warm-up period' \
    "the failed run explains that a thread was through during the warm-up"

################## Terminate the services ##################

run_elbencho quit --hosts "$HOSTS" --quit
assert_ok $? "\"--quit\" is accepted by the services"

if wait_for_port_gone 127.0.0.1 "$PORT1" 10 && wait_for_port_gone 127.0.0.1 "$PORT2" 10; then
    tap_ok "both services stopped listening after \"--quit\""
else
    tap_fail "both services stopped listening after \"--quit\""
fi
