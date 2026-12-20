// SPDX-FileCopyrightText: 2020-2025 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#include <cstdint>
#include <cstdlib>
#include <exception>

#include "Coordinator.h"
#include "Logger.h"
#include "toolkits/mpi/MpiLauncher.h"
#include "toolkits/SystemTk.h"
#include "ProgArgs.h"

/**
 * Parse command line args, check if we just need to print help and otherwise leave the rest to the
 * Coordinator class.
 */
int main(int argc, char** argv)
{
    MpiLauncher::Guard mpiGuard; // finalizes MPI on every exit path

	try
	{
        // (before anything opens files or sockets, e.g. the benchmark paths in ProgArgs)
        uint64_t openFilesLimit = SystemTk::raiseOpenFilesLimit();

        MpiLauncher::init(argc, argv); // (no-op unless "--mpilaunch" or "--mpiio" is given)

		ProgArgs progArgs(argc, argv);

		if(progArgs.hasUserRequestedHelp() )
		{
			progArgs.printHelp();
			return EXIT_SUCCESS;
		}

		if(progArgs.hasUserRequestedVersion() )
		{
			progArgs.printVersionAndBuildInfo();
			return EXIT_SUCCESS;
		}

		time_t waittimeSec = progArgs.getStartTime() ? progArgs.getStartTime() - time(NULL) : 0;

		// print original command line

		Logger cmdLog(Log_VERBOSE);
		cmdLog << "COMMAND LINE: ";
		for(int i=0; i < argc; i++)
			cmdLog << "\"" << argv[i] << "\" ";

		cmdLog << std::endl;
		cmdLog.flush();

		// print parsed command line arg values

		LOGGER(Log_DEBUG, "CONFIG VALUES: " <<
			"progPath: " << progArgs.getProgPath() << "; " <<
			"threads: " << progArgs.getNumThreads() << "; " <<
			"dirs: " << progArgs.getNumDirs() << "; " <<
			"files: " << progArgs.getNumFiles() << "; "
			"benchPath: " << progArgs.getBenchPathStr() << "; " <<
			"hosts: " << progArgs.getHostsStr() << "; " <<
			"mkdi: " << progArgs.getRunCreateDirsPhase() << "; " <<
			"mkfi: " << progArgs.getRunCreateFilesPhase() << "; " <<
			"read: " << progArgs.getRunReadPhase() << "; " <<
			"rmfi: " << progArgs.getRunDeleteFilesPhase() << "; " <<
			"rmdi: " << progArgs.getRunDeleteDirsPhase() << "; " <<
			"lsobjp: " << progArgs.getS3Args().getRunListObjParallelPhase() << "; " <<
			"starttime: " << progArgs.getStartTime() << "; " <<
			"openFilesLimit: " << openFilesLimit << "; " <<
			"waittime: " << waittimeSec << std::endl);

		return Coordinator(progArgs).main();
	}
	catch(std::exception& e)
	{
		ErrLogger() << e.what() << std::endl;
		return EXIT_FAILURE;
	}
}
