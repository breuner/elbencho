// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_GPU_GPUFILEHANDLEDATA_H_
#define TOOLKITS_GPU_GPUFILEHANDLEDATA_H_

#include <cstring>
#include <string>
#include <vector>

#include "Common.h"

#if (defined(CUFILE_SUPPORT) + defined(HIPFILE_SUPPORT) + defined(SUFILE_SUPPORT)) > 1
    #error "CUFILE_SUPPORT, HIPFILE_SUPPORT and SUFILE_SUPPORT are mutually exclusive " \
           "(one GPU vendor per executable)"
#endif

#if (defined(CUFILE_SUPPORT) || defined(HIPFILE_SUPPORT) || defined(SUFILE_SUPPORT) ) && \
    !defined(GPUFILE_SUPPORT)
    #error "GPUFILE_SUPPORT has to be defined together with CUFILE_SUPPORT, HIPFILE_SUPPORT " \
           "or SUFILE_SUPPORT"
#endif

/* cuFile (NVIDIA GPUDirect Storage), hipFile (AMD) and suFile (Biren) are the same API with a
   different prefix, so the functions are selected by the prefix macro and only the few
   differently named types and constants get a vendor-neutral alias here. Used by
   GpuFileHandleData and GpuFileTk. */
#if defined(CUFILE_SUPPORT)
    #include <cufile.h>
    #define GPUFILE_API_NAME        "cuFile"
    #define GPUFILE(name)           cuFile##name
    #define GPUFILE_SUCCESS         CU_FILE_SUCCESS
    #define GPUFILE_HANDLE_TYPE_FD  CU_FILE_HANDLE_TYPE_OPAQUE_FD
    #define GPUFILE_ERRSTR(err)     CUFILE_ERRSTR(err)
    typedef CUfileError_t  GpuFileError_t;
    typedef CUfileDescr_t  GpuFileDescr_t;
    typedef CUfileHandle_t GpuFileHandle_t;
    // batch API (GpuFileBatchEngine)
    #define GPUFILE_BATCH_MODE          CUFILE_BATCH
    #define GPUFILE_BATCH_OP_READ       CUFILE_READ
    #define GPUFILE_BATCH_OP_WRITE      CUFILE_WRITE
    #define GPUFILE_STATUS_COMPLETE     CUFILE_COMPLETE
    #define GPUFILE_STATUS_FAILED       CUFILE_FAILED
    #define GPUFILE_STATUS_CANCELED     CUFILE_CANCELED
    #define GPUFILE_STATUS_TIMEOUT      CUFILE_TIMEOUT
    #define GPUFILE_STATUS_INVALID      CUFILE_INVALID
    typedef CUfileBatchHandle_t GpuFileBatchHandle_t;
    typedef CUfileIOParams_t    GpuFileIOParams_t;
    typedef CUfileIOEvents_t    GpuFileIOEvents_t;
#elif defined(HIPFILE_SUPPORT)
    #include <hipfile.h>
    #define GPUFILE_API_NAME        "hipFile"
    #define GPUFILE(name)           hipFile##name
    #define GPUFILE_SUCCESS         hipFileSuccess
    #define GPUFILE_HANDLE_TYPE_FD  hipFileHandleTypeOpaqueFD
    #define GPUFILE_ERRSTR(err)     HIPFILE_ERRSTR(err)
    typedef hipFileError_t  GpuFileError_t;
    typedef hipFileDescr_t  GpuFileDescr_t;
    typedef hipFileHandle_t GpuFileHandle_t;
    // batch API (GpuFileBatchEngine)
    #define GPUFILE_BATCH_MODE          hipFileBatch
    #define GPUFILE_BATCH_OP_READ       hipFileBatchRead
    #define GPUFILE_BATCH_OP_WRITE      hipFileBatchWrite
    #define GPUFILE_STATUS_COMPLETE     hipFileComplete
    #define GPUFILE_STATUS_FAILED       hipFileFailed
    #define GPUFILE_STATUS_CANCELED     hipFileCanceled
    #define GPUFILE_STATUS_TIMEOUT      hipFileTimeout
    #define GPUFILE_STATUS_INVALID      hipFileInvalid
    typedef hipFileBatchHandle_t GpuFileBatchHandle_t;
    typedef hipFileIOParams_t    GpuFileIOParams_t;
    typedef hipFileIOEvents_t    GpuFileIOEvents_t;
#elif defined(SUFILE_SUPPORT)
    #include <sufile.h>
    #define GPUFILE_API_NAME        "suFile"
    #define GPUFILE(name)           suFile##name
    #define GPUFILE_SUCCESS         SU_FILE_SUCCESS
    #define GPUFILE_HANDLE_TYPE_FD  SU_FILE_HANDLE_TYPE_OPAQUE_FD
    #define GPUFILE_ERRSTR(err)     SUFILE_ERRSTR(err)
    typedef SUfileError_t  GpuFileError_t;
    typedef SUfileDescr_t  GpuFileDescr_t;
    typedef SUfileHandle_t GpuFileHandle_t;
    // batch API (GpuFileBatchEngine)
    #define GPUFILE_BATCH_MODE          SUFILE_BATCH
    #define GPUFILE_BATCH_OP_READ       SUFILE_READ
    #define GPUFILE_BATCH_OP_WRITE      SUFILE_WRITE
    #define GPUFILE_STATUS_COMPLETE     SUFILE_COMPLETE
    #define GPUFILE_STATUS_FAILED       SUFILE_FAILED
    #define GPUFILE_STATUS_CANCELED     SUFILE_CANCELED
    #define GPUFILE_STATUS_TIMEOUT      SUFILE_TIMEOUT
    #define GPUFILE_STATUS_INVALID      SUFILE_INVALID
    typedef SUfileBatchHandle_t GpuFileBatchHandle_t;
    typedef SUfileIOParams_t    GpuFileIOParams_t;
    typedef SUfileIOEvents_t    GpuFileIOEvents_t;
#else
    #define GPUFILE_API_NAME        "cuFile/hipFile/suFile"
#endif

#define GPUFILE_NOT_BUILT_MSG   "GPU-direct file API requested, but this executable was built " \
                                "without cuFile/hipFile/suFile support."

#define GPUFILE_OP_BASE_ERR     5000 // API error codes are above this, smaller ones are errnos
#define GPUFILE_BATCH_MAX_DEPTH 128 // max entries of a batch handle (hipFile; cuFile's default)
#define GPUFILE_BATCH_ALIGN     4096 // required alignment of sizes and offsets for batch I/O


/**
 * Per-file handle for the GPU-direct file API (cuFile, hipFile or suFile).
 */
struct GpuFileHandleData
{
    #ifdef GPUFILE_SUPPORT
        GpuFileDescr_t descr;
        GpuFileHandle_t handle;
        int fd{-1}; // hint for dereg: !=-1 if handle registration was successful
    #endif

    /**
     * Register the file for GPU-direct reads/writes. Call deregisterHandle() when done with the
     * file access.
     *
     * @fd posix file descriptor to register.
     * @throw template EXCEPTION if registration fails (e.g. WorkerException or ProgException).
     */
    template <class EXCEPTION>
    void registerHandle(int fd)
    {
        #ifdef GPUFILE_SUPPORT

            memset( (void*)&descr, 0, sizeof(descr) );

            descr.handle.fd = fd;
            descr.type = GPUFILE_HANDLE_TYPE_FD;

            GpuFileError_t registerRes = GPUFILE(HandleRegister)(&handle, &descr);

            if(registerRes.err != GPUFILE_SUCCESS)
                throw EXCEPTION(std::string(GPUFILE_API_NAME " file handle registration failed. ")
                    + GPUFILE_API_NAME " Error: " + GPUFILE_ERRSTR(registerRes.err) );

            this->fd = fd;

        #else
            throw EXCEPTION(GPUFILE_NOT_BUILT_MSG);
        #endif // GPUFILE_SUPPORT
    }

    /**
     * Counterpart to registerHandle(). This is safe to call multiple times or even if
     * registration was not called or if it failed, based on "this->fd == -1".
     */
    void deregisterHandle()
    {
        #ifdef GPUFILE_SUPPORT

            IF_UNLIKELY(fd == -1)
                return;

            GPUFILE(HandleDeregister)(handle);

            fd = -1;

        #endif // GPUFILE_SUPPORT
    }
};

typedef std::vector<GpuFileHandleData> GpuFileHandleDataVec;
typedef std::vector<GpuFileHandleData*> GpuFileHandleDataPtrVec;


#endif /* TOOLKITS_GPU_GPUFILEHANDLEDATA_H_ */
