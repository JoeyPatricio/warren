# Protocol v1

Hutch listens on TCP port 7420. See [protocol.hpp](../common/protocol.hpp) for wire types. The timeouts and retry limits below are [Hutch defaults](../README.md#hutch-settings).

## Frames

```text
u32 length | u8 version | u8 type | u32 request_id | payload
```

Length excludes its own four bytes. Version is 1. Payloads can be up to 1 MiB. Integers are big-endian. A string starts with its u32 byte length, a string list with its u32 item count.

Send Hello first. A missing Hello or wrong token gets Unauthorized, then Hutch disconnects. Hutch also disconnects on an invalid length or version, or after 5 seconds without a complete frame (15 for registered workers). The 5 seconds restart while a client is still reading a reply. A client with more than 4 MiB of unread replies is disconnected.

Hutch and the worker number requests independently. Each Reply echoes the request ID and contains `u8 code, string message`, then the response body.

## Messages

Requests go to Hutch except JobAssign, JobCancel and Suspend, which go to the worker. A dash means no data.

| Type | ID | Request | Ok body |
|---|---|---|---|
| Reply | 1 | See above | - |
| Ping | 2 | - | - |
| Wake | 3 | u8 hold, optional u32 timeout | u8 already registered |
| Submit | 4 | job, u8 queue, optional u32 time limit, optional u8 needs GPU, optional u8 no retry | u64 job ID |
| ListScripts | 5 | - | string list of names |
| Hello | 6 | string token | - |
| Register | 7 | u32 count, u64 job IDs | - |
| Heartbeat | 8 | - | - |
| JobAssign | 9 | u64 job ID, job, optional u32 time limit, optional u8 needs GPU | - |
| JobFinish | 10 | u64 job ID, u8 exit code | - |
| Status | 11 | u64 job ID | u8 registered, u64 hold start, u32 count, statuses, string list of reasons |
| Cancel | 12 | u64 job ID | - |
| JobCancel | 13 | u64 job ID | - |
| Suspend | 14 | u8 skip session check | - |
| Sleep | 15 | - | u8 no worker registered |
| JobOutput | 16 | u64 job ID, u64 offset, string bytes | - |
| Logs | 17 | u64 job ID, u64 offset | u64 start, u8 finished, string bytes |
| History | 18 | u32 count, u64 times | u64 awake and u64 busy for each pair of neighboring times |

Flags use 0 for false and 1 for true. Reply codes are Ok (0), BadRequest (1), NotFound (2), Failed (3), Unauthorized (4), Busy (5) and GpuBusy (6).

## Compatibility

Every 1.x release speaks version 1, so Hutch, Thump and the worker can be updated separately. Breaking changes need version 2.

- Existing type IDs, codes and fields never change.
- New message types get new IDs. A receiver answers a type it doesn't know with BadRequest and keeps the connection open.
- New fields go at the end of a request or an Ok body, and are optional. A receiver refuses a request with fields it doesn't know, so a sender adds them only when they're needed. Readers ignore unknown fields at the end of a reply.
- Readers treat an unknown reply code as Failed.

## Jobs

```text
job     = u8 kind, string cwd, string list args
status  = u64 ID, string state, job, u64 queued, u64 started, u64 finished,
          u8 has_exit_code, u8 exit_code
```

Command (1) takes an executable and arguments. Kind 2 is unused and reserved. Hutch resolves Script (3) by name to a Command before queueing. Empty `cwd` selects the worker's default directory. Hutch refuses jobs larger than 1 MiB minus 128 bytes, so they fit in JobAssign and Status replies.

States are `queued`, `running`, `done`, `failed` and `cancelled`. Timestamps use Unix seconds or 0 if unset. Status ID 0 returns the 20 most recent jobs, newest first, limiting each argument list to 100 bytes including NUL separators. A specific ID returns the full job or NotFound. The reasons say why each listed job is waiting or failed, and are empty for other jobs. Hutch 1.0 leaves the list out.

## Dispatch and recovery

- The worker runs one job at a time. When both queues have work, Hutch dispatches three Short (2) jobs per Normal (1) job. On Busy, Hutch requeues the assignment and waits for JobFinish.
- For a job that needs the GPU, the worker checks that at least 80% of the first GPU's memory is free. If not, it answers GpuBusy. Hutch requeues the job, which doesn't count as a loss, and dispatches only jobs that don't need the GPU for 30 seconds. If the worker can't check within 8 seconds, it answers Failed and the job fails.
- Only one worker can register. Register lists running jobs and unacknowledged completions. Hutch restores listed jobs to `running` if they were requeued or failed as lost, and treats other running jobs as lost.
- The worker sends Heartbeat every 5 seconds. Each worker frame renews the 60-second lease. Hutch grants the same grace period on startup. When the lease expires, running jobs count as lost. Hutch requeues each job twice and fails it on the third loss. A job submitted with no retry fails on the first.
- The worker sends a job's stdout and stderr as JobOutput, before its JobFinish. The offset counts from the start of the job's output. After a reconnect the worker resends whatever Hutch hasn't acknowledged, and Hutch skips bytes it already stored. Hutch keeps at most the last 16 MiB of each job's output and clears it when the job is dispatched again or a week after it finished.
- Logs returns up to 512 KiB of a job's output from the offset, and no bytes at the end of the log. Start is where the bytes begin. It's past the offset if Hutch didn't keep that output, and before it if the log was cleared for a retry. To follow a job, ask again from start plus the byte count until the job has finished and no bytes come back. A cancelled job counts as finished even while it shuts down.
- Cancel marks a job `cancelled`. For running jobs, JobCancel sends SIGTERM to the process group, then SIGKILL if any of it is still running 10 seconds later. JobFinish waits until the whole group has exited or been killed. JobFinish records the exit code without changing that state. Cancel returns NotFound for unknown IDs and BadRequest for finished jobs. JobCancel returns NotFound if the job already exited.
- A time limit is in seconds, and 0 means none. The worker counts it from each start of the job, so a retry gets the full time. At the limit it stops the job like JobCancel does and reports exit code 124. While Hutch is unreachable, the worker can act up to about 30 seconds late.
- Signal exits use 128 plus the signal number. Failed `chdir` or `exec` returns 127.

## History

Hutch records when a worker is registered as awake time and when that worker has a job as busy time. History takes up to 91 ascending Unix times and returns the seconds awake and busy between each one and the next. The client picks the times, so days start at its own midnight. A period in progress is saved once a minute, so its last minute can be missing.

## Power

Wake sends a magic packet if the worker is offline, sends it again after 60 seconds and waits up to 120 seconds for Register before returning Failed. The optional timeout replaces the 120 seconds. With a timeout of 0, Hutch sends one packet and replies at once. If the worker is deciding on a Suspend, Wake does the same, and also returns once the worker refuses. Wake restarts the idle time. Queued jobs trigger separate wake attempts on submission, requeue or disconnect, then every 60 seconds while offline.

A hold blocks idle suspend until Sleep or a Hutch restart, even if its Wake failed. Sleep releases the hold even if busy. Hutch returns Ok if the worker is offline and Busy during a job or pending suspend, or while a job waits for the GPU. Otherwise, Hutch requests Suspend without a session check and forwards the result.

After 20 minutes with no running or queued jobs, Hutch sends Suspend and pauses dispatch until the reply. Running jobs and unacknowledged completions always cause Busy. For idle suspend, active logind sessions also cause Busy. Hutch retries idle suspend after another 20 minutes. On Ok, the worker disconnects, suspends and registers again after resume.
