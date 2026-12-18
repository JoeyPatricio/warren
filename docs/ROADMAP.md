## Wake and suspend

- Idle detection for desktop and SSH sessions
- Wake-on-LAN across repeated suspend cycles *
- Job submission to a sleeping workstation
- Wake retries during suspend

## Job output

- Buffered replies in Hutch *
- Job output streaming to the Pi *
- Log size limits and cleanup
- `thump logs <id> [-f]` *

## First release

- Fresh install on all three machines
- Worker failure and Hutch restart tests *
- Reboot recovery tests
- Configurable timeouts, retry limits and listen addresses
- Protocol v1 freeze and minor release compatibility

## Scripting and monitoring

- `thump status --json`
- `thump wake --no-wait` and `--timeout`
- Job time limits with `thump submit --timeout`
- Grafana metrics *

## Later releases

- Free VRAM checks before dispatch *
- Agent jobs with `thump submit --ask` *
- Graphical interface (stretch goal) *
