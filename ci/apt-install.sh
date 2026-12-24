#!/usr/bin/env bash
# Installs Ubuntu packages on a GitHub runner: ci/apt-install.sh <package>...
#
# The runner prefers the azure.archive.ubuntu.com mirror, which at times sends
# data so slowly that a job reaches its time limit. apt changes mirror only when
# a connection stalls or fails, not when it is slow, so this script limits the
# whole download, then drops that mirror and tries once more. Packages already
# downloaded are kept. The installation itself has no limit, because stopping
# dpkg half-way would leave the system broken.
set -euo pipefail

readonly mirrors=/etc/apt/apt-mirrors.txt

# download <seconds> <package>...
download() {
  local limit=$1
  shift
  sudo timeout --kill-after=10 60 apt-get update &&
    sudo timeout --kill-after=10 "$limit" apt-get install -y --download-only "$@"
}

if ! download 120 "$@"; then
  echo "::warning::Package download failed or was too slow; retrying without the Azure mirror"
  if [[ -f $mirrors ]]; then
    sudo sed -i '/azure\.archive\.ubuntu\.com/d' "$mirrors"
  fi
  download 300 "$@"
fi

sudo apt-get install -y "$@"
