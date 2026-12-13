#!/bin/sh
# Integration test: drives the native game through a script against the user's game data.
# Skips (exit 77) without data or a display. Usage: run_playthrough.sh <binary> <script> <outdir> [game options...]
[ -n "$TTO_GAME_DIR" ] || { echo "TTO_GAME_DIR not set"; exit 77; }
if [ -z "$DISPLAY" ]; then
  [ "$SDL_VIDEO_DRIVER" = wayland ] && [ -n "$WAYLAND_DISPLAY" ] || exit 77
fi
bin=$1; script=$2; out=$3; shift 3
rm -rf "$out"; mkdir -p "$out"
if [ -n "$DISPLAY" ]; then driver=x11; else driver=wayland; fi
SDL_AUDIO_DRIVER=${SDL_AUDIO_DRIVER:-dummy} SDL_VIDEO_DRIVER=${SDL_VIDEO_DRIVER:-$driver} \
  "$bin" --game "$TTO_GAME_DIR" --save "$out/save" --fixed-step --seed 3 --script "$script" --shots "$out" "$@" >"$out/log.txt" 2>&1
rc=$?; tail -5 "$out/log.txt"; exit $rc
