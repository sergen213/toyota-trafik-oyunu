#!/bin/sh
set -eu
[ -n "${TTO_GAME_DIR:-}" ] || exit 77
if [ -z "${DISPLAY:-}" ]; then
  [ "${SDL_VIDEO_DRIVER:-}" = wayland ] && [ -n "${WAYLAND_DISPLAY:-}" ] || exit 77
fi
bin=$1; out=$2; shift 2
mkdir -p "$out"
run=$(mktemp -d "$out/run.XXXXXXXX")
export SDL_AUDIO_DRIVER=${SDL_AUDIO_DRIVER:-dummy}
if [ -n "${DISPLAY:-}" ]; then export SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-x11}; fi
echo "Self-test result: $run/results.json"
"$bin" --self-test "$run/results.json" --size 800x600 "$@"
