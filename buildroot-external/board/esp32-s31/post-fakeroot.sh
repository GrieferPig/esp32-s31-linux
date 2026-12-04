#!/bin/sh
set -eu
target_dir="$1"
board_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
"$board_dir/../esp32-common/persist-fakeroot.sh" "$target_dir"
