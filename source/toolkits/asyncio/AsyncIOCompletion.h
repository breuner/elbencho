// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef TOOLKITS_ASYNCIO_ASYNCIOCOMPLETION_H_
#define TOOLKITS_ASYNCIO_ASYNCIOCOMPLETION_H_

#include <cstddef>
#include <sys/types.h>

#define ASYNCIO_MAX_COMPLETIONS     4 // max number of completions to retrieve per wait
#define ASYNCIO_MAX_WAIT_SEC        5 // completion wait timeout, i.e. interruption check interval
#define ASYNCIO_DRAIN_MAX_SEC       30 // bound for waiting on in-flight I/Os at an early exit

/**
 * One completed request of an async I/O engine (LibAioEngine, IoUringEngine, GpuFileBatchEngine),
 * as returned by ENGINE::wait(). The engines share this so that LocalWorker::asyncBlockSized() is
 * the one common loop for all of them.
 */
struct AsyncIOCompletion
{
    size_t slot; // the slot index that was given to ENGINE::submit()
    ssize_t res; // >= 0: bytes done; < 0: negative errno of a failed I/O (the loop returns -1)
    int engineErr; /* != 0: error of the async framework itself (the loop throws); opaque code to
        be decoded by ENGINE::errStr(). res is meaningless in this case. */
};

/**
 * Wait for the in-flight I/Os of an engine to complete, e.g. before buffers or file handles that
 * they reference go away on an early exit of the I/O loop. Completions are discarded.
 *
 * @param maxWaitSec give up after this many seconds without any completion.
 */
template <class ENGINE>
void asyncIODrain(ENGINE& engine, unsigned maxWaitSec)
{
    if(!engine.getNumInFlight() )
        return;

    engine.cancel();

    AsyncIOCompletion completions[ASYNCIO_MAX_COMPLETIONS];

    for(unsigned waitedSec = 0; engine.getNumInFlight() && (waitedSec < maxWaitSec); )
    {
        int res = engine.wait(1, completions, ASYNCIO_MAX_COMPLETIONS);

        if(res < 0)
            return; // framework error, nothing more we can do here

        if(!res)
            waitedSec++;
    }
}

#endif /* TOOLKITS_ASYNCIO_ASYNCIOCOMPLETION_H_ */
