# Warren

![Cross section of a rabbit warren beneath a tree](docs/warren.gif)

*warren* (noun) A network of underground tunnels and chambers where rabbits live.

Warren lets you run jobs on a remote GPU workstation without leaving it on all day.

- `thump` is the CLI you use to submit jobs and check their status.
- `hutch` runs on an always-on Linux device such as a Raspberry Pi. It queues jobs and wakes the workstation with Wake-on-LAN.
- `warren-worker` runs jobs on the workstation and suspends it when idle.

## Setup

Build on each Linux machine with CMake 3.20+, a C++17 compiler and SQLite development headers.

```sh
cmake -S . -B build
cmake --build build
```

`ctest --test-dir build -j9` runs the tests on one machine, all parts at once. They need Python 3 and unprivileged user namespaces, and never suspend it.

On x86-64 Arch Linux, run `tests/reboot.sh build /usr/lib/modules/$(uname -r)/vmlinuz` to test reboot recovery. It needs QEMU and `mkfs.ext4`. It boots both systemd services in one disposable VM, reboots mid-job and checks that the interrupted job runs again and the queued job finishes. The kernel needs built-in virtio PCI, virtio block and ext4 support.

Generate one shared token with `openssl rand -hex 32`. Replace `<token>` and the example addresses below. Keep TCP port 7420 on a trusted network. Anyone with the token can run commands on the workstation.

### Raspberry Pi

Run Hutch on an always-on Pi on the workstation's LAN. Use the workstation's wired MAC address. The `scripts` file can be empty or contain one tab-separated name, command and argument list per line.

```sh
printf 'WOL_ADDR=aa:bb:cc:dd:ee:ff\nHUTCH_TOKEN=<token>\n' > .env
printf 'kernel\tuname\t-r\n' > scripts
sh deploy/install.sh hutch
```

#### Hutch settings

Add optional overrides to the Pi's `.env` before running the installer. For an existing installation, edit `/etc/warren/hutch.env` and run `sudo systemctl restart hutch`. Times are positive whole seconds.

| Variable | Default | Meaning |
| --- | --- | --- |
| `HUTCH_LISTEN_ADDR` | `0.0.0.0` | Local IPv4 address to bind on port 7420. The default accepts connections on all interfaces. |
| `HUTCH_CLIENT_TIMEOUT` | 5 | Time a client can go without completing a frame or making progress reading a reply. |
| `HUTCH_WORKER_TIMEOUT` | 15 | Time without a worker frame before Hutch disconnects it. Must exceed the 5-second heartbeat interval. |
| `HUTCH_LEASE_SECONDS` | 60 | Time to keep running jobs after the last worker frame or a Hutch restart. Must exceed the worker timeout. |
| `HUTCH_MAX_RETRIES` | 2 | Retries per lost job. Set to 0 to fail on the first loss. |
| `HUTCH_WAKE_RETRY` | 60 | Interval between wake packets while waiting for a worker. |
| `HUTCH_WAKE_TIMEOUT` | 120 | How long Hutch waits for a worker to register for `thump wake`. |
| `HUTCH_IDLE_TIMEOUT` | 1200 | Time idle before Hutch requests suspend. |
| `HUTCH_NOTIFY` | none | Absolute path of a program to run when a job finishes or fails. |

If you change `HUTCH_WAKE_TIMEOUT`, export the same value on the laptop so Thump waits long enough for Hutch's reply. `thump wake --timeout` doesn't need this.

#### Notifications

Hutch runs the `HUTCH_NOTIFY` program with four arguments: the job's ID, `done` or `failed`, the exit code or reason, and the first 200 bytes of its command. Jobs you cancel don't notify. The program runs as the `warren` user and can't read home directories. This one sends a push notification through [ntfy](https://ntfy.sh). Anyone who knows the topic name can read it.

```sh
#!/bin/sh
curl -sS -m 30 -H "Title: Job $1 $2" -d "$4 ($3)" https://ntfy.sh/<topic>
```

### Workstation

Enable Wake-on-LAN in the BIOS and on the wired adapter. Use the Pi's LAN address. Install the worker as the user who will run jobs.

```sh
printf 'HUTCH_ADDR=192.168.1.2\nHUTCH_TOKEN=<token>\n' > .env
sh deploy/install.sh worker
```

The installer grants that user suspend permission through polkit. By default, after 20 minutes without work, the worker suspends if logind reports all user sessions idle.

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

`thump submit <name>` runs a command saved in Hutch's `scripts` file, and `thump submit -- <command>` runs any other. If the workstation crashes during a job, Hutch retries it up to twice by default. Add `--no-retry` for a job that isn't safe to run again. It needs the same or a newer release on Hutch.

`thump submit --timeout <seconds>` limits how long a job can run. A job that reaches its limit fails with exit code 124. Time limits need the same or a newer release on Hutch and the worker.

`thump submit --gpu` waits until nothing else is using the GPU, which means at least 80% of its memory is free. Warren checks with `nvidia-smi` about every 30 seconds and runs other jobs in the meantime. It only checks before the job starts. A waiting job keeps the workstation awake until it runs or you cancel it. Like time limits, this needs the same or a newer release on Hutch and the worker.

`thump wait <id>` waits for a job to end and exits with its exit code. It exits with 1 if the job was cancelled, failed without an exit code, or if Hutch can't be reached.

`thump cancel` and time limits send SIGTERM first, so a job can clean up. Anything the job still has running 10 seconds later is killed.

`thump wake` waits for the workstation, for `--timeout <seconds>` if given. `--no-wait` sends one wake packet and returns.

`thump wake --hold` prevents idle suspend. `thump sleep` releases the hold and requests immediate suspend, even during an active desktop session. A running job blocks suspend.

`thump status` says why a job is waiting, or why Warren failed it. A job that fails by itself only has an exit code.

`thump status --json` prints the workstation's state and the 20 most recent jobs for scripts. `thump status --json <id>` prints one job. Times are Unix seconds, or null if unset. As in the plain list, each job's arguments are cut to 100 bytes unless you ask for it by ID.

`thump logs <id>` shows the end of a job's output, up to 16 MiB, even while the workstation sleeps. Hutch deletes it a week after the job finished. Add `-f` to follow a running job. Python holds back its output unless it runs as `python -u`.

`thump history [days]` shows how long the workstation was awake and how long it ran jobs, for each of the last 7 days by default and up to 90. Hutch records this from release 1.1 on.

For the services' own logs, run `journalctl -fu hutch` on the Pi or `journalctl -fu 'warren-worker@*'` on the workstation.

[Protocol](docs/protocol.md) | [Roadmap](docs/ROADMAP.md)
