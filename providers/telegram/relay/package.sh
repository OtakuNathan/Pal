#!/bin/bash
set -euo pipefail
umask 022
# Build the Docker context on the target Linux architecture.
binary=$(realpath "$1")
out=$2
mkdir -p "$out/rootfs/bin"
install -m 755 "$binary" "$out/rootfs/bin/telegram-relay"
ldd "$binary" | awk '$2 == "=>" && $3 ~ /^\// {print $3} $1 ~ /^\// {print $1}' |
while read -r lib; do
    install -D -m 755 "$lib" "$out/rootfs$lib"
done
cp "$(dirname "$0")"/{compose.yaml,Dockerfile,.dockerignore} "$out"
