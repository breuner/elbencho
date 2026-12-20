// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <pwd.h>
#include <sstream>
#include <string>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/types.h>
#include <unistd.h>

#include "SystemTk.h"

#define SYSTEMTK_OPENFILES_MAX  1048576 // default cap for raiseOpenFilesLimit()

/**
 * Get the current date in YYYMMDD format.
 */
std::string SystemTk::getCurrentDateYYYYMMDD()
{
    auto now = std::chrono::system_clock::now();

    std::time_t now_time_t = std::chrono::system_clock::to_time_t(now);

    struct tm timeInfo;
    localtime_r(&now_time_t, &timeInfo);

    // format the time string
    std::ostringstream ss;
    ss << std::put_time(&timeInfo, "%Y%m%d");

    return ss.str();
}

/**
 * Get effective username of this process. If username can't be retrieved, then return "u" plus
 * numeric user ID (e.g. "u1000").
 *
 * @return username
 */
std::string SystemTk::getUsername()
{
	uid_t userID = geteuid();

	std::string username = "u" + std::to_string(userID); // numeric user ID as fallback

	// try to get username

	struct passwd passwdEntry;
	struct passwd* passwdResultPointer; // points to passwdEntry on success

	long bufSize = sysconf(_SC_GETPW_R_SIZE_MAX);
	if(bufSize == -1)
		bufSize = (16*1024); // fallback to 16KiB if no system default is given

	char* buffer = (char*)malloc(bufSize);
	if(!buffer)
		return username;

	getpwuid_r(userID, &passwdEntry, buffer, bufSize, &passwdResultPointer);
	if(!passwdResultPointer)
	{ // getting username failed
		free(buffer);
		return username;
	}

	username = passwdEntry.pw_name;

	free(buffer);

	return username;
}




/**
 * The name of this host as the launcher spelled it (job scheduler variables), falling back to the
 * kernel's hostname. Empty if neither is available.
 */
std::string SystemTk::getHostName()
{
    for(const char* envName : {"PMI_HOSTNAME", "MPIR_CVAR_CH3_INTERFACE_HOSTNAME",
        "SLURMD_NODENAME", "PMIX_HOSTNAME"} )
    {
        const char* envVal = getenv(envName);

        if(envVal && *envVal)
            return envVal;
    }

    char hostname[256] = {};
    gethostname(hostname, sizeof(hostname) - 1);

    return hostname;
}

/**
 * Raise the soft open files limit of this process to its hard limit, because some modes need
 * many file descriptors (e.g. S3 with many threads and async I/O, netbench with libfabric) and
 * the usual soft limit is only 1024 on Linux and 256 on macOS.
 *
 * The new limit is capped, because hard limits can be around 2^30 (e.g. in containers) and
 * libraries might size tables by the limit. The undocumented env var ELB_OPENFILES_MAX overrides
 * the cap (0 means no raise). Failure is not an error, the limit then stays as is.
 *
 * @return the soft limit after the call, 0 if it could not be queried.
 */
uint64_t SystemTk::raiseOpenFilesLimit()
{
    struct rlimit limit;

    if(getrlimit(RLIMIT_NOFILE, &limit) )
        return 0;

    rlim_t maxLimit = SYSTEMTK_OPENFILES_MAX;

    const char* maxLimitEnv = getenv("ELB_OPENFILES_MAX");
    if(maxLimitEnv && *maxLimitEnv)
    {
        char* endPtr;
        unsigned long long envVal = strtoull(maxLimitEnv, &endPtr, 10);

        if(!*endPtr) // (ignore values that are not a plain number)
            maxLimit = envVal;
    }

    rlim_t oldLimit = limit.rlim_cur;
    rlim_t newLimit = std::min<rlim_t>(limit.rlim_max, maxLimit);

#if defined(__APPLE__)
    // macOS reports an unlimited hard limit, but rejects values above OPEN_MAX
    newLimit = std::min<rlim_t>(newLimit, OPEN_MAX);
#endif

    if(oldLimit >= newLimit)
        return oldLimit;

    limit.rlim_cur = newLimit;

    return setrlimit(RLIMIT_NOFILE, &limit) ? oldLimit : newLimit;
}
