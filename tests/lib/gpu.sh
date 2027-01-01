#!/bin/bash
#
# Helpers for the tests that move file data through GPU memory ("--gpuids",
# "--gpudirect").
#
# Source this after lib/testlib.sh:
#   source "$ELBENCHO_TEST_LIB/gpu.sh" || exit 1

# require_gpu
# Skips the whole test script without a GPU build or without a GPU. Otherwise
# sets, for the GPU vendor of the build (CUDA or HIP):
#   GPU_ID                 the GPU to use for "--gpuids"
#   GPUFILE_FEATURE        build feature name of the GPU-direct file API
#   GPUFILE_READ_OP        operations log name of its synchronous read
#   GPUFILE_BATCH_READ_OP  operations log name of its asynchronous read
# The vendor's management tool lists the GPU (nvidia-smi for CUDA, amd-smi for
# HIP); ELBENCHO_TEST_GPU_ID names it where that tool is missing.
require_gpu()
{
    local gpu_tool

    if has_build_feature cuda; then
        GPUFILE_FEATURE="cufile/gds"
        GPUFILE_READ_OP="cuFileRead"
        GPUFILE_BATCH_READ_OP="cuFileBatchRead"
        GPU_ID="${ELBENCHO_TEST_GPU_ID:-$(nvidia-smi --query-gpu=index --format=csv,noheader 2>/dev/null | head -n1)}"
        gpu_tool="nvidia-smi"
    elif has_build_feature hip; then
        GPUFILE_FEATURE="hipfile"
        GPUFILE_READ_OP="hipFileRead"
        GPUFILE_BATCH_READ_OP="hipFileBatchRead"
        GPU_ID="${ELBENCHO_TEST_GPU_ID:-$(amd-smi list --csv 2>/dev/null | awk -F, 'NR == 2 { print $1 }')}"
        gpu_tool="amd-smi"
    else
        tap_skip_all "elbencho was built without GPU support (CUDA/HIP)"
    fi

    if [ -z "$GPU_ID" ]; then
        tap_skip_all "no GPU found on this host ($gpu_tool; set ELBENCHO_TEST_GPU_ID)"
    fi
}
