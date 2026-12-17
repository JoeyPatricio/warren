#!/bin/sh
# Usage: deploy/install.sh hutch|worker
# Installs a built binary, .env and the systemd unit, then (re)starts it.
set -eu
cd "$(dirname "$0")/.."

case "${1:-}" in
hutch)
  id -u warren >/dev/null 2>&1 ||
    sudo useradd --system --no-create-home --shell /usr/sbin/nologin warren
  sudo install -Dm600 .env /etc/warren/hutch.env
  sudo install -Dm644 scripts /etc/warren/scripts
  sudo install -Dm755 build/hutch/hutch /usr/local/bin/hutch
  sudo install -Dm644 deploy/hutch.service /etc/systemd/system/hutch.service
  unit=hutch
  ;;
worker)
  sudo install -Dm600 .env /etc/warren/worker.env
  sudo install -Dm755 build/worker/warren-worker /usr/local/bin/warren-worker
  sudo install -Dm644 deploy/warren-worker@.service \
    /etc/systemd/system/warren-worker@.service
  # Jobs run as the user who installs the worker.
  user="${SUDO_USER:-$(id -un)}"
  sed "s/WORKER_USER/$user/" deploy/50-warren-worker.rules |
    sudo install -Dm644 /dev/stdin /etc/polkit-1/rules.d/50-warren-worker.rules
  unit="warren-worker@$user"
  ;;
*)
  echo "Usage: $0 hutch|worker" >&2
  exit 2
  ;;
esac
sudo systemctl daemon-reload
sudo systemctl enable "$unit"
sudo systemctl restart "$unit"
