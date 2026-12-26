#!/usr/bin/env bash
# Runs a command on a virtual X display of its own, and returns the command's exit status.
#
#   with-display.sh <command> [argument...]
#
# The display is xvfb-run's (-a: the first free server number), 1600x1200 at 24 bits; RECKLESS_DISPLAY_SCREEN, as
# <width>x<height>x<depth>, names another screen. DISPLAY and WAYLAND_DISPLAY are unset first, so nothing in the
# command reaches a desktop that happens to be there.
#
# -noreset: by default an X server starts over when its last client goes, and refuses a connection made at that moment.
# A test run that opens one window program after another would fail now and then for that reason alone.
set -euo pipefail

if [ $# -eq 0 ]; then
  echo "usage: with-display.sh <command> [argument...]" >&2
  exit 2
fi
if ! command -v xvfb-run > /dev/null 2>&1; then
  echo "with-display.sh: xvfb-run is not on the PATH (Debian and Ubuntu: sudo apt install xvfb)" >&2
  exit 127
fi

unset DISPLAY WAYLAND_DISPLAY
exec xvfb-run -a -s "-screen 0 ${RECKLESS_DISPLAY_SCREEN:-1600x1200x24} -noreset" "$@"
