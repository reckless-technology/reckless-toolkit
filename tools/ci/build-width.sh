#!/usr/bin/env bash
# Prints the number of compile jobs a CI build may run, sized by the memory the job may use and by the cores.
#
#   build-width.sh <MiB per job>    jobs: that memory divided by the figure, never more than the cores, never below one
#   build-width.sh --memory-kib     the memory the job may use, in KiB, alone
#
# The result alone goes to standard output; the figures it came from go to standard error.
#
# On Linux the memory is the smallest of MemTotal and the cgroup v2 limits (memory.high and memory.max) of the job's
# own cgroup and every ancestor, "max" meaning no limit. Inside a runner service capped with MemoryHigh or MemoryMax,
# /proc/meminfo still reports the whole machine, so a width taken from it alone overruns the cap, and the throttle or
# the out-of-memory killer (which GitHub records as a canceled step) brings the compilers down. A machine with no
# /proc/meminfo (macOS) is asked with sysctl, and has no cgroup.
#
# For tests, PROC_MEMINFO, PROC_CGROUP and CGROUP_ROOT replace /proc/meminfo, /proc/self/cgroup and /sys/fs/cgroup.
# Bash 3.2, the one macOS has, must run this.
set -euo pipefail

usage() {
  echo "usage: build-width.sh <MiB per job> | --memory-kib" >&2
  exit 2
}

[ $# -eq 1 ] || usage
is_memory_only=false
mib_per_job=0
if [ "$1" = --memory-kib ]; then
  is_memory_only=true
else
  case "$1" in ''|*[!0-9]*) usage ;; esac
  mib_per_job=$(( 10#$1 ))
  [ "$mib_per_job" -gt 0 ] || usage
fi

meminfo=${PROC_MEMINFO:-/proc/meminfo}
cgroup_file=${PROC_CGROUP:-/proc/self/cgroup}
cgroup_root=${CGROUP_ROOT:-/sys/fs/cgroup}

if [ -r "$meminfo" ]; then
  memory_kib=$(awk '/^MemTotal:/ { print $2 }' "$meminfo")
  source_name=MemTotal
else
  memory_bytes=$(sysctl -n hw.memsize)
  memory_kib=$(( memory_bytes / 1024 ))
  source_name=hw.memsize
fi
case "$memory_kib" in
  ''|*[!0-9]*) echo "build-width.sh: no memory size from $source_name" >&2; exit 1 ;;
esac

# The cgroup v2 line is "0::<path>", and the path may itself hold colons. No such line (cgroup v1, macOS) means no
# limit is read. A group whose directory cannot be seen is passed over, its ancestors still read.
path=
if [ -r "$cgroup_file" ]; then
  path=$(sed -n 's/^0:://p' "$cgroup_file")
fi
while [ -n "$path" ]; do
  for name in memory.high memory.max; do
    file="$cgroup_root${path%/}/$name"
    [ -r "$file" ] || continue
    value=$(cat "$file")
    case "$value" in ''|*[!0-9]*) continue ;; esac
    limit_kib=$(( value / 1024 ))
    if [ "$limit_kib" -lt "$memory_kib" ]; then
      memory_kib=$limit_kib
      source_name="${path%/}/$name"
    fi
  done
  [ "$path" != / ] || break
  path=${path%/*}
  [ -n "$path" ] || path=/
done

if [ "$is_memory_only" = true ]; then
  echo "memory the job may use: $(( memory_kib / 1024 )) MiB (from $source_name)" >&2
  echo "$memory_kib"
  exit 0
fi

if command -v nproc > /dev/null 2>&1; then
  cores=$(nproc)
else
  cores=$(sysctl -n hw.ncpu)
fi
jobs=$(( memory_kib / (mib_per_job * 1024) ))
[ "$jobs" -le "$cores" ] || jobs=$cores
[ "$jobs" -ge 1 ] || jobs=1
echo "build width $jobs: $(( memory_kib / 1024 )) MiB (from $source_name), $mib_per_job MiB a job, $cores cores" >&2
echo "$jobs"
