#!/bin/bash
# Check RECKLESS_TOOLKIT_WARNINGS_AS_ERRORS, in the two places it differs, with a planted warning (an unused parameter):
#
#   - the toolkit built as itself: the option is ON by default, so a target that links reckless_warnings and carries
#     the planted warning fails to build; with the option OFF the same configuration builds, and says the warning.
#   - the toolkit consumed with add_subdirectory by a tiny consumer: the option is OFF by default, so the same planted
#     warning is reported and the build succeeds; with the option set ON by the consumer it fails.
#
# Each case proves the proposition it names and no more: the planted target stands for the toolkit's own, in that it
# links the same reckless_warnings target. Usage: tools/check-warnings-option.sh [scratch directory]
set -eu

toolkit=$(cd "$(dirname "$0")/.." && pwd)
scratch=${1:-$(mktemp -d)}
mkdir -p "$scratch"
rm -rf "${scratch:?}/consumer" "${scratch:?}/built" "${scratch:?}/subtree-off" "${scratch:?}/subtree-on" \
    "${scratch:?}/self-on" "${scratch:?}/self-off"
mkdir -p "$scratch/consumer"

cat > "$scratch/planted.cpp" <<'CPP'
int planted(int unusedParameter)
{
    return 0;
}
CPP

# The consumer: the toolkit's smallest configuration as a subdirectory, and the planted target.
cat > "$scratch/consumer/CMakeLists.txt" <<CMAKE
cmake_minimum_required(VERSION 3.25)
project(WarningsConsumer LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(RECKLESS_TOOLKIT_GUI OFF)
set(RECKLESS_BUILD_AUDIO OFF)
set(RECKLESS_TOOLKIT_BUILD_TESTS OFF)
add_subdirectory("$toolkit" toolkit)
add_library(planted STATIC "$scratch/planted.cpp")
target_link_libraries(planted PRIVATE reckless_warnings)
CMAKE

# The toolkit as itself: the same planted target, added after project() by CMake's project include hook.
cat > "$scratch/self.cmake" <<CMAKE
add_library(planted STATIC "$scratch/planted.cpp")
target_link_libraries(planted PRIVATE reckless_warnings)
CMAKE

failures=0
expect() { # name, wanted ("builds" or "fails"), then the build directory
    name=$1 wanted=$2 dir=$3
    if cmake --build "$dir" --target planted > "$dir/build.log" 2>&1; then got=builds; else got=fails; fi
    if [ "$got" = "$wanted" ]; then
        if [ "$wanted" = builds ] && ! grep -q "unused" "$dir/build.log"; then
            echo "FAIL $name: built, but the planted warning was not reported"; failures=$((failures + 1))
        else
            echo "ok   $name: $got"
        fi
    else
        echo "FAIL $name: wanted $wanted, got $got"; failures=$((failures + 1))
    fi
}
self_configure() {
    cmake -S "$toolkit" -B "$1" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRECKLESS_TOOLKIT_GUI=OFF \
        -DRECKLESS_BUILD_AUDIO=OFF -DRECKLESS_TOOLKIT_BUILD_TESTS=OFF \
        "-DCMAKE_PROJECT_RecklessToolkit_INCLUDE=$scratch/self.cmake" "${@:2}" > /dev/null
}
subtree_configure() {
    cmake -S "$scratch/consumer" -B "$1" -G Ninja -DCMAKE_BUILD_TYPE=Release "${@:2}" > /dev/null
}

self_configure "$scratch/self-on"
expect "the toolkit as itself, default" fails "$scratch/self-on"
self_configure "$scratch/self-off" -DRECKLESS_TOOLKIT_WARNINGS_AS_ERRORS=OFF
expect "the toolkit as itself, option OFF" builds "$scratch/self-off"
subtree_configure "$scratch/subtree-off"
expect "a subtree, default" builds "$scratch/subtree-off"
subtree_configure "$scratch/subtree-on" -DRECKLESS_TOOLKIT_WARNINGS_AS_ERRORS=ON
expect "a subtree, option ON" fails "$scratch/subtree-on"

[ "$failures" -eq 0 ]
