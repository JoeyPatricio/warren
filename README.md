# Warren

Queue GPU jobs from anywhere. Warren wakes the workstation with Wake-on-LAN, runs the jobs, and lets it sleep again.

```
 Laptop            Raspberry Pi (always on)        Workstation
 thump --TCP-->    hutch  <--TCP, LAN--            warren-worker
       Tailscale          --Wake-on-LAN-->
```

- **Hutch** is the coordinator daemon on the Pi.
- **Thump** is the CLI. It reaches Hutch over [Tailscale](https://tailscale.com).
- **warren-worker** runs jobs on the workstation.

Every connection must start with a `Hello` carrying a shared token. Hutch listens on port 7420.

## Build

Linux, CMake 3.20 and a C++17 compiler.

```sh
cmake -S . -B build
cmake --build build
```

## Install

Generate the token once with `openssl rand -hex 32` and use it on every machine. Each `.env` is installed readable only by root.

**Pi.** `.env` holds the workstation's MAC address and the token. `scripts` lists saved commands for `thump submit <name>`, one per line, with the name and arguments separated by tabs. It can be empty.

```sh
printf 'WOL_ADDR=aa:bb:cc:dd:ee:ff\nHUTCH_TOKEN=<token>\n' > .env
printf 'build-llama\t./build.sh\t--cuda\n' > scripts
sh deploy/install.sh hutch
```

**Workstation.** Enable Wake-on-LAN in the BIOS and on the wired network card. `.env` holds the Pi's LAN address and the token. Jobs run as the user who installs the worker.

```sh
printf 'HUTCH_ADDR=192.168.1.2\nHUTCH_TOKEN=<token>\n' > .env
sh deploy/install.sh worker
```

**Laptop.**

```sh
cmake --install build --prefix ~/.local
export HUTCH_ADDR=100.x.y.z  # the Pi's Tailscale address
export HUTCH_TOKEN=<token>
thump ping
```

Logs: `journalctl -u hutch -f` on the Pi, `journalctl -u 'warren-worker@*' -f` on the workstation.
