// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_GPU_GPUFILEBATCHENGINE_H_
#define TOOLKITS_GPU_GPUFILEBATCHENGINE_H_

#include <cerrno>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "Common.h"
#include "toolkits/asyncio/AsyncIOCompletion.h"
#include "toolkits/gpu/GpuFileHandleData.h"

/**
 * Async I/O engine for LocalWorker::asyncBlockSized() based on the batch API of the GPU-direct
 * file API (cuFileBatchIO*, hipFileBatchIO* or suFileBatchIO*), used for "--iodepth" greater
 * than 1 with "--gpufile". Data moves between the file and the GPU buffers without a host copy.
 * One batch handle per worker with iodepth entries; each request is submitted on its own and the
 * completions are polled with the API's status call, so the loop looks the same as for libaio.
 *
 * The batch API needs the driver opened before the handle gets set up (ProgArgs enables
 * "--gpufiledriveropen" for this), 4 KiB aligned sizes and offsets and at most
 * GPUFILE_BATCH_MAX_DEPTH entries. See LibAioEngine for the interface description.
 */
class GpuFileBatchEngine
{
    public:
        static constexpr const char* READ_OP_NAME = GPUFILE_API_NAME "BatchRead";
        static constexpr const char* WRITE_OP_NAME = GPUFILE_API_NAME "BatchWrite";
        static constexpr bool USES_GPU_FILE_HANDLE = true; // submit() uses gpuHandle and gpuBuf

        /**
         * @param ioDepth number of request slots, i.e. max number of requests in flight.
         * @throw EXCEPTION on error or when built without cuFile/hipFile/suFile support.
         */
        template <class EXCEPTION>
        void init(size_t ioDepth)
        {
#ifdef GPUFILE_SUPPORT
            paramsVec.resize(ioDepth);

            GpuFileError_t setupRes = GPUFILE(BatchIOSetUp)(&batchHandle, ioDepth);
            if(setupRes.err != GPUFILE_SUCCESS)
                throw EXCEPTION(std::string(GPUFILE_API_NAME " batch setup failed. ") +
                    "Batch size: " + std::to_string(ioDepth) + "; " +
                    GPUFILE_API_NAME " Error: " + GPUFILE_ERRSTR(setupRes.err) );

            isInitialized = true;
#else
            throw EXCEPTION(GPUFILE_NOT_BUILT_MSG);
#endif // GPUFILE_SUPPORT
        }

        /**
         * Counterpart to init(). Safe to call without init(). Waits for in-flight requests,
         * because they reference the GPU buffers and file handles that go away after this.
         */
        void uninit()
        {
#ifdef GPUFILE_SUPPORT
            if(!isInitialized)
                return;

            asyncIODrain(*this, ASYNCIO_DRAIN_MAX_SEC);

            GPUFILE(BatchIODestroy)(batchHandle);

            isInitialized = false;
            numInFlight = 0;
#endif // GPUFILE_SUPPORT
        }

        /**
         * Submit one read or write request between the file and GPU memory.
         *
         * @param slot request slot index, returned in AsyncIOCompletion::slot.
         * @param fd unused by this engine (the registered gpuHandle refers to the file).
         * @param hostBuf unused by this engine.
         * @return 0 on success, negative API error code otherwise.
         */
        int submit(size_t slot, int fd, const GpuFileHandleData* gpuHandle, void* hostBuf,
            void* gpuBuf, size_t len, off_t offset, bool isRead)
        {
#ifdef GPUFILE_SUPPORT
            GpuFileIOParams_t& params = paramsVec[slot];

            params.mode = GPUFILE_BATCH_MODE;
            params.u.batch.devPtr_base = gpuBuf;
            params.u.batch.file_offset = offset;
            params.u.batch.devPtr_offset = 0;
            params.u.batch.size = len;
            params.fh = gpuHandle->handle;
            params.opcode = isRead ? GPUFILE_BATCH_OP_READ : GPUFILE_BATCH_OP_WRITE;
            params.cookie = (void*)slot; // returned in the completion event

            GpuFileError_t submitRes = GPUFILE(BatchIOSubmit)(batchHandle, 1, &params, 0);
            IF_UNLIKELY(submitRes.err != GPUFILE_SUCCESS)
                return -(int)submitRes.err;

            numInFlight++;

            return 0;
#else
            return -ENOSYS;
#endif // GPUFILE_SUPPORT
        }

        /**
         * Nothing to do, each request is submitted directly in submit().
         */
        int flush()
        {
            return 0;
        }

        /**
         * Wait for completions.
         *
         * @param maxCompletions capacity of outCompletions, at most ASYNCIO_MAX_COMPLETIONS.
         * @return number of completions, 0 on timeout, negative API error code on error.
         */
        int wait(unsigned timeoutSec, AsyncIOCompletion* outCompletions, unsigned maxCompletions)
        {
#ifdef GPUFILE_SUPPORT
            GpuFileIOEvents_t events[ASYNCIO_MAX_COMPLETIONS];
            struct timespec timeout = { (time_t)timeoutSec, 0 };
            unsigned numEvents = maxCompletions; // in: capacity; out: number of events

            GpuFileError_t statusRes = GPUFILE(BatchIOGetStatus)(batchHandle, 1, &numEvents,
                events, &timeout);
            IF_UNLIKELY(statusRes.err != GPUFILE_SUCCESS)
                return -(int)statusRes.err;

            for(unsigned i = 0; i < numEvents; i++)
            {
                const ssize_t ret = (ssize_t)events[i].ret; // bytes done or negative error
                AsyncIOCompletion& completion = outCompletions[i];

                completion.slot = (size_t)events[i].cookie;
                completion.res = ret;
                completion.engineErr = 0;

                IF_LIKELY(events[i].status == GPUFILE_STATUS_COMPLETE)
                    continue;

                if( (events[i].status != GPUFILE_STATUS_FAILED) || (ret >= 0) )
                    completion.engineErr = (int)events[i].status; // canceled, timeout, invalid
                else
                if(-ret > GPUFILE_OP_BASE_ERR)
                    completion.engineErr = (int)ret; // API error (negative, see errStr() )
                // (else: negative errno of a failed I/O, stays in res)
            }

            numInFlight -= numEvents;

            return numEvents;
#else
            return -ENOSYS;
#endif // GPUFILE_SUPPORT
        }

        /**
         * Cancel the in-flight requests. They still complete (as canceled) and have to be awaited
         * by asyncIODrain().
         */
        void cancel()
        {
#ifdef GPUFILE_SUPPORT
            (void)GPUFILE(BatchIOCancel)(batchHandle); // (nodiscard in hipFile)
#endif // GPUFILE_SUPPORT
        }

        size_t getNumInFlight() const { return numInFlight; }

        /**
         * @param engineCode negative API error code from submit() or wait() or
         *    AsyncIOCompletion::engineErr (negative API error code or positive status).
         */
        static std::string errStr(int engineCode)
        {
#ifdef GPUFILE_SUPPORT
            if(engineCode < 0)
                return std::string(GPUFILE_API_NAME " error: ") + GPUFILE_ERRSTR(-engineCode);

            switch(engineCode)
            {
                case GPUFILE_STATUS_FAILED: return "I/O failed";
                case GPUFILE_STATUS_CANCELED: return "I/O canceled";
                case GPUFILE_STATUS_TIMEOUT: return "I/O timed out";
                case GPUFILE_STATUS_INVALID: return "I/O request invalid";
                default: return "I/O status " + std::to_string(engineCode);
            }
#else
            return strerror(-engineCode);
#endif // GPUFILE_SUPPORT
        }

    private:
        size_t numInFlight{0};

#ifdef GPUFILE_SUPPORT
        bool isInitialized{false};
        GpuFileBatchHandle_t batchHandle{nullptr};
        std::vector<GpuFileIOParams_t> paramsVec; // one per slot
#endif // GPUFILE_SUPPORT
};

#endif /* TOOLKITS_GPU_GPUFILEBATCHENGINE_H_ */
