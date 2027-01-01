// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_GPU_GPUVERIFIER_H_
#define TOOLKITS_GPU_GPUVERIFIER_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "toolkits/gpu/GpuTk.h"

/* The runtime compilers NVRTC and hiprtc differ only in their prefix and in the name of the
   compiled code, see GpuTk.h for the same approach. (Loading and launching the compiled code goes
   through the GPU runtime's library calls, which GPURT() of GpuTk.h covers.) */
#if defined(GPUVERIFY_SUPPORT) && defined(CUDA_SUPPORT)
    #include <nvrtc.h>
    #define GPURTC(name)            nvrtc##name
    #define GPURTC_SUCCESS          NVRTC_SUCCESS
    #define GPURTC_GET_CODE_SIZE    nvrtcGetPTXSize
    #define GPURTC_GET_CODE         nvrtcGetPTX
#elif defined(GPUVERIFY_SUPPORT) && defined(HIP_SUPPORT)
    #include <hip/hiprtc.h>
    #define GPURTC(name)            hiprtc##name
    #define GPURTC_SUCCESS          HIPRTC_SUCCESS
    #define GPURTC_GET_CODE_SIZE    hiprtcGetCodeSize
    #define GPURTC_GET_CODE         hiprtcGetCode
#endif

#define GPUVERIFY_NOT_BUILT_MSG "Data verification in GPU memory requested, but this executable " \
                                "was built without support for it (NVRTC/hiprtc)."

#define GPUVERIFY_WORD_SIZE     sizeof(uint64_t) // the kernels work on 64-bit words
#define GPUVERIFY_THREADS       256 // GPU threads per block of a kernel launch

/* One GPU thread per 64-bit word of the buffer. The check kernels only raise a flag, the caller
   finds the exact mismatch on the CPU then. */
#define GPUVERIFY_KERNELS_SRC R"(
typedef unsigned long long u64;

#define WORD_IDX    (blockIdx.x * (u64)blockDim.x + threadIdx.x)

extern "C" __global__ void fillOffsets(u64* buf, u64 numWords, u64 base)
{
    u64 i = WORD_IDX;
    if(i < numWords)
        buf[i] = base + (i * 8);
}

extern "C" __global__ void checkOffsets(const u64* buf, u64 numWords, u64 base, u64* flag)
{
    u64 i = WORD_IDX;
    if( (i < numWords) && (buf[i] != base + (i * 8) ) )
        *flag = 1;
}

extern "C" __global__ void fillTiles(u64* buf, u64 numWords, u64 wordsPerTile, const u64* tiles)
{
    u64 i = WORD_IDX;
    if(i < numWords)
        buf[i] = tiles[i / wordsPerTile];
}

extern "C" __global__ void checkTiles(const u64* buf, u64 numWords, u64 wordsPerTile,
    const u64* tiles, const u64* doCheck, u64* flag)
{
    u64 i = WORD_IDX;
    if( (i < numWords) && doCheck[i / wordsPerTile] && (buf[i] != tiles[i / wordsPerTile] ) )
        *flag = 1;
}
)"

/**
 * Per-thread filling and checking of elbencho's data verification patterns directly in GPU
 * memory, so that a GPU-direct I/O buffer does not have to be copied from or to host memory.
 *
 * There are two patterns, both made of 64-bit words: "offsets" (each word is its own file offset
 * plus a salt, see "--verify") and "tiles" (the buffer is a sequence of equal-sized tiles, each a
 * repeated 64-bit value given by the caller, see "--journaldir").
 *
 * The kernels are compiled at runtime from GPUVERIFY_KERNELS_SRC (NVRTC or hiprtc), once per
 * process. Every call waits for its kernel, so the buffer is ready for file I/O on return.
 * Kernels and copies run on a stream of their own, so threads sharing a GPU don't wait for each
 * other.
 * Buffer lengths and file offsets have to be multiples of GPUVERIFY_WORD_SIZE.
 */
class GpuVerifier
{
    public:
        static bool isBuilt()
        {
#ifdef GPUVERIFY_SUPPORT
            return true;
#else
            return false;
#endif
        }

        /**
         * Call on the GPU selected via GpuTk::setDevice().
         *
         * @param maxNumTiles max number of tiles per buffer for fillTiles() and checkTiles().
         * @param gpuID only for the error messages.
         */
        template <class EXCEPTION>
        void init(size_t maxNumTiles, int gpuID)
        {
#ifdef GPUVERIFY_SUPPORT
            std::string compileErr;
            const std::string& code = getCompiledCode(compileErr);

            if(code.empty() )
                throw EXCEPTION("Compiling the GPU data verification kernels failed. " +
                    compileErr);

            this->gpuID = gpuID;

            checkRes<EXCEPTION>(GPURT(StreamCreate)(&stream), "creating the stream");

            checkRes<EXCEPTION>(GPURT(LibraryLoadData)(&library, code.data(), NULL, NULL, 0,
                NULL, NULL, 0), "loading the kernels");

            checkRes<EXCEPTION>(GPURT(LibraryGetKernel)(&kernelFillOffsets, library,
                "fillOffsets"), "getting fillOffsets");
            checkRes<EXCEPTION>(GPURT(LibraryGetKernel)(&kernelCheckOffsets, library,
                "checkOffsets"), "getting checkOffsets");
            checkRes<EXCEPTION>(GPURT(LibraryGetKernel)(&kernelFillTiles, library,
                "fillTiles"), "getting fillTiles");
            checkRes<EXCEPTION>(GPURT(LibraryGetKernel)(&kernelCheckTiles, library,
                "checkTiles"), "getting checkTiles");

            // scratch: the flag word, then the tile values, then the per-tile check switches
            scratch.assign(1 + (2 * maxNumTiles), 0);
            gpuScratch = (uint64_t*)GpuTk::malloc<EXCEPTION>(
                scratch.size() * sizeof(uint64_t), gpuID);
            gpuTiles = gpuScratch + 1;
            gpuDoCheck = gpuTiles + maxNumTiles;
#else
            throw EXCEPTION(GPUVERIFY_NOT_BUILT_MSG);
#endif
        }

        /**
         * Counterpart to init(). Safe to call multiple times or without init().
         */
        void uninit()
        {
#ifdef GPUVERIFY_SUPPORT
            if(!gpuScratch)
                return;

            GpuTk::free(gpuScratch);
            gpuScratch = NULL;

            (void)GPURT(LibraryUnload)(library);
            (void)GPURT(StreamDestroy)(stream);
#endif
        }

        /**
         * Fill the buffer with the "offsets" pattern: each word is its file offset plus salt.
         *
         * @param fileOffset file offset of the start of gpuBuf.
         */
        template <class EXCEPTION>
        void fillOffsets(void* gpuBuf, size_t len, uint64_t fileOffset, uint64_t salt)
        {
#ifdef GPUVERIFY_SUPPORT
            uint64_t numWords = len / GPUVERIFY_WORD_SIZE;
            uint64_t base = fileOffset + salt;
            void* params[] = { &gpuBuf, &numWords, &base };

            launch<EXCEPTION>(kernelFillOffsets, numWords, params);
            sync<EXCEPTION>();
#endif
        }

        /**
         * Check the buffer against the "offsets" pattern.
         *
         * @return false if the buffer does not match the pattern.
         */
        template <class EXCEPTION>
        bool checkOffsets(void* gpuBuf, size_t len, uint64_t fileOffset, uint64_t salt)
        {
#ifdef GPUVERIFY_SUPPORT
            uint64_t numWords = len / GPUVERIFY_WORD_SIZE;
            uint64_t base = fileOffset + salt;
            void* params[] = { &gpuBuf, &numWords, &base, &gpuScratch };

            uploadScratch<EXCEPTION>(0);
            launch<EXCEPTION>(kernelCheckOffsets, numWords, params);

            return !downloadFlag<EXCEPTION>();
#else
            return true;
#endif
        }

        /**
         * Fill the buffer with the "tiles" pattern: tile i of the buffer is tiles[i] repeated.
         *
         * @param tileSize size of each tile in bytes.
         * @param tiles one value for each tile of the buffer.
         */
        template <class EXCEPTION>
        void fillTiles(void* gpuBuf, size_t len, size_t tileSize, const uint64_t* tiles)
        {
#ifdef GPUVERIFY_SUPPORT
            uint64_t numWords = len / GPUVERIFY_WORD_SIZE;
            uint64_t wordsPerTile = tileSize / GPUVERIFY_WORD_SIZE;
            size_t numTiles = (len + tileSize - 1) / tileSize;
            void* params[] = { &gpuBuf, &numWords, &wordsPerTile, &gpuTiles };

            for(size_t i = 0; i < numTiles; i++)
                scratch[1 + i] = tiles[i];

            uploadScratch<EXCEPTION>(numTiles);
            launch<EXCEPTION>(kernelFillTiles, numWords, params);
            sync<EXCEPTION>();
#endif
        }

        /**
         * Check the buffer against the "tiles" pattern.
         *
         * @param doCheck one value for each tile of the buffer, 0 to accept any tile content.
         * @return false if the buffer does not match the pattern.
         */
        template <class EXCEPTION>
        bool checkTiles(void* gpuBuf, size_t len, size_t tileSize, const uint64_t* tiles,
            const uint8_t* doCheck)
        {
#ifdef GPUVERIFY_SUPPORT
            uint64_t numWords = len / GPUVERIFY_WORD_SIZE;
            uint64_t wordsPerTile = tileSize / GPUVERIFY_WORD_SIZE;
            size_t numTiles = (len + tileSize - 1) / tileSize;
            size_t maxNumTiles = (scratch.size() - 1) / 2;
            void* params[] =
                { &gpuBuf, &numWords, &wordsPerTile, &gpuTiles, &gpuDoCheck, &gpuScratch };

            for(size_t i = 0; i < numTiles; i++)
            {
                scratch[1 + i] = tiles[i];
                scratch[1 + maxNumTiles + i] = doCheck[i];
            }

            uploadScratch<EXCEPTION>(maxNumTiles + numTiles);
            launch<EXCEPTION>(kernelCheckTiles, numWords, params);

            return !downloadFlag<EXCEPTION>();
#else
            return true;
#endif
        }

    private:
#ifdef GPUVERIFY_SUPPORT
        int gpuID{0};
        GpuStream_t stream{NULL}; // for the kernels and the scratch copies
        GPURT(Library_t) library{};
        GPURT(Kernel_t) kernelFillOffsets{};
        GPURT(Kernel_t) kernelCheckOffsets{};
        GPURT(Kernel_t) kernelFillTiles{};
        GPURT(Kernel_t) kernelCheckTiles{};
        std::vector<uint64_t> scratch; // host copy of gpuScratch, see init() for the layout
        uint64_t* gpuScratch{NULL}; // GPU memory; the first word is the mismatch flag
        uint64_t* gpuTiles{NULL}; // within gpuScratch
        uint64_t* gpuDoCheck{NULL}; // within gpuScratch

        /**
         * Compile the kernels on first call. The result is shared by all threads.
         *
         * @return the compiled code for GPURT(LibraryLoadData), empty on error.
         */
        static const std::string& getCompiledCode(std::string& outErr)
        {
            static std::mutex mutex;
            static std::string code;

            const std::lock_guard<std::mutex> lock(mutex);

            if(!code.empty() )
                return code;

            GPURTC(Program) prog;

            if(GPURTC(CreateProgram)(&prog, GPUVERIFY_KERNELS_SRC, "elbencho_gpuverify", 0,
                NULL, NULL) != GPURTC_SUCCESS)
            {
                outErr = "Creating the program failed.";
                return code;
            }

            size_t codeSize = 0;

            if( (GPURTC(CompileProgram)(prog, 0, NULL) != GPURTC_SUCCESS) ||
                (GPURTC_GET_CODE_SIZE(prog, &codeSize) != GPURTC_SUCCESS) )
            {
                size_t logSize = 0;
                GPURTC(GetProgramLogSize)(prog, &logSize);

                std::string log(logSize, '\0');
                GPURTC(GetProgramLog)(prog, &log[0] );

                outErr = "Compiler log: " + log;
            }
            else
            {
                code.resize(codeSize);
                GPURTC_GET_CODE(prog, &code[0] );
            }

            GPURTC(DestroyProgram)(&prog);

            return code;
        }

        template <class EXCEPTION>
        void checkRes(GPURT(Error_t) res, const char* action)
        {
            IF_UNLIKELY(res != GPURT(Success) )
                throw EXCEPTION(std::string("GPU data verification failed at ") + action + ". "
                    "GPU ID: " + std::to_string(gpuID) + "; "
                    GPU_VENDOR_NAME " Error: " + GPURT(GetErrorString)(res) );
        }

        template <class EXCEPTION>
        void launch(GPURT(Kernel_t) kernel, uint64_t numWords, void** params)
        {
            unsigned numBlocks = (numWords + GPUVERIFY_THREADS - 1) / GPUVERIFY_THREADS;

            IF_UNLIKELY(!numBlocks)
                return; // empty buffer

            checkRes<EXCEPTION>(GPURT(LaunchKernel)(kernel, dim3(numBlocks),
                dim3(GPUVERIFY_THREADS), params, 0, stream), "launching a kernel");
        }

        /**
         * Wait until the kernels and copies queued on the stream are done.
         */
        template <class EXCEPTION>
        void sync()
        {
            checkRes<EXCEPTION>(GPURT(StreamSynchronize)(stream), "waiting for a kernel");
        }

        /**
         * Clear the flag on the GPU and upload the given number of scratch words after it
         * (queued on the stream, so ordered before the following kernel).
         */
        template <class EXCEPTION>
        void uploadScratch(size_t numWordsAfterFlag)
        {
            scratch[0] = 0;

            GpuTk::memcpyHostToGpuAsync<EXCEPTION>(gpuScratch, scratch.data(),
                (1 + numWordsAfterFlag) * sizeof(uint64_t), stream, gpuID);
        }

        /**
         * @return the flag word from the GPU, after waiting for the kernel that might set it.
         */
        template <class EXCEPTION>
        uint64_t downloadFlag()
        {
            uint64_t flag;

            checkRes<EXCEPTION>(GPURT(MemcpyAsync)(&flag, gpuScratch, sizeof(flag),
                GPURT(MemcpyDeviceToHost), stream), "reading the result");
            sync<EXCEPTION>();

            return flag;
        }
#endif // GPUVERIFY_SUPPORT
};

#endif /* TOOLKITS_GPU_GPUVERIFIER_H_ */
