# Roadmap

Minor releases keep protocol v1 compatible across Hutch, Thump and the worker. Breaking changes require a major release.

## v1.0

- Install on a fresh Pi, workstation and laptop. Verify the setup guide.
- Test idle suspend with polkit, SSH idle timing and Wake-on-LAN after resume (`Wake-on: g`).
- Retry wake packets if the workstation suspends during `thump wake`.
- Buffer large replies and stream job output to Hutch for `thump logs <id> [-f]` while the workstation sleeps.
- Limit stored output and clean up old logs on the Pi.
- Script failure tests for worker shutdown mid-job, Hutch restart mid-queue and suspend during wake.
- Make idle timeout, retry limit and listen addresses configurable.
- Freeze protocol v1 and tag v1.0.

## v1.1

- Add `thump status --json` and Grafana metrics.
- Support `--no-wait` and `--timeout` on `thump wake`.
- Limit job runtime with `thump submit --timeout`.

## v1.2

- Check free VRAM before starting a job.
- Run agent jobs with `thump submit --ask`.

## v1.3

- Optional GUI.
