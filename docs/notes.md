# Warren - Project Notes

## Remaining features

In implementation order.

- Run a job: Hutch assigns the oldest queued job and the worker reports its exit code.
- `thump status [id]`
- Requeue or fail jobs left `running` after a Hutch restart.
- SQLite WAL mode.
- Job leases renewed by heartbeats, with a retry limit.
- `thump cancel <id>`
- Short and normal queues, weighted 3:1.
- Failure tests: kill the worker mid-job, reboot the Pi mid-queue.
- Config files for timeouts, retry limit and listen addresses.
- Auto wake when a job is queued and no worker is connected.
- Idle suspend after about 20 minutes with an empty queue.
- `thump wake --hold`, `--timeout`, `--no-wait` and `thump sleep`.
- Buffered replies in Hutch for large outputs.
- `thump logs <id> [-f]`
- Agent jobs with `submit --ask`.
- Check free VRAM before starting a job.
- `thump status --json`
- Grafana metrics.

## Job lifecycle

1. Thump submits a job and Hutch queues it.
2. If no worker is connected, Hutch wakes the workstation and waits for it to register.
3. Hutch assigns the next job to the idle worker with a lease.
4. The worker runs the job. Heartbeats renew the lease.
5. The job ends `done` or `failed`. Failed jobs retry up to a limit.
6. The worker suspends after about 20 minutes idle.

The wire format is in [protocol.md](protocol.md).
