#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

glslangValidator -V examples/triangle.vert -o "$tmp/vs.spv" >/dev/null
glslangValidator -V examples/triangle.frag -o "$tmp/fs.spv" >/dev/null

cc -O2 -g -std=c11 -Wall -Wextra -Werror \
    -I. -I../desktop/external/vulkan/include -I../mu_lib \
    vk_mobile.c fg_mobile.c examples/triangle.c \
    -o "$tmp/triangle_mobile" -lvulkan -lglfw -lm

VK_LAYER_VALIDATE_SYNC=1 \
    "$tmp/triangle_mobile" "$tmp/vs.spv" "$tmp/fs.spv" --validation --frames "${1:-10}"
