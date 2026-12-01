// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_ASYNCIO_LIBAIOENGINE_H_
#define TOOLKITS_ASYNCIO_LIBAIOENGINE_H_

#include <cerrno>
#include <cstring>
#include <string>
#include <vector>

#include "Common.h"
#include "toolkits/asyncio/AsyncIOCompletion.h"
#include "toolkits/gpu/GpuFileHandleData.h"

#ifdef LIBAIO_SUPPORT
    #include <libaio.h>
#endif

#define LIBAIO_NOT_BUILT_MSG    "Async IO via libaio requested, but this executable was built " \
                                "without libaio support."

/**
 * Async I/O engine for LocalWorker::asyncBlockSized() based on libaio, the default engine for
 * "--iodepth" greater than 1 on Linux. One io_context per worker, one io_submit() per request.
 *
 * Every engine has the same interface (see also IoUringEngine and GpuFileBatchEngine): init() and
 * uninit() once per worker, submit() per request, flush() after a round of submissions, wait()
 * for completions, cancel() and getNumInFlight() for asyncIODrain(), errStr() for the messages.
 */
class LibAioEngine
{
    public:
        static constexpr const char* READ_OP_NAME = "aioread";
        static constexpr const char* WRITE_OP_NAME = "aiowrite";
        static constexpr bool USES_GPU_FILE_HANDLE = false; // submit() uses hostBuf and fd

        /**
         * @param ioDepth number of request slots, i.e. max number of requests in flight.
         * @throw EXCEPTION on error or when built without libaio support.
         */
        template <class EXCEPTION>
        void init(size_t ioDepth)
        {
#ifdef LIBAIO_SUPPORT
            ioContext = (io_context_t)0; // zeroing required by io_queue_init
            iocbVec.resize(ioDepth);
            iocbPtrVec.resize(ioDepth);

            int initRes = io_queue_init(ioDepth, &ioContext);
            if(initRes)
                throw EXCEPTION(std::string("Initializing async IO (io_queue_init) failed. ") +
                    "SysErr: " + strerror(-initRes) );

            isInitialized = true;
#else
            throw EXCEPTION(LIBAIO_NOT_BUILT_MSG);
#endif // LIBAIO_SUPPORT
        }

        /**
         * Counterpart to init(). Safe to call without init(). Waits for in-flight requests.
         */
        void uninit()
        {
#ifdef LIBAIO_SUPPORT
            if(!isInitialized)
                return;

            asyncIODrain(*this, ASYNCIO_DRAIN_MAX_SEC); // (io_destroy would also wait)

            io_queue_release(ioContext);

            isInitialized = false;
            numInFlight = 0;
#endif // LIBAIO_SUPPORT
        }

        /**
         * Submit one read or write request.
         *
         * @param slot request slot index, returned in AsyncIOCompletion::slot.
         * @param gpuHandle unused by this engine.
         * @param gpuBuf unused by this engine.
         * @return 0 on success, negative errno otherwise.
         */
        int submit(size_t slot, int fd, const GpuFileHandleData* gpuHandle, void* hostBuf,
            void* gpuBuf, size_t len, off_t offset, bool isRead)
        {
#ifdef LIBAIO_SUPPORT
            struct iocb* iocb = &iocbVec[slot];

            if(isRead)
                io_prep_pread(iocb, fd, hostBuf, len, offset);
            else
                io_prep_pwrite(iocb, fd, hostBuf, len, offset);

            iocb->data = (void*)slot; // returned as io_event::data

            iocbPtrVec[slot] = iocb;

            int submitRes = io_submit(ioContext, 1, &iocbPtrVec[slot]);
            IF_UNLIKELY(submitRes != 1)
                return (submitRes < 0) ? submitRes : -EAGAIN; // (returns negative errno or count)

            numInFlight++;

            return 0;
#else
            return -ENOSYS;
#endif // LIBAIO_SUPPORT
        }

        /**
         * Nothing to do for libaio, each request is submitted directly in submit().
         */
        int flush()
        {
            return 0;
        }

        /**
         * Wait for completions.
         *
         * @param maxCompletions capacity of outCompletions, at most ASYNCIO_MAX_COMPLETIONS.
         * @return number of completions, 0 on timeout, negative errno on error.
         */
        int wait(unsigned timeoutSec, AsyncIOCompletion* outCompletions, unsigned maxCompletions)
        {
#ifdef LIBAIO_SUPPORT
            struct io_event events[ASYNCIO_MAX_COMPLETIONS];
            struct timespec timeout = { (time_t)timeoutSec, 0 };

            int eventsRes = io_getevents(ioContext, 1, maxCompletions, events, &timeout);
            IF_UNLIKELY(eventsRes <= 0)
                return (eventsRes == -EINTR) ? 0 : eventsRes;

            for(int i = 0; i < eventsRes; i++)
            { /* res2 is the framework error (0 means none), res is bytes done or negative errno.
                 (both are unsigned long in the struct, but meant to be interpreted as signed) */
                outCompletions[i].slot = (size_t)events[i].data;
                outCompletions[i].res = (ssize_t)events[i].res;
                outCompletions[i].engineErr = (int)events[i].res2;
            }

            numInFlight -= eventsRes;

            return eventsRes;
#else
            return -ENOSYS;
#endif // LIBAIO_SUPPORT
        }

        /**
         * libaio has no useful cancellation for regular files, so in-flight requests just get
         * awaited by asyncIODrain().
         */
        void cancel() {}

        size_t getNumInFlight() const { return numInFlight; }

        /**
         * @param engineCode negative errno from submit(), wait() or AsyncIOCompletion::engineErr.
         */
        static std::string errStr(int engineCode)
        {
            return strerror(-engineCode);
        }

    private:
        size_t numInFlight{0};

#ifdef LIBAIO_SUPPORT
        bool isInitialized{false};
        io_context_t ioContext{};
        std::vector<struct iocb> iocbVec; // one per slot
        std::vector<struct iocb*> iocbPtrVec; // one per slot, for io_submit()
#endif // LIBAIO_SUPPORT
};

#endif /* TOOLKITS_ASYNCIO_LIBAIOENGINE_H_ */
