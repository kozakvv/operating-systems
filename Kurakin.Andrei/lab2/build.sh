#!/usr/bin/env bash
set -euo pipefail

PROJECT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$(mktemp -d "${TMPDIR:-/tmp}/chat-build.XXXXXX")"
trap 'rm -rf -- "$BUILD_DIR"' EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

if [[ "${CHAT_CONSOLE_ONLY:-0}" == "1" ]]; then
    CONSOLE_FLAG=ON
else
    CONSOLE_FLAG=OFF
fi

cmake_args=(-S "$PROJECT_DIR" -B "$BUILD_DIR" -G "Unix Makefiles"
    -DCMAKE_BUILD_TYPE=Release
    -DCHAT_CONSOLE_ONLY="$CONSOLE_FLAG")
if [[ -n "${QT_DIR:-}" ]]; then
    cmake_args+=("-DCMAKE_PREFIX_PATH=$QT_DIR")
fi
cmake "${cmake_args[@]}" "$@"
cmake --build "$BUILD_DIR" --parallel "${JOBS:-2}"
for program in "$BUILD_DIR"/bin/host_* "$BUILD_DIR"/bin/client_* \
               "$BUILD_DIR"/bin/test_chat "$BUILD_DIR"/bin/stress_chat \
               "$BUILD_DIR"/bin/test_protocol "$BUILD_DIR"/bin/test_gui; do
    if [[ -f "$program" ]]; then
        install -m 755 "$program" "$PROJECT_DIR/"
    fi
done
printf 'Build completed successfully: host/client mq, fifo, sock, and C++ tests\n'
