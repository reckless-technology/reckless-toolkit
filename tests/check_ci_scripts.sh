#!/bin/bash
# The suites of tools/ci/build-width.sh and tools/ci/with-display.sh, each on fake files and stub programs: no display,
# no cgroup and no privilege is needed. The scripts run under the bash that runs this, /bin/bash in CTest, which on
# macOS is 3.2.
#
#   check_ci_scripts.sh build-width|with-display <scratch directory>
set -u

scripts=$(cd "$(dirname "$0")/.." && pwd)/tools/ci
suite=${1:?usage: check_ci_scripts.sh build-width|with-display <scratch directory>}
scratch=${2:?usage: check_ci_scripts.sh build-width|with-display <scratch directory>}
rm -rf "$scratch"
mkdir -p "$scratch/bin" "$scratch/empty"
failures=0

expect() { # <what> <expected> <got>
  if [ "$2" != "$3" ]; then
    echo "FAILED: $1: expected '$2', got '$3'"
    failures=$(( failures + 1 ))
  fi
}

stub() { # <name>, the script on standard input
  { echo '#!/bin/bash'; cat; } > "$scratch/bin/$1"
  chmod +x "$scratch/bin/$1"
}

# ---- build-width.sh ----------------------------------------------------------------------------------------------

gib_kib=1048576
gib_bytes=1073741824

# A machine of <GiB> whose job is in the cgroup <path>, with no limit anywhere yet.
machine() { # <GiB> <path>
  rm -rf "$scratch/cgroup"
  mkdir -p "$scratch/cgroup$2"
  printf 'MemTotal:       %s kB\nMemFree:        1 kB\n' $(( $1 * gib_kib )) > "$scratch/meminfo"
  printf '0::%s\n' "$2" > "$scratch/self-cgroup"
}

limit() { # <path> <file> <content>
  mkdir -p "$scratch/cgroup$1"
  echo "$3" > "$scratch/cgroup$1/$2"
}

width() { # <argument...>: standard output, standard error dropped
  PATH="$scratch/bin:$PATH" PROC_MEMINFO="$scratch/meminfo" PROC_CGROUP="$scratch/self-cgroup" \
    CGROUP_ROOT="$scratch/cgroup" "$BASH" "$scripts/build-width.sh" "$@" 2> "$scratch/stderr"
}

test_build_width() {
  # shellcheck disable=SC2016 # the stub expands it when it runs
  stub nproc <<< 'echo "${STUB_CORES:-64}"'
  export STUB_CORES=64
  service=/system.slice/runner.service

  machine 32 $service
  expect "MemTotal alone" 21 "$(width 1536)"
  expect "another figure per job" 8 "$(width 4096)"
  expect "a figure with a leading zero is decimal" 32 "$(width 01024)"
  expect "never more than the cores" 8 "$(STUB_CORES=8 width 1536)"
  expect "never below one" 1 "$(width 1000000)"
  expect "memory alone, in KiB" $(( 32 * gib_kib )) "$(width --memory-kib)"

  limit $service memory.max $(( 14 * gib_bytes ))
  expect "the job's own memory.max" 9 "$(width 1536)"
  limit $service memory.high $(( 12 * gib_bytes ))
  expect "memory.high below memory.max" 8 "$(width 1536)"
  expect "memory alone under a cap" $(( 12 * gib_kib )) "$(width --memory-kib)"
  limit /system.slice memory.max $(( 6 * gib_bytes ))
  expect "an ancestor's smaller limit" 4 "$(width 1536)"

  machine 32 $service
  limit $service memory.high $(( 3 * gib_bytes ))
  limit /system.slice memory.max $(( 6 * gib_bytes ))
  expect "the job's own limit below an ancestor's" 2 "$(width 1536)"

  machine 32 $service
  limit $service memory.high max
  limit $service memory.max rubbish
  limit /system.slice memory.max $(( 64 * gib_bytes ))
  expect "max, nonsense and a limit past MemTotal" 21 "$(width 1536)"

  machine 32 /system.slice
  printf '0::%s\n' /system.slice/unseen.service/below > "$scratch/self-cgroup"
  limit /system.slice memory.max $(( 3 * gib_bytes ))
  expect "a group that cannot be seen, its ancestor capped" 2 "$(width 1536)"

  machine 32 /
  limit / memory.max $(( 3 * gib_bytes ))
  expect "the root group (a container)" 2 "$(width 1536)"

  machine 32 /system.slice/with:colon.service
  limit /system.slice/with:colon.service memory.max $(( 3 * gib_bytes ))
  expect "a colon in the group's name" 2 "$(width 1536)"

  machine 32 $service
  limit $service memory.max $(( 3 * gib_bytes ))
  printf '5:memory:%s\n' $service > "$scratch/self-cgroup"
  expect "cgroup v1 lines alone" 21 "$(width 1536)"
  rm "$scratch/self-cgroup"
  expect "no cgroup file" 21 "$(width 1536)"

  # macOS: no /proc/meminfo, sysctl asked instead.
  machine 32 /
  rm "$scratch/meminfo" "$scratch/self-cgroup"
  # shellcheck disable=SC2016 # the stub expands it when it runs
  stub sysctl <<< '[ "$2" = hw.memsize ] && echo 25769803776'
  expect "sysctl where there is no meminfo" 16 "$(width 1536)"
  expect "memory alone from sysctl" $(( 24 * gib_kib )) "$(width --memory-kib)"

  machine 32 /
  for argument in 0 -1 1.5 abc ''; do
    output=$(width "$argument")
    expect "argument '$argument' refused" "2:" "$?:$output"
  done
  output=$(width)
  expect "no argument refused" "2:" "$?:$output"
  echo 'MemFree: 1 kB' > "$scratch/meminfo"
  output=$(width 1536)
  expect "a meminfo with no MemTotal fails" "1:" "$?:$output"
}

# ---- with-display.sh ---------------------------------------------------------------------------------------------

test_with_display() {
  stub xvfb-run <<EOF_STUB
printf '%s\n' "\$1" "\$2" "\$3" > "$scratch/options"
echo "\${DISPLAY-unset} \${WAYLAND_DISPLAY-unset}" > "$scratch/environment"
shift 3
exec "\$@"
EOF_STUB
  stub command-under-test <<EOF_STUB
printf '<%s>' "\$@" > "$scratch/arguments"
exit 7
EOF_STUB

  DISPLAY=:0 WAYLAND_DISPLAY=wayland-0 PATH="$scratch/bin:$PATH" \
    "$BASH" "$scripts/with-display.sh" command-under-test 'two words' '' -s
  expect "the command's exit status" 7 $?
  expect "the command's arguments" '<two words><><-s>' "$(cat "$scratch/arguments")"
  expect "xvfb-run's options" "-a|-s|-screen 0 1600x1200x24 -noreset|" "$(tr '\n' '|' < "$scratch/options")"
  expect "no desktop display is inherited" "unset unset" "$(cat "$scratch/environment")"

  RECKLESS_DISPLAY_SCREEN=800x600x16 PATH="$scratch/bin:$PATH" "$BASH" "$scripts/with-display.sh" true
  expect "a command that succeeds" 0 $?
  expect "another screen" "-a|-s|-screen 0 800x600x16 -noreset|" "$(tr '\n' '|' < "$scratch/options")"

  message=$(PATH="$scratch/empty" "$BASH" "$scripts/with-display.sh" true 2>&1)
  expect "no xvfb-run: the status" 127 $?
  case "$message" in
    *'xvfb-run is not on the PATH'*) ;;
    *) expect "no xvfb-run: the message" "xvfb-run is not on the PATH" "$message" ;;
  esac
  message=$("$BASH" "$scripts/with-display.sh" 2>&1)
  expect "no command refused" 2 $?
}

case "$suite" in
  build-width) test_build_width ;;
  with-display) test_with_display ;;
  *) echo "unknown suite: $suite" >&2; exit 2 ;;
esac
if [ "$failures" -ne 0 ]; then
  echo "$failures failed"
  exit 1
fi
echo "$suite: passed"
