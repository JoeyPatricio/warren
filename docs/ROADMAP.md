## Wake and suspend

- Idle detection for desktop and SSH sessions
- Wake-on-LAN across repeated suspend cycles *
- Job submission to a sleeping workstation

## Installation and recovery

- Fresh install on all three machines
- Reboot recovery tests
- Configurable timeouts, retry limits and listen addresses

## Scripting and monitoring

- `thump status --json`
- `thump wake --no-wait` and `--timeout`
- Job time limits with `thump submit --timeout`
- Grafana metrics *

## Later releases

- Free VRAM checks before dispatch *
- Agent jobs with `thump submit --ask` *
- Graphical interface (stretch goal) *
