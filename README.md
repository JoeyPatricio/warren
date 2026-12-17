# Warren

![Cross section of a rabbit warren beneath a tree](docs/warren.gif)

*warren* (noun) A network of underground tunnels and chambers where rabbits live.

Warren lets you run jobs on a remote GPU workstation without leaving it on all day.

- `thump` is the CLI you use to submit jobs and check their status.
- `hutch` runs on an always-on Linux device such as a Raspberry Pi. It queues jobs and wakes the workstation with Wake-on-LAN.
- `warren-worker` runs jobs on the workstation and suspends it when idle.

[Setup and usage](docs/usage.md) | [Protocol](docs/protocol.md) | [Roadmap](docs/ROADMAP.md)
