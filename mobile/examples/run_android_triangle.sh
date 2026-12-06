#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")/.."
exec bash tools/android_apk.sh \
    --name triangle_mobile \
    --package com.mugfx.triangle_mobile \
    --label "vk_mobile Triangle" \
    --manifest examples/AndroidManifest.xml \
    --src examples/android_triangle.c \
    --shaders examples/triangle.vert \
    --shaders examples/triangle.frag \
    --pipeline-cache-file \
    --validation \
    --run \
    "$@"
