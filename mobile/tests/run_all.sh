#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
bash tests/run_compute_indirect.sh
bash tests/run_runtime_cache.sh
bash tests/run_pipeline_cache_file.sh
bash tests/run_memory_stats.sh
bash tests/run_runtime_cache_frames.sh
bash tests/run_async_profile.sh
bash tests/run_async_upload.sh
bash tests/run_async_upload_frames.sh
bash tests/run_frame_graphics.sh
bash tests/run_multisplit.sh
bash tests/run_android_ycbcr_fake.sh
