# Warren

![Cross section of a rabbit warren beneath a tree](docs/warren.gif)

*warren* (noun) A network of underground tunnels and chambers where rabbits live.

Warren lets you run jobs on a remote GPU workstation without leaving it on all day.

- `thump` is the CLI you use to submit jobs and check their status.
- `hutch` runs on an always-on Linux device such as a Raspberry Pi. It queues jobs and wakes the workstation with Wake-on-LAN.
- `warren-worker` runs jobs on the workstation and suspends it when idle.

[Protocol](docs/protocol.md) | [Roadmap](docs/ROADMAP.md)

## Setup

Build on each Linux machine with CMake 3.20+, a C++17 compiler and SQLite development headers.

```sh
cmake -S . -B build
cmake --build build
```

`ctest --test-dir build` runs the tests on one machine. They need Python 3 and unprivileged user namespaces, and never suspend it.

Generate one shared token with `openssl rand -hex 32`. Replace `<token>` and the example addresses below. Keep TCP port 7420 on a trusted network. Anyone with the token can run commands on the workstation.

### Raspberry Pi

Run Hutch on an always-on Pi on the workstation's LAN. Use the workstation's wired MAC address. The `scripts` file can be empty or contain one tab-separated name, command and argument list per line.

```sh
printf 'WOL_ADDR=aa:bb:cc:dd:ee:ff\nHUTCH_TOKEN=<token>\n' > .env
printf 'kernel\tuname\t-r\n' > scripts
sh deploy/install.sh hutch
```

### Workstation

Enable Wake-on-LAN in the BIOS and on the wired adapter. Use the Pi's LAN address. Install the worker as the user who will run jobs.

```sh
printf 'HUTCH_ADDR=192.168.1.2\nHUTCH_TOKEN=<token>\n' > .env
sh deploy/install.sh worker
```

The installer grants that user suspend permission through polkit. After 20 minutes without work, the worker suspends if logind reports all user sessions idle. On Sway, use `swayidle idlehint <seconds>` to report inactivity.

### Laptop

Use the Pi's Tailscale address. With `~/.local/bin` on your path, submit the saved command and check its status.

```sh
cmake --install build --prefix ~/.local
export HUTCH_ADDR=100.x.y.z
export HUTCH_TOKEN='<token>'
thump ping
thump submit kernel
thump status
thump logs 1
```

## Usage

`thump submit <name>` runs a command saved in Hutch's `scripts` file, and `thump submit -- <command>` runs any other. If the workstation crashes during a job, Hutch runs it again up to twice.

`thump wake --hold` prevents idle suspend. `thump sleep` releases the hold and requests immediate suspend, even during an active desktop session. A running job blocks suspend.

`thump logs <id>` shows the end of a job's output, up to 16 MiB, even while the workstation sleeps. Hutch deletes it a week after the job finished. Add `-f` to follow a running job. Python holds back its output unless it runs as `python -u`.

For the services' own logs, run `journalctl -fu hutch` on the Pi or `journalctl -fu 'warren-worker@*'` on the workstation.
