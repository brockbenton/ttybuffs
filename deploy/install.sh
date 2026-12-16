#!/usr/bin/env bash
# Install or update ttybuffs as a systemd service on a Debian/Ubuntu machine (homelab box or cloud VM).
# Run as root. Safe to re-run: it pulls the latest code, re-bakes the campus, rebuilds, and restarts.
#
#   curl -fsSLO https://raw.githubusercontent.com/brockbenton/ttybuffs/main/deploy/install.sh
#   sudo PORT=2222 bash install.sh
set -euo pipefail

REPO="${REPO:-https://github.com/brockbenton/ttybuffs.git}"
BRANCH="${BRANCH:-main}"
DIR=/opt/ttybuffs
PORT="${PORT:-2222}"

[ "$(id -u)" -eq 0 ] || { echo "run as root (sudo)" >&2; exit 1; }

echo "==> packages"
export DEBIAN_FRONTEND=noninteractive
apt-get update -q
apt-get install -y -q --no-install-recommends gcc make libssh-dev pkg-config python3 python3-numpy git ca-certificates

# The campus bake peaks just under 1 GB of RAM; give small VMs (e.g. 1 GB Azure B-series) some swap.
mem_kb=$(awk '/MemTotal/ {print $2}' /proc/meminfo)
if [ "$mem_kb" -lt 3000000 ] && ! swapon --show | grep -q .; then
    echo "==> adding 2 GB swap (RAM is $((mem_kb / 1024)) MB)"
    fallocate -l 2G /swapfile
    chmod 600 /swapfile
    mkswap /swapfile >/dev/null
    swapon /swapfile
    grep -q '^/swapfile' /etc/fstab || echo '/swapfile none swap sw 0 0' >> /etc/fstab
fi

echo "==> code ($REPO $BRANCH)"
if [ -d "$DIR/.git" ]; then
    git -C "$DIR" fetch -q --depth 1 origin "$BRANCH"
    git -C "$DIR" reset -q --hard FETCH_HEAD
else
    git clone -q --depth 1 --branch "$BRANCH" "$REPO" "$DIR"
fi

echo "==> bake campus + build server"
cd "$DIR"
python3 tools/build_cuboulder.py | tail -3
make -s ssh

echo "==> service"
id ttybuffs >/dev/null 2>&1 || useradd --system --no-create-home --shell /usr/sbin/nologin ttybuffs
caps=""
[ "$PORT" -lt 1024 ] && caps=CAP_NET_BIND_SERVICE
sed -e "s/@PORT@/$PORT/" -e "s/@CAPS@/$caps/" deploy/ttybuffs.service > /etc/systemd/system/ttybuffs.service
systemctl daemon-reload
systemctl enable -q ttybuffs
systemctl restart ttybuffs
sleep 6
systemctl is-active -q ttybuffs || { journalctl -u ttybuffs -n 30 --no-pager; exit 1; }
journalctl -u ttybuffs -n 3 --no-pager -o cat
echo "==> ttybuffs is running on port $PORT"
