#!/bin/sh
# Installs the built programs and the user service. The daily crawl timer is
# installed but not enabled: systemctl --user enable --now niyah-refresh.timer
set -eu
src=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$src/../../build/websearch}
lib=$HOME/.local/lib/niyah
units=$HOME/.config/systemd/user
mkdir -p "$lib/web" "$units"
install -m 755 "$out/niyah-searchd" "$out/niyah-crawl" "$lib/"
install -m 644 "$src/web/ui.html" "$src/web/logo.svg" "$src/web/favicon.svg" "$lib/web/"
install -m 644 "$src/seeds_sa.txt" "$src/ops/refresh.sh" "$lib/"
install -m 644 "$src/ops/niyah-searchd.service" "$src/ops/niyah-refresh.service" \
    "$src/ops/niyah-refresh.timer" "$units/"
systemctl --user daemon-reload
systemctl --user enable niyah-searchd.service
systemctl --user restart niyah-searchd.service
