// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef WORKERS_LOCALWORKER_H_
#define WORKERS_LOCALWORKER_H_

#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "Common.h"
#include "modes/mpiio/MpiIoMode.h"
#include "modes/netbench/NetBenchMode.h"
#include "modes/s3/S3Mode.h"
#include "toolkits/asyncio/AsyncIOCompletion.h"
#include "toolkits/asyncio/IoUringEngine.h"
#include "toolkits/asyncio/LibAioEngine.h"
#include "toolkits/gpu/GpuFileBatchEngine.h"
#include "toolkits/gpu/GpuFileHandleData.h"
#include "toolkits/gpu/GpuRandGen.h"
#include "toolkits/gpu/GpuVerifier.h"
#include "toolkits/Journal.h"
#include "toolkits/offsetgen/OffsetGenerator.h"
#include "toolkits/offsetgen/OffsetGenRandomAlignedFullCoverageV2.h"
#include "toolkits/OpsLogger.h"
#include "toolkits/random/RandAlgoInterface.h"
#include "toolkits/RateLimiter.h"
#include "toolkits/RateLimiterRWMixThreads.h"
#include "toolkits/winio/WinIO.h"
#include "Worker.h"

#ifdef HDFS_SUPPORT
	#include <hdfs.h>
#endif

#ifdef SPDK_SUPPORT
    #include "toolkits/spdk/SpdkNvmeClient.h"
#endif

#define PATH_BUF_LEN                    64
#define INTERRUPTION_CHECK_INTERVAL     128

// delaration for function typedefs below
class LocalWorker;

/**
 * {pread,pwrite}Wrapper (as in "man 2 pread") or gpuFile{Read,Write}Wrapper.
 *
 * @fileHandleIdx is index of LocalWorker::fileHandles.*VecPtr.
 */
typedef ssize_t (LocalWorker::*POSITIONAL_RW)(size_t fileHandleIdx, void* buf, size_t nbytes,
	off_t offset);

// function pointer for GPU memcpy before write or after read
typedef void (LocalWorker::*GPU_MEMCPY_RW)(void* hostIOBuf, void* gpuIOBuf, size_t count);

// function pointer for sync or async IO
typedef int64_t (LocalWorker::*RW_BLOCKSIZED)();

// function pointer for GPU-direct file handle register
typedef void (LocalWorker::*GPUFILE_HANDLE_REGISTER)(int fd, GpuFileHandleData& handleData);

// function pointer for GPU-direct file handle deregister
typedef void (LocalWorker::*GPUFILE_HANDLE_DEREGISTER)(GpuFileHandleData& handleData);

// preWriteIntegrityCheckFillBuf/postReadIntegrityCheckVerifyBuf
typedef void (LocalWorker::*BLOCK_MODIFIER)(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
	off_t fileOffset);

// preRWRateLimiter
typedef bool (LocalWorker::*RW_RATE_LIMITER)(size_t rwSize,
    std::atomic_bool& isInterruptionRequested);


/**
 * Each worker represents a single thread performing local I/O.
 */
class LocalWorker : public Worker
{
    friend class MpiIoMode;
    friend class NetBenchMode;
    friend class S3Mode;
    friend class WinIO;

	public:
		explicit LocalWorker(WorkersSharedData* workersSharedData, size_t workerRank);
		~LocalWorker();

		virtual void cleanupAfterPhaseDone() override;

	protected:
		virtual void run() override;
		virtual void cleanup() override;

	private:
		BufferVec ioBufVec; // host buffers used for block-sized read/write (count matches iodepth)

		BufferVec gpuIOBufVec; // gpu memory buffers for read/write (count matches iodepth)
        BufferVec gpuIOBufAllocVec; // the allocations that contain the gpuIOBufVec buffers

		struct
		{
			IntVec threadFDVec; // separate open files in file/bdev mode (progArgs::useNoFDSharing)
			GpuFileHandleDataVec threadGpuFileHandleDataVec; /* separate GPU-direct file handles
															(progArgs::useNoFDSharing) */

            IntVec fdVec; /* don't use directly, use fdVecPtr instead; fd of current file in dir
                mode and seq(!) file/bdev mode; use fdVecPtr instead because it's always valid
                independent of mode */
			const IntVec* fdVecPtr{NULL}; /* for funcPositionalRW; fdVec in dir mode,
				progArgs fdVec in file/bdev mode */
			ssize_t errorFDVecIdx{-1}; // set by low-level funcs to "!=-1" where no path available

			GpuFileHandleDataVec gpuFileHandleDataVec; // GPU-direct file handle for current file in dir mode
			GpuFileHandleDataPtrVec gpuFileHandleDataPtrVec; /* for funcPositionalRW; number of
				elements corresponds to num elems in fdVecPtr target */

			BufferVec mmapVec; /* pointers to mmap regions if user selected mmap IO; number of
				entries and their order matches fdVec */

            std::vector<Journal*> journalPtrVec; /* for the journaled I/O path; number of elements
                and their order corresponds to num elems in fdVecPtr target, so it can be indexed
                the same way. empty if journaling is disabled. */
		} fileHandles;

		RateLimiter rateLimiter; // for r/w rate limit per sec if set by user
		RateLimiterRWMixThreads rateLimiterRWMixThreads; // for r/w threads rate balance if set

		uint64_t numIOPSSubmitted{0}; // internal sequential counter, not reset between phases

		// phase-dependent variables
		BenchPhase benchPhase{BenchPhase_IDLE};

		// phase-dependent function & offsetGen pointers
		RW_BLOCKSIZED funcRWBlockSized; // pointer to sync or async read/write
		POSITIONAL_RW funcPositionalWrite; // pwrite, GpuFileTk::write for sync write
		POSITIONAL_RW funcPositionalRead; // pread, GpuFileTk::read for sync read
		BLOCK_MODIFIER funcPreWriteBlockModifier; // mod block buf before write (e.g. integrity chk)
		BLOCK_MODIFIER funcPostReadBlockChecker; // check block buf post read (e.g. integrity check)
		GPU_MEMCPY_RW funcPreWriteGpuMemcpy; // copy from GPU memory
		GPU_MEMCPY_RW funcPostReadGpuMemcpy; // copy to GPU memory
		GPUFILE_HANDLE_REGISTER funcGpuFileHandleReg; // GPU-direct file handle register
		GPUFILE_HANDLE_DEREGISTER funcGpuFileHandleDereg; // GPU-direct file handle deregister
		RW_RATE_LIMITER funcRWRateLimiter; // limit per-thread read or write throughput
		std::unique_ptr<OffsetGenerator> rwOffsetGen; // r/w offset gen for phase-dependent funcs
		std::unique_ptr<RandAlgoInterface> randOffsetAlgo; // for random offsets
		std::unique_ptr<RandAlgoInterface> randBlockVarAlgo; // for random block contents variance
		std::unique_ptr<RandAlgoInterface> randBlockVarReseed; // reseed for golden prime block var

		PathStore customTreeDirs; // non-shared dirs for custom tree mode
		PathStore customTreeFiles; // non-shared and shared files for custom tree mode

        /* per-slot state of the async I/O engines, sized once in initAsyncIOSlots() and reused
            across calls, so the hot I/O path does no allocation. (sizing once is valid because
            progArgs::ioDepth is fixed for the whole run.) asyncFreeSlots gets re-seeded per
            engine call by resetAsyncIOSlots(); the two spdk vecs don't need that, because each
            slot's entry is written at submission before it is read at completion. */

        std::vector<size_t> asyncFreeSlots; // stack of slots that have no I/O in flight
        std::vector<uint8_t> asyncIsReadVec; // per slot: was this a read? (spdk engine)
        std::vector<uint8_t> asyncIsRWMixReadVec; // per slot: count as rwmix read? (spdk engine)

        // per in-flight I/O of asyncBlockSized(): written at submission, read at completion
        struct AsyncSlot
        {
            int fd;
            uint64_t offset;
            size_t len;
            std::chrono::steady_clock::time_point startT; // min() if the rate limiter had to wait
            bool isRead;
            bool isRWMixRead; // a read within a write phase, counted in the rwmix read stats
        };

        std::vector<AsyncSlot> asyncSlots; // one per slot (asyncBlockSized engines)

        /* the engines of asyncBlockSized(). only the one that the run uses gets initialized in
            initAsyncIOEngine(), all are uninitialized in cleanup(). */
        LibAioEngine libAioEngine;
        IoUringEngine ioUringEngine;
        GpuFileBatchEngine gpuFileBatchEngine;

        // journaled data verification (see progArgs::isJournalingEnabled() / "--journaldir")

        char* journalVerifyBuf{nullptr}; // per-thread scratch buf for postReadJournalVerifyBuf()

        std::vector<JournalBlockIO> journalIOSlots; /* one per in-flight I/O (i.e. iodepth many);
            reused across I/Os, so the journaled hot path does no allocation. empty if journaling
            is disabled. */

        // result of one submission attempt in the async I/O engines
        enum SubmitRes
        {
            SubmitRes_SUBMITTED, // request submitted, slot is busy now
            SubmitRes_SKIPPED, /* journal decided this block needs no I/O at all, so the slot is
                                  still free (see JournalBlockIO::ACTION_SKIP) */
            SubmitRes_DEFERRED, /* journal locks are held for another in-flight I/O of this
                                   thread, so this draw is kept for a later retry (see
                                   JournalBlockIO::ACTION_DEFER) */
        };

        /* A draw that was made but could not be submitted yet, so it can be retried later
            without drawing again (which would silently skip an offset). */
        struct JournalPendingDraw
        {
            bool isValid{false};
            uint64_t rwOffsetGenNext{0};
            size_t blockSize{0};
        };

        JournalPendingDraw journalPendingDraw; /* There is deliberately only this single one per
            worker, and while it is valid the async engines must not draw anything new: a draw's
            block size is clamped to what the offset generator has left at draw time, and the
            generator only learns about it in addBytesSubmitted() at submission time. So with
            more than one draw outstanding, they would consume the same remaining bytes twice and
            submitting the second one would underflow the generator's remaining amount, which
            makes the phase never end. Re-invalidated per engine call by resetAsyncIOSlots(). */

        size_t journalNumGuardsHeld{0}; /* number of journalIOSlots currently holding a journal
            guard, i.e. the number of this thread's journaled I/Os in flight. a thread may only
            wait for journal locks while this is 0; see JournalBlockIO::begin(). */

        const JournalBlockIO* activeJournalIO{nullptr}; /* the slot of the I/O that the journal
            helpers below currently apply to. Set by journalBeginIO(), i.e. as soon as the journal
            has decided the I/O, and re-pointed at the completing slot before the post-read
            processing in the async engines. This is how preWriteJournalFillBuf()/
            postReadJournalVerifyBuf() reach their journal and generations, without widening the
            BLOCK_MODIFIER signature. */

        int gpuID{-1}; // GPU ID for this worker, initialized in allocGPUIOBuffer
        GpuRandGen gpuRandGen; // for preWriteBufRandRefillGpu, initialized in allocGPUIOBuffer

        // data verification in GPU memory for the GPU-direct file API ("--verify"/"--journaldir")
        GpuVerifier gpuVerifier; // initialized in allocGPUIOBuffer if verifyOnGpu
        bool verifyOnGpu{false}; // true to fill & check the GPU bufs without a host copy
        UInt64Vec journalTilesVec; // per journal block of an I/O, for the gpuVerifier

#ifdef HDFS_SUPPORT
		hdfsFS hdfsFSHandle{NULL}; // currently referenced hdfs instance
		hdfsFile hdfsFileHandle{NULL}; // currently open file on hdfs
#endif

#ifdef SPDK_SUPPORT
        struct
        { // init in initSpdk() for sync and async read/write functions
            SpdkNvmeClient spdkClient;
            uint32_t sectorSize;
            std::vector<std::unique_ptr<SpdkNvmeClient::IoContext>> ioContextVec; /* preallocated
                per-slot IoContexts for spdkAioBlockSized(), avoiding per-I/O allocation; can't be
                a plain vector<IoContext> because IoContext contains a std::atomic and is thus
                neither copyable nor movable */
            std::vector<std::chrono::steady_clock::time_point> ioStartTimeVec; /* like
                AsyncSlot::startT above, indexed the same way as ioContextVec */
            std::vector<SpdkNvmeClient::IoContext*> completedVec; /* for outCompleted argument of
                SpdkNvmeClient::waitForCompletions() */
        } spdkContext;
#endif // SPDK_SUPPORT

		OpsLogger opsLog; // logger for IO operations

        S3Mode s3Mode; // s3 benchmark mode (works on this worker's buffers & stats)
        NetBenchMode netBench; // network benchmark mode (works on this worker's stats)
        MpiIoMode mpiIo; // MPI-IO benchmark mode (works on this worker's buffers & stats)
        WinIO winIO; // native windows I/O path for files & bdevs (cygwin builds only)


		static void bufFill(char* buf, uint64_t fillValue, size_t bufLen);

		void preparePhase();
		void finishPhase();

        void initAsyncIOEngine();
        void uninitAsyncIOEngines();
		void initHDFS();
		void uninitHDFS();
        void initSpdk();
        void uninitSpdk();
		void initThreadFDVec();
		void uninitThreadFDVec();
		void initThreadGpuFileHandleDataVec();
		void uninitThreadGpuFileHandleDataVec();
		void initThreadMmapVec();
		void uninitThreadMmapVec();
		void initThreadPhaseVars();
		void initPhaseFileHandleVecs();
		void initPhaseRWOffsetGen();
		void nullifyPhaseFunctionPointers();
		void initPhaseFunctionPointers(bool isFirstPassOfPhase);

		void allocIOBuffer();
		void allocGPUIOBuffer();
        void initGpuVerifier();
        void initAsyncIOSlots();
        void resetAsyncIOSlots();
		void prepareCustomTreePathStores();

		int64_t rwBlockSized();
        template <class ENGINE>
        int64_t asyncBlockSized(ENGINE& engine);
		int64_t aioBlockSized();
        int64_t ioUringBlockSized();
        int64_t gpuFileBatchBlockSized();
#ifdef SPDK_SUPPORT
        int64_t spdkAioBlockSized();
#endif // SPDK_SUPPORT
		void calcFileIdxAndOffsetStriped(const uint64_t rwOffsetGenNext,
            const uint64_t fileSize, const uint64_t fileOffsetBase, const bool isSingleFile,
		    size_t& outFileIdx, uint64_t& outFileOffset);

		void dirModeIterateDirs();
		void dirModeIterateCustomDirs();
		void dirModeIterateFiles();
		void dirModeIterateCustomFiles();

		void fileModeIterateFilesRand();
		void fileModeIterateFilesSeq();
		void fileModeDeleteFiles();
		std::string fileModeLogPathFromFileHandlesErr();

		void hdfsDirModeIterateDirs();
		void hdfsDirModeIterateFiles();

		void anyModeSync();
		void anyModeDropCaches();

		int getDirModeOpenFlags(BenchPhase benchPhase);
		int dirModeOpenAndPrepFile(BenchPhase benchPhase, const IntVec& pathFDs,
            unsigned pathFDsIndex, const char* relativePath, int openFlags, uint64_t fileLen,
            uint64_t preallocOffset);
        void dirModeStatInline(const std::string& path);
        void dirModeCloseFile(const std::string& path, bool throwOnError);

		// for phase function pointers...

		void noOpGpuMemcpy(void* hostIOBuf, void* gpuIOBuf, size_t count);
		void gpuMemcpyGpuToHost(void* hostIOBuf, void* gpuIOBuf, size_t count);
		void gpuMemcpyHostToGpu(void* hostIOBuf, void* gpuIOBuf, size_t count);

		void noOpGpuFileHandleReg(int fd, GpuFileHandleData& handleData);
		void noOpGpuFileHandleDereg(GpuFileHandleData& handleData);
		void dirModeGpuFileHandleReg(int fd, GpuFileHandleData& handleData);
		void dirModeGpuFileHandleDereg(GpuFileHandleData& handleData);

        ssize_t preadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t pwriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t pwriteAndReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t pwriteRWMixWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t gpuFileReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t gpuFileWriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t gpuFileWriteAndReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes,
            off_t offset);
        ssize_t hdfsReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t hdfsWriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t mmapReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t mmapWriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t mpiioWriteAndReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes,
            off_t offset);
        // forwarders to the MPI-IO mode (as the function pointers need members)
        ssize_t mpiioReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset)
            { return mpiIo.readAt(fileHandleIdx, buf, nbytes, offset); }
        ssize_t mpiioWriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset)
            { return mpiIo.writeAt(fileHandleIdx, buf, nbytes, offset); }
        ssize_t spdkReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t spdkWriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);
        ssize_t spdkWriteAndReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes,
            off_t offset);
        ssize_t spdkWriteRWMixWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset);

#ifdef CYGWIN_SUPPORT
        // forwarders to the native windows I/O path (as the function pointers need members)
        ssize_t winPreadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset)
            { return winIO.pread(fileHandleIdx, buf, nbytes, offset); }
        ssize_t winPwriteWrapper(size_t fileHandleIdx, void* buf, size_t nbytes, off_t offset)
            { return winIO.pwrite(fileHandleIdx, buf, nbytes, offset); }
        ssize_t winPwriteAndReadWrapper(size_t fileHandleIdx, void* buf, size_t nbytes,
            off_t offset)
            { return winIO.pwriteAndRead(fileHandleIdx, buf, nbytes, offset); }
        int64_t winAioBlockSized()
            { return winIO.aioBlockSized(); }
#endif // CYGWIN_SUPPORT

		void noOpIntegrityCheck(char* hostIOBuf, char* gpuIOBuf, size_t bufLen, off_t fileOffset);
		void preWriteIntegrityCheckFillBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
			off_t fileOffset);
		void postReadIntegrityCheckVerifyBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
			off_t fileOffset);
		void preWriteBufRandRefill(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
			off_t fileOffset);
		void preWriteBufRandRefillGpu(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
			off_t fileOffset);
        void preWriteBufRandRefillGpuSync(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);
        void preWriteIntegrityCheckFillGpuBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);
        void postReadIntegrityCheckVerifyGpuBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);

        static void journalFillTileBlock(char* buf, size_t len, off_t blockAlignedOffset,
            uint64_t journalSeed, uint8_t generation);
        void preWriteJournalFillBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);
        void postReadJournalVerifyBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);
        void journalCalcTiles(size_t bufLen, off_t fileOffset);
        void preWriteJournalFillGpuBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);
        void postReadJournalVerifyGpuBuf(char* hostIOBuf, char* gpuIOBuf, size_t bufLen,
            off_t fileOffset);

        JournalBlockIO::Intent journalGetIntent(unsigned rwMixReadPercent);
        JournalBlockIO::Action journalBeginIO(size_t slotIdx, size_t fileHandleIdx,
            uint64_t currentOffset, size_t ioLen, JournalBlockIO::Intent intent);
        void journalCommitIO(size_t slotIdx);
        void journalReleaseIO(size_t slotIdx);

        /**
         * Waits for the in-flight I/Os of an async engine when the I/O loop is left early (error
         * return, verification failure, interruption), because the loop's buffers and file
         * handles must not go away while the engine is still using them. Used as a scope guard
         * in asyncBlockSized(); no-op on the normal path, where nothing is in flight.
         */
        template <class ENGINE>
        struct AsyncIODrainer
        {
            ENGINE& engine;

            explicit AsyncIODrainer(ENGINE& engine) : engine(engine) {}

            ~AsyncIODrainer()
            {
                asyncIODrain(engine, ASYNCIO_DRAIN_MAX_SEC);
            }
        };

        /**
         * Releases every journal guard this worker might still hold. Used as a scope guard around
         * the I/O loops, so a thrown WorkerException (e.g. a verification failure) can't leave a
         * journal lock held and hang the other worker threads instead of ending the run.
         */
        struct JournalSlotsReleaser
        {
            LocalWorker& worker;

            explicit JournalSlotsReleaser(LocalWorker& worker) : worker(worker) {}

            ~JournalSlotsReleaser()
            {
                for(JournalBlockIO& slot : worker.journalIOSlots)
                    slot.release();

                worker.journalNumGuardsHeld = 0;
            }
        };

        bool noOpRateLimiter(size_t rwSize,
            std::atomic_bool& isInterruptionRequested);
        bool preRWRateLimiter(size_t rwSize,
            std::atomic_bool& isInterruptionRequested);
        bool preRWRateBalanceLimiterForReaders(size_t rwSize,
            std::atomic_bool& isInterruptionRequested);
        bool preRWRateBalanceLimiterForWriters(size_t rwSize,
            std::atomic_bool& isInterruptionRequested);

    public:
        // inliners

        /**
         * Called by ProgArgs to reset singleton members.
         */
        static void resetSingletons()
        {
            S3Mode::resetSingletons();
            NetBenchMode::resetSingletons();
        }

        // forwarders to the phase-dependent function pointers for the bench mode classes

        void preWriteBlockModifier(char* hostIOBuf, char* gpuIOBuf, size_t bufLen, off_t fileOffset)
            { ((*this).*funcPreWriteBlockModifier)(hostIOBuf, gpuIOBuf, bufLen, fileOffset); }
        void postReadBlockChecker(char* hostIOBuf, char* gpuIOBuf, size_t bufLen, off_t fileOffset)
            { ((*this).*funcPostReadBlockChecker)(hostIOBuf, gpuIOBuf, bufLen, fileOffset); }
        void preWriteGpuMemcpy(void* hostIOBuf, void* gpuIOBuf, size_t count)
            { ((*this).*funcPreWriteGpuMemcpy)(hostIOBuf, gpuIOBuf, count); }
        void postReadGpuMemcpy(void* hostIOBuf, void* gpuIOBuf, size_t count)
            { ((*this).*funcPostReadGpuMemcpy)(hostIOBuf, gpuIOBuf, count); }
        bool rwRateLimiter(size_t rwSize)
            { return ((*this).*funcRWRateLimiter)(rwSize, isInterruptionRequested); }

};


#endif /* WORKERS_LOCALWORKER_H_ */
