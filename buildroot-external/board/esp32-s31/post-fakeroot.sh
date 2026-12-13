#!/bin/sh
set -eu
target_dir="$1"
board_dir="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"

"$board_dir/../esp32-common/stage-persist.sh" "$target_dir" s31-persist
