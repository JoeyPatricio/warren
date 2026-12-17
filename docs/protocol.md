# Protocol

Thump and the worker talk to Hutch over TCP on port 7420. `common/protocol.hpp` is the source of truth.

## Frames

| Field | Type | |
|---|---|---|
| length | u32 | bytes after this field |
| version | u8 | 1 |
| type | u8 | message type |
| request_id | u32 | copied into the reply |
| payload | bytes | at most 1 MiB |

Hutch closes the connection on a bad length, version or type, or if a client takes more than 5 s to send its next full frame. A registered worker gets 15 s.

## Encodings

Integers are big-endian. A string is a u32 byte count and then the bytes. A string list is a u32 count and then each string.

## Messages

The first frame on a connection must be Hello. Any other first frame, or a wrong token, gets Unauthorized and Hutch closes the connection.

| Type | Value | Request payload | Ok body |
|---|---|---|---|
| Reply | 1 | | |
| Ping | 2 | empty | empty |
| Wake | 3 | u8, 1 to hold the worker awake | u8, 1 if a worker was already registered |
| Submit | 4 | job, then u8 queue | u64 job ID |
| ListScripts | 5 | empty | string list of names |
| Hello | 6 | string token | empty |
| Register | 7 | u32 count, then that many u64 job IDs. Worker only. Refused if a worker is already registered | empty |
| Heartbeat | 8 | empty | empty |
| JobAssign | 9 | u64 job ID, then a job. Hutch to worker | empty |
| JobFinish | 10 | u64 job ID, u8 exit code. Worker to Hutch | empty |
| Status | 11 | u64 job ID, or 0 for the 20 most recent jobs | u8, 1 if a worker is registered, u64 Unix time the hold started or 0, then u32 count, then that many job statuses |
| Cancel | 12 | u64 job ID | empty |
| JobCancel | 13 | u64 job ID. Hutch to worker | empty |
| Suspend | 14 | u8, 1 to skip the desk check. Hutch to worker | empty |
| Sleep | 15 | empty | u8, 1 if no worker was registered |

If no worker is registered, Hutch sends magic packets and holds the reply to Wake until a worker registers. After 120 s it replies Failed instead.

A Wake with hold set keeps Hutch from suspending the worker when it is idle. The hold has no end time and lasts until Sleep. Hutch keeps it in memory only, so a restart drops it.

Sleep always releases the hold. Hutch replies Busy while a job is running, and Ok with 1 if no worker is registered. Otherwise it sends Suspend with the desk check skipped and holds the reply until the worker answers, then passes on the worker's Ok or Busy. A Busy reply ends with ", hold released" when there was a hold.

After queuing a job, Hutch sends magic packets if no worker is registered. It does the same when a lost job is requeued, and 60 s after it starts if jobs are queued. While jobs are queued and no worker is registered, it sends them again every 60 s, and also when the worker disconnects.

Once the worker has had no job and both queues have been empty for 20 minutes, Hutch sends Suspend and assigns no jobs until the worker answers. The worker replies Busy if it is running a job, has a JobFinish Hutch has not acknowledged, or, unless Suspend skips the desk check, logind reports a user session on the workstation as not idle. The Busy message names that session. Hutch then waits another 20 minutes. Otherwise the worker replies Ok, closes the connection and suspends the workstation. It registers again after it resumes.

Register lists the job the worker is running and the finished jobs whose JobFinish Hutch has not acknowledged. Hutch marks a listed job `running` again if it had requeued it, and treats every other `running` job as lost.

Every frame from the worker renews its lease on the running jobs. If Hutch hears nothing from the worker for 60 s, or since it started, every `running` job is lost. Hutch requeues a lost job up to 2 times and fails it the third time.

Hutch and the worker both send requests on the worker's connection. Each side numbers its own requests and matches Replies to them.

Cancel marks a queued job `cancelled`. For a running job Hutch also sends JobCancel, and the worker sends SIGTERM to the job's process group. The job stays `cancelled`, and its JobFinish still records the exit code. Cancel replies NotFound if there is no such job and BadRequest if the job already finished. The worker replies NotFound to JobCancel if it is not running that job.

The worker runs one job at a time and answers JobAssign with Busy while it runs one. Hutch then requeues the job and waits for JobFinish. The exit code of a job killed by a signal is 128 plus the signal number. A job that could not chdir or exec exits with 127.

Every request gets one Reply: a u8 code, a string message, then the body.

| Code | Value |
|---|---|
| Ok | 0 |
| BadRequest | 1 |
| NotFound | 2 |
| Failed | 3 |
| Unauthorized | 4 |
| Busy | 5 |

A queue is Normal (1) or Short (2). While both queues have jobs, Hutch dispatches 3 short jobs for each normal job.

A job is a u8 kind, a string cwd (empty for the worker's default) and a string list of args.

| Kind | Value | Args |
|---|---|---|
| Command | 1 | executable and its arguments |
| Agent | 2 | one prompt |
| Script | 3 | one saved script name |

A job status is a u64 job ID, a string state, a job, three u64 Unix times for queued, started and finished, a u8 that is 1 if the worker reported an exit code, and a u8 exit code. A time is 0 if the job has not reached it. The state is `queued`, `running`, `done`, `failed` or `cancelled`, and the kind is Command or Agent. Status for one job replies NotFound if there is no such job. The list is newest first, and each job's args are cut to their first 100 bytes, counting a NUL after each arg.
