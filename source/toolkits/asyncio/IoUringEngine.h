// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_ASYNCIO_IOURINGENGINE_H_
#define TOOLKITS_ASYNCIO_IOURINGENGINE_H_

#include <cerrno>
#include <cstring>
#include <string>

#include "Common.h"
#include "toolkits/asyncio/AsyncIOCompletion.h"
#include "toolkits/gpu/GpuFileHandleData.h"

#ifdef LIBURING_SUPPORT
    #include <liburing.h>
#endif

#define LIBURING_NOT_BUILT_MSG  "Async IO via io_uring requested, but this executable was built " \
                                "without liburing support."

/**
 * Async I/O engine for LocalWorker::asyncBlockSized() based on io_uring (liburing), selected by
 * "--iouring". One ring per worker with iodepth entries. Requests are queued in submit() and
 * handed to the kernel with one io_uring_submit() call per flush(), so a round of submissions
 * costs one syscall instead of one per request.
 *
 * Only liburing calls that exist since v1.0 are used, so this builds against the liburing of
 * RHEL 8. See LibAioEngine for the interface description.
 */
class IoUringEngine
{
    public:
        static constexpr const char* READ_OP_NAME = "uringread";
        static constexpr const char* WRITE_OP_NAME = "uringwrite";
        static constexpr bool USES_GPU_FILE_HANDLE = false; // submit() uses hostBuf and fd

        /**
         * @param ioDepth number of request slots, i.e. max number of requests in flight.
         * @throw EXCEPTION on error or when built without liburing support.
         */
        template <class EXCEPTION>
        void init(size_t ioDepth)
        {
#ifdef LIBURING_SUPPORT
            int initRes = io_uring_queue_init(ioDepth, &ring, 0);
            if(initRes < 0)
            {
                std::string hint;

                if(initRes == -EPERM)
                    hint = "io_uring is disabled on this system "
                        "(see \"sysctl kernel.io_uring_disabled\"). ";
                else
                if(initRes == -ENOSYS)
                    hint = "The running kernel has no io_uring support. ";

                throw EXCEPTION("Initializing io_uring (io_uring_queue_init) failed. " + hint +
                    "SysErr: " + strerror(-initRes) );
            }

            isInitialized = true;
#else
            throw EXCEPTION(LIBURING_NOT_BUILT_MSG);
#endif // LIBURING_SUPPORT
        }

        /**
         * Counterpart to init(). Safe to call without init(). Waits for in-flight requests,
         * because io_uring_queue_exit() does not and they might still write to the I/O buffers.
         */
        void uninit()
        {
#ifdef LIBURING_SUPPORT
            if(!isInitialized)
                return;

            asyncIODrain(*this, ASYNCIO_DRAIN_MAX_SEC);

            io_uring_queue_exit(&ring);

            isInitialized = false;
            numInFlight = 0;
            numQueued = 0;
#endif // LIBURING_SUPPORT
        }

        /**
         * Queue one read or write request. It gets submitted to the kernel by the next flush().
         *
         * @param slot request slot index, returned in AsyncIOCompletion::slot.
         * @param gpuHandle unused by this engine.
         * @param gpuBuf unused by this engine.
         * @return 0 on success, negative errno otherwise.
         */
        int submit(size_t slot, int fd, const GpuFileHandleData* gpuHandle, void* hostBuf,
            void* gpuBuf, size_t len, off_t offset, bool isRead)
        {
#ifdef LIBURING_SUPPORT
            struct io_uring_sqe* sqe = io_uring_get_sqe(&ring);
            IF_UNLIKELY(!sqe)
                return -EAGAIN; // (can't happen: the ring has one entry per slot)

            if(isRead)
                io_uring_prep_read(sqe, fd, hostBuf, len, offset);
            else
                io_uring_prep_write(sqe, fd, hostBuf, len, offset);

            io_uring_sqe_set_data(sqe, (void*)slot); // returned as io_uring_cqe::user_data

            numQueued++;

            return 0;
#else
            return -ENOSYS;
#endif // LIBURING_SUPPORT
        }

        /**
         * Submit all requests queued since the last flush() to the kernel.
         *
         * @return 0 on success, negative errno otherwise.
         */
        int flush()
        {
#ifdef LIBURING_SUPPORT
            if(!numQueued)
                return 0;

            int submitRes = io_uring_submit(&ring);
            IF_UNLIKELY(submitRes < 0)
                return submitRes;

            numInFlight += submitRes;
            numQueued -= submitRes;

            IF_UNLIKELY(numQueued)
                return -EIO; // kernel took fewer than queued; the loop would wait forever on them

            return 0;
#else
            return -ENOSYS;
#endif // LIBURING_SUPPORT
        }

        /**
         * Wait for completions. Call flush() before this, so that no request stays unsubmitted
         * and so that a free submission entry exists for the internal timeout request that
         * liburing posts on kernels without IORING_FEAT_EXT_ARG.
         *
         * @param maxCompletions capacity of outCompletions, at most ASYNCIO_MAX_COMPLETIONS.
         * @return number of completions, 0 on timeout, negative errno on error.
         */
        int wait(unsigned timeoutSec, AsyncIOCompletion* outCompletions, unsigned maxCompletions)
        {
#ifdef LIBURING_SUPPORT
            struct __kernel_timespec timeout = { (long long)timeoutSec, 0 };
            struct io_uring_cqe* firstCqe;

            int waitRes = io_uring_wait_cqe_timeout(&ring, &firstCqe, &timeout);
            IF_UNLIKELY(waitRes < 0)
                return ( (waitRes == -ETIME) || (waitRes == -EINTR) ) ? 0 : waitRes;

            struct io_uring_cqe* cqes[ASYNCIO_MAX_COMPLETIONS];

            unsigned numCqes = io_uring_peek_batch_cqe(&ring, cqes, maxCompletions);
            unsigned numCompletions = 0;

            for(unsigned i = 0; i < numCqes; i++)
            {
                IF_UNLIKELY(cqes[i]->user_data == LIBURING_UDATA_TIMEOUT)
                    continue; // liburing's internal timeout request, not one of ours

                outCompletions[numCompletions].slot = (size_t)io_uring_cqe_get_data(cqes[i]);
                outCompletions[numCompletions].res = cqes[i]->res; // bytes or negative errno
                outCompletions[numCompletions].engineErr = 0;

                numCompletions++;
            }

            io_uring_cq_advance(&ring, numCqes);

            numInFlight -= numCompletions;

            return numCompletions;
#else
            return -ENOSYS;
#endif // LIBURING_SUPPORT
        }

        /**
         * Nothing to cancel: in-flight requests get awaited by asyncIODrain().
         */
        void cancel() {}

        size_t getNumInFlight() const { return numInFlight; }

        /**
         * @param engineCode negative errno from submit(), flush() or wait().
         */
        static std::string errStr(int engineCode)
        {
            return strerror(-engineCode);
        }

    private:
        size_t numInFlight{0}; // submitted to the kernel and not completed
        size_t numQueued{0}; // queued by submit() and not yet handed to the kernel by flush()

#ifdef LIBURING_SUPPORT
        bool isInitialized{false};
        struct io_uring ring;
#endif // LIBURING_SUPPORT
};

#endif /* TOOLKITS_ASYNCIO_IOURINGENGINE_H_ */
