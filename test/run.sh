#!/bin/sh
# Builds and runs the host test. CXX defaults to c++, e.g. CXX="python -m ziglang c++" works too.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/gateway_test"
${CXX:-c++} -std=c++20 -Wall -Wextra -Werror -fsanitize=undefined -D_GLIBCXX_ASSERTIONS -U_LIBCPP_HARDENING_MODE -D_LIBCPP_HARDENING_MODE=_LIBCPP_HARDENING_MODE_EXTENSIVE -Icomponents/gateway/include \
  components/gateway/src/*.cpp test/test_gateway.cpp -o "$out"
"$out"
