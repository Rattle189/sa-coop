#!/usr/bin/env bash
# Builds the server for Linux: build/linux/coop-server, from the same sources as coop-server.exe.
#
#   tools/build-linux-server.sh            release
#   tools/build-linux-server.sh --debug    -O0 -g
#   tools/build-linux-server.sh --clean    removes build/linux
#   tools/build-linux-server.sh --test     builds, then starts the server on a spare port and connects 8 players of
#                                          platform/linux/test to it (no game is involved)
#
# Needs a C++20 compiler (g++ 11 or clang 14 and newer; CXX and CC choose another) and OpenSSL's headers
# (Debian, Ubuntu, Mint: libssl-dev; Fedora: openssl-devel; Arch: openssl). platform/linux stands in for <windows.h>,
# Winsock and WinHTTP; nothing of the game or of the mod's client is built here.
set -euo pipefail
cd "$(dirname "$0")/.."

OUT=build/linux
if [[ "${1:-}" == "--clean" ]]; then
    rm -rf "$OUT"
    exit 0
fi
OPT="-O2 -DNDEBUG"
[[ "${1:-}" == "--debug" ]] && OPT="-O0 -g"
CXX=${CXX:-c++}
CC=${CC:-cc}
JOBS=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)

ZT=third_party/zerotier
INC="-Iplatform/linux/include -Isrc -Isrc/server -Ithird_party/enet/include -I$ZT/include -I$ZT"
ZTINC="-I$ZT/ext/prometheus-cpp-lite-1.0/core/include -I$ZT/ext/prometheus-cpp-lite-1.0/simpleapi/include -I$ZT/ext"
# __stdcall and __cdecl: headers that include nothing of Windows name them
DEFS="-DCOOP_SERVER -D__stdcall= -D__cdecl="
WARN="-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -Wno-invalid-offsetof -Wno-unused-function -Wno-unknown-pragmas"

mkdir -p "$OUT/obj"
list="$OUT/obj/commands"
: > "$list"
objs=()
add() {  # compiler, flags, source
    local obj="$OUT/obj/$(echo "$3" | tr '/ ' '__').o"
    objs+=("$obj")
    printf '%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$obj" >> "$list"
}

# src/common/lib/firewall is Windows' own (its firewall and Defender); the server never calls it
for f in $(find src/server src/common platform/linux -name '*.cpp' ! -path 'src/common/lib/firewall/*' ! -path 'platform/linux/test/*' | sort); do
    add "$CXX" "-std=c++20 $OPT $WARN $DEFS $INC $ZTINC" "$f"
done
for f in callbacks compress host list packet peer protocol unix; do
    add "$CC" "-std=gnu11 $OPT -w -DHAS_SOCKLEN_T -DHAS_POLL -DHAS_FCNTL -DHAS_INET_PTON -DHAS_INET_NTOP -DHAS_MSGHDR_FLAGS -Ithird_party/enet/include" "third_party/enet/$f.c"
done
for f in $(find "$ZT/node" -name '*.cpp' | sort) "$ZT/osdep/OSUtils.cpp"; do
    add "$CXX" "-std=c++20 $OPT -w $INC $ZTINC" "$f"
done

compile() {
    IFS=$'\t' read -r compiler flags src obj <<< "$1"
    # an object newer than its source and than every header is kept (headers are few enough to check them all)
    if [[ -f "$obj" && "$obj" -nt "$src" && -z "$(find src third_party tools/build-linux-server.sh -newer "$obj" \( -name '*.h' -o -name '*.hpp' -o -name '*.inc' -o -name '*.sh' \) -print -quit)" ]]; then
        return 0
    fi
    echo "  $src"
    # shellcheck disable=SC2086
    $compiler $flags -c "$src" -o "$obj"
}
export -f compile
tr '\n' '\0' < "$list" | xargs -0 -P "$JOBS" -I{} bash -c 'compile "$1"' _ {}

"$CXX" -o "$OUT/coop-server" "${objs[@]}" -lssl -lcrypto -lpthread
echo "built $OUT/coop-server"

if [[ "${1:-}" == "--test" ]]; then
    # the test's clients: the shared code and the libraries, without the server's own objects
    lib=()
    for o in "${objs[@]}"; do [[ "$o" == *obj/src_server_* ]] || lib+=("$o"); done
    # shellcheck disable=SC2086
    "$CXX" -std=c++20 $OPT $WARN $DEFS $INC -o "$OUT/server-smoke" platform/linux/test/ServerSmoke.cpp "${lib[@]}" -lssl -lcrypto -lpthread
    dir=$(mktemp -d)
    port=$((20000 + RANDOM % 20000))
    mkdir -p "$dir/data"
    # no internet features: the test is the protocol on 127.0.0.1
    printf '[server]\ninternet = 0\n' > "$dir/server.ini"
    "$OUT/coop-server" --port "$port" --max 8 --config "$dir/server.ini" --data "$dir/data" < /dev/null > "$dir/out.txt" 2>&1 &
    server=$!
    sleep 1
    rc=0
    "$OUT/server-smoke" "$port" 8 || rc=$?
    kill -TERM "$server" 2>/dev/null || true
    wait "$server" 2>/dev/null || true
    [[ $rc == 0 ]] || { echo "--- the server's output"; cat "$dir/out.txt"; }
    rm -rf "$dir"
    exit $rc
fi
