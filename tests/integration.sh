#!/bin/sh
# Usage: tests/integration.sh <build dir> <part>
# Runs one part, which is a test_ function below. Each part has its own Hutch,
# worker and Thump in private namespaces, so parts can run at the same time and
# nothing reaches the real network. Needs unprivileged user namespaces, iproute2
# and Python 3.
set -u
if [ -z "${WARREN_TEST_NS:-}" ]; then
  build=$(realpath "$1")
  cd "$(dirname "$0")" || exit 1
  WARREN_TEST_NS=1 exec unshare -rnm --pid --fork --kill-child --mount-proc \
    sh integration.sh "$build" "$2"
fi

build=$1
part=$2
grep -q "^test_$part()" integration.sh || { echo "no part named $part"; exit 2; }
dir=$(mktemp -d)
logs=$dir/logs
failed=0
trap 'rm -rf "$dir"' EXIT

# The MTU of a real link. Loopback's 64 KiB hides partial sends.
ip link set lo up mtu 1500
# A route for the wake broadcast, which goes nowhere.
ip link add dummy0 type dummy
ip addr add 192.0.2.1/24 dev dummy0
ip link set dummy0 up
ip route add default dev dummy0

# The worker must never suspend the machine running the tests.
mkdir "$dir/bin"
printf '#!/bin/sh\necho "$*" >>%s/systemctl\nexit 1\n' "$dir" >"$dir/bin/systemctl"
printf '#!/bin/sh\necho "[]"\n' >"$dir/bin/loginctl"
# Prints the memory in $dir/gpu, and fails without that file.
printf '#!/bin/sh\nexec cat %s/gpu\n' "$dir" >"$dir/bin/nvidia-smi"
printf '#!/bin/sh\necho "$*" >>%s/notified\n' "$dir" >"$dir/bin/notify"
chmod +x "$dir/bin/"*
export PATH="$dir/bin:$PATH" HUTCH_ADDR=127.0.0.1 HUTCH_TOKEN=test

export HUTCH_NOTIFY="$dir/bin/notify" HUTCH_LISTEN_ADDR=127.0.0.1 HUTCH_WAKE_RETRY=1 HUTCH_WAKE_TIMEOUT=4
unset HUTCH_CLIENT_TIMEOUT HUTCH_WORKER_TIMEOUT HUTCH_LEASE_SECONDS
unset HUTCH_IDLE_TIMEOUT HUTCH_MAX_RETRIES
: >"$dir/scripts"

start_hutch() {
  WOL_ADDR=00:00:00:00:00:00 SCRIPTS_FILE=$dir/scripts STATE_DIRECTORY=$dir \
    "$build/hutch/hutch" >>"$dir/hutch.log" 2>&1 &
  hutch=$!
  wait_for 5 thump ping
}

start_worker() {
  "$build/worker/warren-worker" >>"$dir/worker.log" 2>&1 &
  worker=$!
  wait_for 10 awake
}

# stop <pid> [signal]
stop() {
  kill "-${2:-TERM}" "$1"
  wait "$1" 2>/dev/null
}

thump() { "$build/thump/thump" "$@"; }
awake() { thump status | grep -q '^Workstation: awake'; }
state() { thump status "$1" | awk '/^State/ { print $2 }'; }
exit_code() { thump status "$1" | awk '/^Exit/ { print $2 }'; }
is() { [ "$(state "$1")" = "$2" ]; }
reason() { thump status "$1" | sed -n 's/^Reason *//p'; }
ended() { case $(state "$1") in done | failed | cancelled) ;; *) false ;; esac; }
woken_since() { [ "$(grep -c 'Wake requested' "$dir/hutch.log")" -gt "$1" ]; }
asked_since() { [ "$(grep -c 'Asked the worker to suspend' "$dir/hutch.log")" -gt "$1" ]; }
resent() { [ "$(grep -c 'Wake packets sent' "$dir/hutch.log")" -ge 2 ]; }
has_output() { [ -n "$(thump logs "$1")" ]; }
sum() { cksum | tr '\n' ' '; }
sql() { python3 -c 'import sqlite3, sys
with sqlite3.connect(sys.argv[1]) as db:
  for row in db.execute(sys.argv[2]): print(*row)' "$dir/hutch.db" "$1"; }

json() { python3 -c "import json, sys; j = json.load(sys.stdin); print($1)"; }

# wait_for <seconds> <command...>
wait_for() {
  tries=$(($1 * 5))
  shift
  while ! "$@" >/dev/null 2>&1; do
    tries=$((tries - 1))
    if [ $tries -le 0 ]; then
      echo "timed out waiting for: $*"
      return 1
    fi
    sleep 0.2
  done
}

# run <command...>: runs a job to its end and sets id.
run() {
  id=$(thump submit -- "$@")
  wait_for 60 ended "$id"
}

# check <name> <got> <want>
check() {
  if [ "$2" = "$3" ]; then
    echo "ok    $1"
  else
    echo "FAIL  $1: got '$2', want '$3'"
    failed=$((failed + 1))
  fi
}

test_waking() {
  check "only listen on loopback" "$(HUTCH_ADDR=192.0.2.1 thump ping 2>/dev/null; echo $?)" "1"

  thump wake >"$dir/out" 2>&1 &
  waiter=$!
  wait_for 3 resent
  check "wake sends its packets again" $? 0
  wait $waiter
  check "wake expires without a worker" "$(cat "$dir/out")" "Hutch: worker did not register within 4 s"
  check "wake --timeout" "$(thump wake --timeout 1 2>&1)" "Hutch: worker did not register within 1 s"
  check "a failed wake says the hold stays" "$(thump wake --hold --timeout 1 2>&1)" "Hutch: worker did not register within 1 s, still held until thump sleep"
  thump sleep >/dev/null
  check "wake --no-wait" "$(thump wake --no-wait)" "Wake packet sent"
  wakes=$(grep -c 'Wake requested' "$dir/hutch.log")
  thump wake >"$dir/out" 2>&1 &
  waiter=$!
  wait_for 2 woken_since "$wakes"
  start_worker
  wait $waiter
  check "wake waits for the worker" "$? $(cat "$dir/out")" "0 Worker is awake"
}

test_output() {
  start_worker
  run sh -c 'echo out; echo err >&2; exit 3'
  check "stdout and stderr" "$(thump logs "$id" | tr '\n' ' ')$(state "$id")" "out err failed"
  wait_for 2 grep -qF "$id failed exit code 3 sh -c echo out; echo err >&2; exit 3" "$dir/notified"
  check "a failed job notifies" $? 0
  check "notify programs are reaped" "$(ps -o stat= --ppid $hutch | grep -c Z)" 0
  run no-such-program
  check "a failed exec is in the log" "$(thump logs "$id")" "no-such-program: No such file or directory"
  run sh -c 'seq 200000'
  check "a burst just before exit" "$(thump logs "$id" | sum)" "$(seq 200000 | sum)"
  run sh -c 'sleep 100 & echo parent'
  check "a background process doesn't hold the job" "$(thump logs "$id") $(state "$id")" "parent done"
  run sh -c 'seq 3000000'
  thump logs "$id" >"$dir/out" 2>"$dir/err"
  size=$(wc -c <"$dir/out")
  check "a long log keeps its end" "$(sum <"$dir/out")" "$(seq 3000000 | tail -c "$size" | sum)"
  check "a long log says what is missing" "$(cat "$dir/err")" "[$((22888896 - size)) bytes not kept]"
  id=$(thump submit -- sh -c 'for i in 1 2 3; do echo $i; sleep 1; done')
  check "logs -f ends with the job" "$(thump logs "$id" -f | tr '\n' ' ')" "1 2 3 "

  id=$(thump submit -- sh -c 'sleep 1; exit 3')
  check "wait exits with the job's exit code" "$(thump wait "$id" 2>&1; echo $?)" "$(printf 'Job %s failed\n3' "$id")"

  run printf %s "$(printf '"\\\n\377\303\251')"
  check "status --json escapes arguments" "$(thump status --json "$id" | json 'j["state"], j["exit_code"], ascii(j["args"][2])')" \
    "done 0 '\"\\\\\\n\\ufffd\\xe9'"
  check "status --json lists jobs" "$(thump status --json | json 'j["awake"], j["held_since"], j["jobs"][0]["id"]')" "True None $id"
}

test_stopping() {
  start_worker
  id=$(thump submit --timeout 1 -- sh -c 'trap "" TERM; echo started; sleep 100')
  wait_for 20 ended "$id"
  check "a job past its limit is killed" "$(thump logs "$id") $(state "$id") $(exit_code "$id")" "started failed 124"
  check "and says why" "$(reason "$id")" "reached its time limit of 1 s"
  id=$(thump submit --timeout 100 -- sh -c 'exit 124')
  wait_for 10 ended "$id"
  check "a job within its limit keeps its exit code" "$(exit_code "$id") $(reason "$id")" "124 -"

  # The first process exits on SIGTERM, but the one it started ignores it.
  id=$(thump submit -- sh -c 'sh -c "trap \"\" TERM; echo started; sleep 1234"; true')
  wait_for 10 has_output "$id"
  thump cancel "$id"
  wait_for 15 grep -q "Job $id exited with code 143" "$dir/hutch.log"
  check "cancel leaves nothing running" "$? $(pgrep -cfx 'sleep 1234')" "0 0"

  id=$(thump submit -- sh -c 'echo started; sleep 100')
  wait_for 10 has_output "$id"
  thump cancel "$id"
  wait_for 10 grep -q "Job $id exited with code 143" "$dir/hutch.log"
  check "cancel stops the job" "$? $(state "$id")" "0 cancelled"
  check "a cancelled job doesn't notify" "$(grep -c "^$id " "$dir/notified")" 0
  check "wait fails for a cancelled job" "$(thump wait "$id" 2>&1; echo $?)" "$(printf 'Job %s cancelled\n1' "$id")"
}

test_gpu() {
  start_worker
  echo '6000, 12288' >"$dir/gpu"
  id=$(thump submit --gpu -- echo trained)
  wait_for 10 grep -q "The GPU is in use, requeued job $id" "$dir/hutch.log"
  other=$(thump submit -- echo other)
  wait_for 10 ended "$other"
  check "other jobs pass one waiting for the GPU" "$(state "$other") $(state "$id")" "done queued"
  check "status says a job waits for the GPU" "$(reason "$id")" "waiting for the GPU"
  check "sleep is refused while a job waits" "$(thump sleep 2>&1)" "Hutch: a job is waiting for the GPU"
  echo '11880, 12288' >"$dir/gpu"
  wait_for 45 ended "$id"
  check "the job runs once the GPU is free" "$(thump logs "$id") $(state "$id")" "trained done"
}

test_gpu_check() {
  start_worker
  id=$(thump submit --gpu -- true)
  wait_for 10 ended "$id"
  check "a failed GPU check fails the job" "$(state "$id") $(reason "$id")" "failed could not check the GPU"
  mkfifo "$dir/gpu"
  id=$(thump submit --gpu -- true)
  wait_for 13 ended "$id"
  check "a hung GPU check doesn't lose the worker" "$(state "$id") $(grep -c 'Worker disconnected' "$dir/hutch.log")" "failed 0"
  rm "$dir/gpu"
}

test_protocol() {
  start_worker
  run echo $(head -c 900000 /dev/zero | tr '\0' a | fold -w 100000)
  status=$(printf %016x "$id")
  check "a reader that starts late" "$(python3 client.py 11 "$status" 2 | cut -c 1-3)" "0 9"
  check "a reader slower than the timeout" "$(python3 client.py 11 "$status" 0 100000 | cut -c 1-3)" "0 9"
  check "a job too big to assign is refused" "$(thump submit -- true $(head -c 1048400 /dev/zero | tr '\0' a | fold -w 100000) 2>&1)" "Hutch: job is larger than 1048448 bytes"

  # The largest job, whose Status reply must still fit in a frame.
  id=$(thump submit --timeout 1 -- sh -c 'sleep 100' $(head -c 1048370 /dev/zero | tr '\0' a | fold -w 100000))
  wait_for 10 ended "$id"
  check "the largest job has a status" "$(reason "$id")" "reached its time limit of 1 s"

  # Messages from a newer release
  check "an unknown message type gets an answer" "$(python3 client.py 200 '' | cut -c 1)" "1"
  check "an unknown request field is refused" "$(python3 client.py 11 "${status}ff" | cut -c 1)" "1"
}

test_hutch_failures() {
  start_worker
  slow='i=0; while [ $i -lt 200 ]; do seq $((i * 200)) $((i * 200 + 199)); sleep 0.02; i=$((i + 1)); done'
  id=$(thump submit -- sh -c "$slow")
  queued=$(thump submit -- echo queued)
  wait_for 10 has_output "$id"
  stop $hutch KILL
  sleep 1
  start_hutch
  wait_for 60 ended "$queued"
  check "Hutch killed during a job" "$(thump logs "$id" | sum)$(state "$id")" "$(seq 0 39999 | sum)done"
  check "the queue survives a Hutch restart" "$(thump logs "$queued")" "queued"
  id=$(thump submit -- sh -c 'sleep 2; seq 100000; exit 4')
  wait_for 10 is "$id" running
  stop $hutch
  sleep 4
  start_hutch
  wait_for 30 ended "$id"
  check "a job ends while Hutch is down" "$(thump logs "$id" | sum)$(thump status "$id" | awk '/^Exit/ { print $2 }')" "$(seq 100000 | sum)4"
  id=$(thump submit -- sh -c 'seq 1000000; sleep 1; seq 1000000')
  kill -STOP $hutch
  sleep 16
  kill -CONT $hutch
  wait_for 60 ended "$id"
  check "Hutch freezes during a job" "$(thump logs "$id" | sum)$(state "$id")" "$( (seq 1000000; seq 1000000) | sum)done"
}

test_worker_failures() {
  start_worker
  id=$(thump submit -- sh -c 'echo run; sleep 100')
  for attempt in 1 2 3; do
    wait_for 10 has_output "$id"
    check "attempt $attempt starts a fresh log" "$(thump logs "$id") $(state "$id")" "run running"
    stop $worker KILL
    start_worker
  done
  check "a job lost three times fails" "$(state "$id") $(reason "$id")" "failed lost its worker 3 times"
  check "and notifies once" "$(cat "$dir/notified")" "$id failed lost its worker 3 times sh -c echo run; sleep 100"

  id=$(thump submit --no-retry -- sh -c 'echo run; sleep 100')
  wait_for 10 has_output "$id"
  stop $worker KILL
  start_worker
  check "a lost job with --no-retry fails" "$(state "$id") $(reason "$id")" "failed lost its worker 1 time"
}

test_storage() {
  start_worker
  mkdir -p "$logs"
  mount -t tmpfs -o size=1m none "$logs"
  run sh -c 'seq 500000'
  check "a full disk doesn't stop the job" "$(state "$id") $(find "$logs" -type f -empty | wc -l)" "done 0"
  umount "$logs"
  run echo old
  old=$id
  run echo new
  sql "UPDATE jobs SET FinishedAt = strftime('%s', 'now') - 604860 WHERE ID = $old"
  touch "$logs/lost+found"
  stop $hutch
  start_hutch
  wait_for 10 grep -q "Deleted the old log of job $old" "$dir/hutch.log"
  check "logs go after a week" "$(thump logs "$old")$(thump logs "$id")" "new"

  wait_for 10 awake
  check "sleep" "$(thump sleep)" "Workstation is suspending"
  wait_for 10 grep -qx suspend "$dir/systemctl"
  check "the worker asks systemd to suspend" $? 0
  wait_for 10 awake
  check "the worker registers again afterwards" $? 0
}

test_history() {
  start_worker
  run sleep 2
  stop $worker
  wait_for 5 grep -q 'Worker disconnected' "$dir/hutch.log"
  check "awake and busy time is recorded" "$(sql "SELECT Kind, EndedAt - StartedAt BETWEEN 1 AND 5 FROM usage ORDER BY Kind" | tr '\n' ' ')" "awake 1 busy 1 "
  today=$(date -d 'today 00:00' +%s)
  sql "DELETE FROM usage"
  sql "INSERT INTO usage (Kind, StartedAt, EndedAt) VALUES ('awake', $today - 7200, $today + 5400), ('busy', $today - 300, $today - 60)"
  check "history splits periods at midnight" "$(thump history 2 | awk '{ print $2, $3, $4, $5 }' | tr '\n' ',')" "AWAKE BUSY  ,2h 00m 0h 04m,1h 30m 0h 00m,3h 30m 0h 04m,"
  start_worker
}

test_cold_start() {
  start_worker
  # A cold start loses the worker's in-memory state.
  id=$(thump submit -- sh -c 'echo run; sleep 100')
  wait_for 10 has_output "$id"
  queued=$(thump submit -- echo queued)
  stop $worker KILL
  stop $hutch KILL
  export HUTCH_MAX_RETRIES=0 HUTCH_IDLE_TIMEOUT=1
  export HUTCH_WORKER_TIMEOUT=7 HUTCH_LEASE_SECONDS=8
  start_hutch
  check "status says a job waits for a wake" "$(reason "$queued")" "waiting for the workstation to wake"
  check "startup lease keeps the running job" "$(state "$id")" "running"
  wait_for 11 is "$id" failed
  check "zero retries fails the lost job when the lease expires" $? 0
  start_worker
  wait_for 10 ended "$queued"
  check "queued job survives both services stopping" "$(thump logs "$queued")" "queued"
  wait_for 5 grep -qx suspend "$dir/systemctl"
  check "configured idle timeout" $? 0

  # The worker is still deciding on an idle suspend when the wake arrives.
  printf '#!/bin/sh\nsleep 2\necho "[]"\n' >"$dir/bin/loginctl"
  suspends=$(grep -c 'Asked the worker to suspend' "$dir/hutch.log")
  wait_for 10 asked_since "$suspends"
  check "wake --hold waits out a suspend" "$(thump wake --hold --timeout 20 | tr '\n' ' ')" "Worker is awake Held awake until thump sleep "

  id=$(thump submit -- sleep 100)
  wait_for 10 is "$id" running
  kill -STOP $worker
  wait_for 15 is "$id" failed
  kill -CONT $worker
  wait_for 15 is "$id" running
  check "a job the worker kept is running again" $? 0
  thump cancel "$id"
  check "and can be cancelled" "$? $(state "$id")" "0 cancelled"
}

start_hutch
"test_$part"

stop $worker
kill $hutch
wait $hutch
check "Hutch exits cleanly" $? 0
check "no sanitizer errors" "$(grep -hE 'Sanitizer|runtime error' "$dir"/*.log)" ""
echo "$failed failed"
[ $failed -eq 0 ]
