#!/bin/sh
# Builds and runs the host test. CXX defaults to c++, e.g. CXX="python -m ziglang c++" works too.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/gateway_test"
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=undefined -Icomponents/gateway/include \
  components/gateway/src/*.cpp test/test_gateway.cpp -o "$out"
"$out"
