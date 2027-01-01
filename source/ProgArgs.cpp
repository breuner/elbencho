// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#include <algorithm>
#include <boost/algorithm/string.hpp>
#include <cctype>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <libgen.h>
#include <openssl/sha.h>
#include <ostream>
#include <regex>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "ProgArgs.h"
#include "toolkits/mpi/MpiLauncher.h"
#include "Common.h"
#include "Logger.h"
#include "PathStore.h"
#include "plugins/PluginRegistry.h"
#include "ProgException.h"
#include "toolkits/FileTk.h"
#include "toolkits/gpu/GpuFileTk.h"
#include "toolkits/gpu/GpuTk.h"
#include "toolkits/gpu/GpuVerifier.h"
#include "toolkits/HashTk.h"
#include "toolkits/NumaTk.h"
#include "toolkits/random/RandAlgoSelectorTk.h"
#include "toolkits/spdk/SpdkNvmeClient.h"
#include "toolkits/spdk/SpdkTk.h"
#include "toolkits/StringTk.h"
#include "toolkits/SystemTk.h"
#include "toolkits/TerminalTk.h"
#include "toolkits/TranslatorTk.h"
#include "toolkits/UnitTk.h"
#include "toolkits/winio/WinIOTk.h"
#include "workers/LocalWorker.h"

#define DIRECTIO_MINSIZE            512 // min size in bytes for direct IO

#define BENCHPATH_DELIMITER         ",\n\r@" // delimiters for user-defined bench dir paths
#define HOSTLIST_DELIMITERS         ", \n\r" // delimiters for hosts string (comma or space)
#define HOST_PORT_SEPARATOR         ":" // separator for hostname:port
#define ZONELIST_DELIMITERS         ", " // delimiters for numa zones string (comma or space)
#define GPULIST_DELIMITERS          ", \n\r" // delimiters for gpuIDs string

#define ENDL                        << std::endl << // just to make help text print lines shorter

#define CSVFILE_EXPECTED_COMMAS     54 // to check if existing csv was written with other version

#define NUMAZONES_ALL_ARG           "all" // shortcut for user to select all numa zones
#define CPUCORES_ALL_ARG            "all" // shortcut for user to select all cpu cores
#define GPUIDS_ALL_ARG              "all" // shortcut for user to select all gpus

#define RAMPSECS_MAX                (365 * 24 * 60 * 60UL)

#define TREESCAN_OUTFILE_DEFAULT    (ELBENCHO_VAR_TMP + "/" + EXE_NAME "_" + \
                                    SystemTk::getUsername() + "_" + "treescan.txt")

#define RESFILE_DIR_USER_DEFAULT    (ELBENCHO_VAR_TMP + "/" EXE_NAME "_" "results" "_" + \
                                    SystemTk::getUsername() )
#define RESFILE_TXT_NAME_DEFAULT    (EXE_NAME "_" "results" "_" + \
                                    SystemTk::getCurrentDateYYYYMMDD() + ".txt")
#define RESFILE_CSV_NAME_DEFAULT    (EXE_NAME "_" "results" "_" + \
                                    SystemTk::getCurrentDateYYYYMMDD() + ".csv")
#define RESFILE_JSON_NAME_DEFAULT   (EXE_NAME "_" "results" "_" + \
                                    SystemTk::getCurrentDateYYYYMMDD() + ".json")
#define RESFILE_LIVECSV_NAME_DEFAULT (EXE_NAME "_" "results" "_" "live" "_" + \
                                    SystemTk::getCurrentDateYYYYMMDD() + ".csv")

#define GRAPH_HEIGHT_DEFAULT        8 // lines of the phase results graph


// Names of features for printVersionAndBuildInfo()
#define FEATURE_NAME_SPDK           "spdk"


/**
 * Constructor.
 *
 * @param argc argument strings count as in main().
 * @param argv argument strings vector as in main().
 * @throw ProgException if config is invalid.
 */
ProgArgs::ProgArgs(int argc, char** argv) :
    argsGenericDescription("", TerminalTk::getTerminalLineLength(80) )
{
    std::vector<std::string> modifiedArgsStrings;
    std::vector<const char*> modifiedArgv;
    std::set<std::string> disabledBoolArgs;

    this->argc = argc;
    this->argv = argv;

    progPath = absolutePath(argv[0] );

    defineDefaults();
    defineAllowedArgs();

    try
    {
        // parse user-given command line args

        bpo::options_description argsDescription;
        argsDescription.add(argsGenericDescription).add(argsHiddenDescription);

        bpo::positional_options_description positionalArgsDescription;
        positionalArgsDescription.add(ARG_BENCHPATHS_LONG, -1); // "-1" means "all positional args"

        interceptBoolArgOverrides(argsDescription, modifiedArgsStrings, modifiedArgv,
            disabledBoolArgs);

        bpo::store(bpo::command_line_parser(modifiedArgv.size(), modifiedArgv.data() ).
            options(argsDescription).
            positional(positionalArgsDescription).
            run(),
            argsVariablesMap);

        bpo::notify(argsVariablesMap);
    }
    catch(bpo::too_many_positional_options_error& e)
    {
        throw ProgException(std::string("Too many positional options error: ") + e.what() );
    }
    catch(bpo::error_with_option_name& e)
    {
        throw ProgException(std::string("Error for option name: ") + e.what() );
    }
    catch(std::exception& e)
    {
        throw ProgException(std::string("Arguments error: ") + e.what() );
    }

    LoggerBase::setFilterLevel( (LogLevel)logLevel);

    if(hasUserRequestedHelp() || hasUserRequestedVersion() )
        return;

    bpo::options_description configFileOptions;
    configFileOptions.add(argsGenericDescription); // allow all command line options in conf file

    // read config file
    if(!configFilePath.empty() )
    {
        std::ifstream ifs{configFilePath.c_str() };
        if(!ifs)
            throw ProgException(std::string("Cannot open config file: " + configFilePath) );
        else
        {
            bpo::parsed_options parsedConfig = bpo::parse_config_file(ifs, configFileOptions);

            // omit "--someBoolArg=false" command line overrides
            if(!disabledBoolArgs.empty() )
            {
                std::vector<bpo::option> filteredOptions;
                for (const auto& opt : parsedConfig.options)
                    if (disabledBoolArgs.find(opt.string_key) == disabledBoolArgs.end() )
                        filteredOptions.push_back(opt);

                parsedConfig.options = filteredOptions;
            }

            bpo::store(parsedConfig, argsVariablesMap);
            bpo::notify(argsVariablesMap);
        }
    }

    initBenchMode();
    initImplicitValues();
    convertUnitStrings();
    checkCSVFileCompatibility();
    checkArgs();
}

ProgArgs::~ProgArgs()
{
    // note: no s3ClientSingleton.reset() here because this destructor is after S3 global uninit

	for(int fd : benchPathFDsVec)
		close(fd);

	// note: dereg won't hurt if never reg'ed, because GpuFileHandleData can handle that case.
	for(GpuFileHandleData& gpuFileHandleData : gpuFileHandleDataVec)
			gpuFileHandleData.deregisterHandle();

	for(char* mmapPtr : mmapVec)
        munmap(mmapPtr, getFileEndOffset() );

    if(isGpuFileDriverOpen)
    {
        GpuFileTk::driverClose();
    }

	if(stdoutDupFD != -1)
	    close(stdoutDupFD);
}

/**
 * Define allowed args and description for help text.
 */
void ProgArgs::defineAllowedArgs()
{
    const std::string pluginsHelpStr = "Comma-separated list of plugins to activate. Plugins "
        "compiled into this executable: " + PluginRegistry::getNamesStr() +
        " (See \"--" ARG_HELPALLOPTIONS_LONG "\" for their options.)";

    // paths arg is hidden, because they are set as positional arg
    argsHiddenDescription.add_options()
        (ARG_BENCHPATHS_LONG, bpo::value<StringVec>(),
            "Comma-separated list of either directories, files or block devices to use for "
            "benchmark.")
        (ARG_HELP_LONG "," ARG_HELP_SHORT, "Print this help message.")
        (ARG_HELPBLOCKDEV_LONG, "Print block device & large shared file help message.")
        (ARG_HELPLARGE_LONG, "Print block device & large shared file help message.")
        (ARG_HELPMULTIFILE_LONG, "Print multi-file / multi-directory help message.")
        (ARG_HELPMPI_LONG, "Print MPI launch and MPI-IO benchmark help message.")
        (ARG_HELPNETBENCH_LONG, "Print network benchmark help message.")
        (ARG_HELPS3_LONG, "Print S3 object storage help message.")
        (ARG_HELPDISTRIBUTED_LONG, "Print distributed benchmark help message.")
        (ARG_HELPALLOPTIONS_LONG, "Print all available options help message.")
    ;

    // ordered by user option strings to print user help in alphabetical order
    argsGenericDescription.add_options()
/*al*/	(ARG_SHOWALLELAPSED_LONG, bpo::bool_switch(&this->showAllElapsed),
			"Show elapsed time to completion of each I/O worker thread.")
#ifdef ALTHTTPSVC_SUPPORT
/*al*/	(ARG_ALTHTTPSERVER_LONG, bpo::bool_switch(&this->useAlternativeHTTPService),
			"Use alternative implementation of HTTP service (for testing).")
#endif // ALTHTTPSVC_SUPPORT
/*b*/   (ARG_BLOCK_LONG "," ARG_BLOCK_SHORT, bpo::value(&this->blockSizeOrigStr),
            "Number of bytes to read/write in a single operation. Each thread needs to keep "
            "one block in RAM (or multiple blocks if \"--" ARG_IODEPTH_LONG "\" is used), so "
            "be careful with large block sizes. "
#ifdef S3_SUPPORT
            "For S3, this defines the multipart upload size and the ranged read size. Multipart "
            "uploads will automatically be used if object size is larger than this block size. "
#endif // S3_SUPPORT
            "This can also be a comma-separated mix of block sizes, optionally with a weight "
            "attached to each size via a colon, e.g. \"4k:3,64k:1\" for 3 parts 4KiB and 1 part "
            "64KiB (75%/25%). Weights default to 1 and do not need to sum up to 100. Worker "
            "threads draw randomly from the weighted block sizes. "
            "(Default: 1M; supports base2 suffixes, e.g. \"128K\")")
/*ba*/	(ARG_REVERSESEQOFFSETS_LONG, bpo::bool_switch(&this->doReverseSeqOffsets),
			"Do backwards sequential reads/writes.")
/*ba*/	(ARG_THROUGHPUTBASE10_LONG, bpo::bool_switch(&this->showThroughputBase10),
            "Show throughput in base10 instead of base2 numbers (e.g. MB/s instead of MiB/s).")
/*bl*/	(ARG_BLOCKVARIANCEALGO_LONG, bpo::value(&this->blockVarianceAlgo),
			"Random number algorithm for \"--" ARG_BLOCKVARIANCE_LONG "\". Values: \""
			RANDALGO_FAST_STR "\" for high speed but weaker randomness; \""
			RANDALGO_BALANCED_SIMD_STR "\" for good balance of speed and randomness; \""
			RANDALGO_STRONG_STR "\" for high CPU cost but strong randomness. "
			"When GPUs are given then the default random generator of the GPU vendor's library "
			"(curand/hipRAND) will be used and this value is ignored. "
			"(Default: " RANDALGO_FAST_STR ")")
/*bl*/	(ARG_BLOCKVARIANCE_LONG, bpo::value(&this->blockVariancePercent),
			"Block variance percentage. Defines the percentage of each block that will be refilled "
			"with random data between writes. This can be used to defeat "
			"compression/deduplication. (Default: 100; Range: 0-100)")
/*c*/	(ARG_CONFIGFILE_LONG "," ARG_CONFIGFILE_SHORT, bpo::value(&this->configFilePath),
			"Path to benchmark configuration file. All command line options starting with "
			"double dashes can be used as \"OPTIONNAME=VALUE\" in the config file. Multiple "
			"options are newline-separated. Lines starting with \"#\" are ignored.")
#ifdef COREBIND_SUPPORT
/*co*/	(ARG_CPUCORES_LONG, bpo::value(&this->cpuCoresStr),
			"Comma-separated list of CPU cores to bind this process to. If multiple cores are "
			"given, then worker threads are bound round-robin to the cores. The special value "
			"\"" CPUCORES_ALL_ARG "\" is short for the list of all available CPU cores. "
			"(Hint: See 'lscpu' for available CPU cores.)")
#endif // COREBIND_SUPPORT
/*cp*/	(ARG_CPUUTIL_LONG, bpo::bool_switch(&this->showCPUUtilization),
			"Show CPU utilization in phase stats results.")
/*cs*/  (ARG_CSVFILE_LONG, bpo::value(&this->resFilePathCSV),
            "Path to file for end results in csv format. This way, results can be imported e.g. "
            "into MS Excel. If the file exists, results will be appended. (See also \"--"
            ARG_CSVLIVEFILE_LONG "\" for progress results in csv format.) "
            "(Default: Store in \"/var/tmp\" under a subdir that contains the "
            "username.)")
#ifdef CUFILE_SUPPORT
/*cu*/  (ARG_CUFILE_LONG,
            "Alias for \"--" ARG_GPUFILE_LONG "\" (kept for compatibility).")
/*cu*/  (ARG_CUFILEDRIVEROPEN_LONG,
            "Alias for \"--" ARG_GPUFILEDRIVEROPEN_LONG "\" (kept for compatibility).")
#endif
#ifdef CUDA_SUPPORT
/*cu*/  (ARG_CUHOSTBUFREG_LONG,
            "Alias for \"--" ARG_GPUHOSTBUFREG_LONG "\" (kept for compatibility).")
#endif
/*D*/	(ARG_DELETEDIRS_LONG "," ARG_DELETEDIRS_SHORT, bpo::bool_switch(&this->runDeleteDirsPhase),
			"Delete directories.")
/*d*/	(ARG_CREATEDIRS_LONG "," ARG_CREATEDIRS_SHORT, bpo::bool_switch(&this->runCreateDirsPhase),
			"Create directories. (Already existing dirs are not treated as error.)")
/*di*/	(ARG_DIRECTIO_LONG, bpo::bool_switch(&this->useDirectIO),
			"Use direct IO (also known as O_DIRECT) to avoid file contents caching. Note: For "
			"network or cluster filesystems, it depends on the actual filesystem whether this "
			"option is only effective for the client-side cache or also for the server-side cache. "
			"Also, some filesystems might ignore this completely or might have a RAID controller "
			"cache which operates independent of this setting.")
/*di*/	(ARG_DIRSHARING_LONG, bpo::bool_switch(&this->doDirSharing),
			"If benchmark path is a directory, all threads create their files in the same dirs "
			"instead of using different dirs for each thread. In this case, \"-" ARG_NUMDIRS_SHORT
			"\" defines the total number of dirs for all threads instead of the number of dirs per "
			"thread.")
/*di*/	(ARG_DIRSTATS_LONG, bpo::bool_switch(&this->showDirStats),
			"Show directory completion statistics in file write/read phase. A directory counts as "
			"completed if all files in the directory have been written/read. Only effective if "
			"benchmark path is a directory.")
/*dr*/	(ARG_DROPCACHESPHASE_LONG, bpo::bool_switch(&this->runDropCachesPhase),
			"Drop linux file system page cache, dentry cache and inode cache before/after each "
			"benchmark phase. Requires root privileges. This should be used together with \"--"
			ARG_SYNCPHASE_LONG "\", because only data on stable storage can be dropped from cache. "
			"Note for distributed file systems that this only drops caches on the clients where "
			"elbencho runs, but there might still be cached data on the server.")
/*dr*/	(ARG_DRYRUN_LONG,
			"Don't run any benchmark phase, just print the number of expected entries and dataset "
			"size per benchmark phase.")
/*F*/	(ARG_DELETEFILES_LONG "," ARG_DELETEFILES_SHORT,
			bpo::bool_switch(&this->runDeleteFilesPhase),
			"Delete files.")
/*fa*/	(ARG_FADVISE_LONG, bpo::value(&this->fadviseFlagsOrigStr),
			"Provide file access hints via fadvise(). This value is a comma-separated list of the "
			"following flags: seq, rand, willneed, dontneed, noreuse.")
/*fl*/  (ARG_FLOCK_LONG, bpo::value(&this->flockTypeOrigStr),
            "Use POSIX file locks around each file read/write operation. Possible values: "
            "\"range\" to lock the specific range of each IO operation, \"full\" to lock the "
            "entire file for each IO operation.")
/*fo*/	(ARG_FOREGROUNDSERVICE_LONG, bpo::bool_switch(&this->runServiceInForeground),
			"When running as service, stay in foreground and connected to console instead of "
			"detaching from console and daemonizing into background.")
#ifdef CUFILE_SUPPORT
/*gd*/  (ARG_GPUDIRECTSSTORAGE_LONG,
            "Alias for \"--" ARG_GPUDIRECT_LONG "\" (kept for compatibility).")
/*gd*/  (ARG_GDSBUFREG_LONG,
            "Alias for \"--" ARG_GPUFILEBUFREG_LONG "\" (kept for compatibility).")
#endif
#ifdef GPUFILE_SUPPORT
/*gp*/  (ARG_GPUDIRECT_LONG,
            "Use GPU-direct storage access, i.e. reads/writes directly to/from GPU memory "
            "(GPUDirect Storage via the cuFile API on Nvidia GPUs, the hipFile API on AMD GPUs). "
            "Enables \"--" ARG_DIRECTIO_LONG "\", \"--" ARG_GPUFILE_LONG "\", \"--"
            ARG_GPUFILEBUFREG_LONG "\".")
/*gp*/  (ARG_GPUFILE_LONG, bpo::bool_switch(&this->useGpuFileApi),
            "Use the GPU-direct file API (cuFile on Nvidia GPUs, hipFile on AMD GPUs) for "
            "reads/writes directly to/from GPU memory.")
/*gp*/  (ARG_GPUFILEBUFREG_LONG, bpo::bool_switch(&this->useGpuFileBufReg),
            "Register GPU buffers for DMA when using the GPU-direct file API.")
/*gp*/  (ARG_GPUFILEDRIVEROPEN_LONG, bpo::bool_switch(&this->useGpuFileDriverOpen),
            "Explicitly initialize the GPU-direct file API library and open its driver.")
#endif
#ifdef GPU_SUPPORT
/*gp*/  (ARG_GPUHOSTBUFREG_LONG, bpo::bool_switch(&this->useGpuHostBufReg),
            "Pin host memory buffers and register them with the GPU runtime for faster transfers "
            "to/from GPU memory.")
/*gp*/	(ARG_GPUIDS_LONG, bpo::value(&this->gpuIDsStr),
			"Comma-separated list of GPU IDs to use for buffer allocation. If no other "
			"option for GPU buffers is given then read/write timings will include copy "
			"to/from GPU buffers. GPU IDs will be assigned round robin to different threads. "
			"When this is given in service mode then the given list will override any list given "
			"by the master, which can be used to bind specific service instances to specific GPUs. "
			"The special value \"" GPUIDS_ALL_ARG "\" is short for the list of all available GPUs. "
			"(Hint: GPU IDs are 0-based; see 'nvidia-smi' or 'rocm-smi' for available GPU IDs.)")
/*gp*/	(ARG_GPUPERSERVICE_LONG, bpo::bool_switch(&this->assignGPUPerService),
			"Assign GPUs round robin to service instances (i.e. one GPU per service) instead of "
			"default round robin to threads (i.e. multiple GPUs per service, if multiple given).")
#endif
/*gr*/  (ARG_GRAPH_LONG, bpo::bool_switch(&this->showGraph),
            "Show a graph of the throughput over time in the phase results. Phases without a block "
            "size (e.g. rmfiles) show the entries per second. The datapoints are based on the live "
            "statistics interval (\"--" ARG_LIVEINTERVAL_LONG "\"), so a phase needs at "
            "least " STRINGIZE(GRAPH_MIN_SAMPLES) " intervals to get a graph. If no \"--"
            ARG_CSVLIVEFILE_LONG "\" is given, the live statistics are written to a csv file in "
            "the same dir as the default \"--" ARG_RESULTSFILE_LONG "\".")
/*gr*/  (ARG_GRAPHHEIGHT_LONG, bpo::value(&this->graphHeight),
            "Height of the \"--" ARG_GRAPH_LONG "\" in lines. "
            "(Default: " STRINGIZE(GRAPH_HEIGHT_DEFAULT) ")")
#ifdef HDFS_SUPPORT
/*hd*/	(ARG_HDFS_LONG, bpo::bool_switch(&this->useHDFS),
			"Use Hadoop HDFS through the official libhdfs. Make sure that CLASSPATH contains "
			"Hadoop XML conf files dir as first value, so that connecting to the \"default\" HDFS "
			"instance works. This can only be used with \"-" ARG_NUMDIRS_SHORT "\" & \"-"
			ARG_NUMFILES_SHORT "\" and a single dir given as argument. (Hint: You might need to "
			"set these environment variables: CLASSPATH=\"$(hadoop classpath)\" "
			"LD_LIBRARY_PATH=\"$JAVA_HOME/lib/server:$HADOOP_HOME/lib/native\" "
			"LIBHDFS_OPTS=\"-Xrs -Xms20g\".)")
#endif
/*ho*/	(ARG_HOSTS_LONG, bpo::value(&this->hostsStr),
			"List of hosts in service mode (separated by comma, space, or newline) for coordinated "
			"benchmark. When this argument is used, this program instance runs in master mode to "
			"coordinate the given service mode hosts. The given number of threads, dirs and files "
			"is per-service then. (Format: hostname[:port])")
/*ho*/	(ARG_HOSTSFILE_LONG, bpo::value(&this->hostsFilePath),
			"Path to file containing line-separated service hosts to use for benchmark. Lines "
			"starting with \"#\" will be ignored. (Format: hostname[:port]) In service mode, the "
            "service appends its own host and port to this file when it starts listening (under a "
            "whole-file lock, so services on a shared file system can register in the same file, "
            "e.g. with \"--" ARG_SERVICEPORT_LONG " 0\"), and the coordinator can then use the file "
            "as its hosts file.")
/*i*/	(ARG_ITERATIONS_LONG "," ARG_ITERATIONS_SHORT, bpo::value(&this->iterations),
			"Number of iterations to run the benchmark. (Default: 1)")
/*in*/  (ARG_INFINITEIOLOOP_LONG, bpo::bool_switch(&this->doInfiniteIOLoop),
            "Let I/O threads run in an infinite repeat loop, i.e. each thread individually "
            "restarts its work from the beginning when it reaches the end of its specified "
            "workload. Terminate this via ctrl+c or by using \"--" ARG_TIMELIMITSECS_LONG "\".")
/*in*/	(ARG_INTERRUPT_LONG, bpo::bool_switch(&this->interruptServices),
			"Interrupt current benchmark phase on given service mode hosts.")
/*io*/	(ARG_IODEPTH_LONG, bpo::value(&this->ioDepth),
			"Depth of I/O queue per thread for asynchronous I/O. Setting this to 2 or higher "
            "turns on async I/O: libaio, or io_uring with \"--" ARG_IOURING_LONG "\"; the "
            "GPU-direct file API uses its batch interface. (Default: 1)")
/*io*/  (ARG_IOURING_LONG, bpo::bool_switch(&this->useIoUring),
            "Use io_uring instead of libaio for asynchronous I/O. Requires \"--"
            ARG_IODEPTH_LONG "\" greater than 1. Some systems disable io_uring by default "
			"(\"sysctl kernel.io_uring_disabled\").")
/*jo*/  (ARG_JOURNALBLOCK_LONG, bpo::value(&this->journalBlockSizeOrigStr),
            "Minimum block size tracked by the write journal (see \"--" ARG_JOURNALDIR_LONG "\"). "
            "All I/O block sizes (\"-" ARG_BLOCK_SHORT "\") must be equal to or an exact multiple "
            "of this, and so must \"--" ARG_FILEOFFSET_LONG "\". A \"--" ARG_FILESIZE_LONG "\" "
            "which is not a multiple of this gets rounded down to the next one. "
            "(Default: 4096; supports base2 suffixes, e.g. \"4K\")")
/*jo*/  (ARG_JOURNALDIR_LONG, bpo::value(&this->journalDirStr),
            "Path to a directory on a separate local file system to hold one write journal "
            "(binary file plus JSON sidecar) per target file/block device, enabling content "
            "verification after a crash/power failure or during a read/write-mix phase. Existing "
            "journals are resumed; missing ones are created. Local mode only; file/block device "
            "targets only. Mutually exclusive with \"--" ARG_INTEGRITYCHECK_LONG "\".")
/*jo*/  (ARG_JOURNALSYNC_LONG, bpo::bool_switch(&this->journalSyncEnabled),
            "Make write journal updates durable via msync(), so that the journal can also be "
            "resumed after a power failure and not just after a process crash. A block is marked "
            "as \"being written\" durably before its data write is issued, and its new content "
            "generation durably after the write completed. This implies \"--" ARG_DIRECTIO_LONG
            "\", because a committed generation is only meaningful if the target write it "
            "describes is durable once it completes. By default, journal updates only go through "
            "the page cache.")
/*jso*/ (ARG_JSONFILE_LONG, bpo::value(&this->resFilePathJSON),
            "Path to file for end results in json format. If the file exists, results will be "
            "appended. (See also \"--" ARG_JSONLIVEFILE_LONG "\" for progress results in json "
            "format.) (EXPERIMENTAL: Output format can still change.) "
            "(Default: Store in \"/var/tmp\" under a subdir that contains the "
            "username.)")
/*la*/	(ARG_BENCHLABEL_LONG, bpo::value(&this->benchLabel),
			"Custom label to identify benchmark run in result files.")
/*la*/	(ARG_LATENCY_LONG, bpo::bool_switch(&this->showLatency),
			"Show minimum, average and maximum latency for read/write operations and entries. "
			"In read and write phases, entry latency includes file open, read/write and close.")
/*la*/	(ARG_LATENCYHISTOGRAM_LONG, bpo::bool_switch(&this->showLatencyHistogram),
			"Show latency histogram. This option also enables the latency histogram in the json "
            "result file (\"--" ARG_JSONFILE_LONG "\").")
/*la*/  (ARG_LATENCYHISTOGRAMGROUPED_LONG, bpo::bool_switch(&this->showLatencyHistogramGrouped),
            "Show consolidated, decade-grouped latency histogram summary. More readable than \"--"
            ARG_LATENCYHISTOGRAM_LONG "\" when latency values have a lot of variance. Full "
            "histogram is available in the json result file (\"--" ARG_JSONFILE_LONG "\").")
/*la*/	(ARG_LATENCYPERCENTILES_LONG, bpo::bool_switch(&this->showLatencyPercentiles),
			"Show latency percentiles.")
/*la*/	(ARG_LATENCYPERCENT9S_LONG, bpo::value(&this->numLatencyPercentile9s),
			"Number of decimal nines to show in latency percentiles. 0 for 99%, 1 for 99.9%, 2 for "
			"99.99% and so on. (Default: 0)")
/*li*/	(ARG_LIMITREAD_LONG, bpo::value(&this->limitReadBpsOrigStr),
			"Per-thread read limit in bytes per second.")
/*li*/	(ARG_LIMITWRITE_LONG, bpo::value(&this->limitWriteBpsOrigStr),
			"Per-thread write limit in bytes per second. (In combination with "
			"\"--" ARG_RWMIXPERCENT_LONG "\" this defines the limit for read+write.)")
/*liv*/	(ARG_BRIEFLIVESTATS_LONG, bpo::bool_switch(&this->useBriefLiveStats),
			"Use brief live statistics format, i.e. a single line instead of full screen stats. "
			"The line gets updated in-place.")
/*liv*/	(ARG_LIVESTATSNEWLINE_LONG, bpo::bool_switch(&this->useBriefLiveStatsNewLine),
			"Use brief live statistics format, i.e. a single line instead of full screen stats. "
			"A new line is written to stderr for each update.")
/*liv*/	(ARG_CSVLIVEFILE_LONG, bpo::value(&this->liveCSVFilePath),
			"Path to file for live progress results in csv format. If the file exists, results "
			"will be appended. This must not be the same file that is given as \"--"
			ARG_CSVFILE_LONG "\". The special value \"" ARG_LIVECSV_STDOUT "\" as filename will "
			"make the CSV get printed to stdout (and all other console prints will get sent to "
			"stderr).")
/*liv*/	(ARG_CSVLIVEEXTENDED_LONG, bpo::bool_switch(&this->useExtendedLiveCSV),
			"Use extended live results csv file. By default, only aggregate results of all worker "
			"threads will be added. This option also adds results of individual threads in "
			"standalone mode or results of individual services in distributed mode.")
/*liv*/	(ARG_LIVEINTERVAL_LONG, bpo::value(&this->liveStatsSleepMS),
			"Update interval for console and csv file live statistics in milliseconds. "
			"(Default: 2000)")
//  live json not implemented yet:
// /*liv*/	(ARG_JSONLIVEFILE_LONG, bpo::value(&this->liveJSONFilePath),
//             "Path to file for live progress results in json format. If the file exists, results "
//             "will be appended. This must not be the same file that is given as \"--"
//             ARG_JSONFILE_LONG "\".")
// /*liv*/	(ARG_JSONLIVEEXTENDED_LONG, bpo::bool_switch(&this->useExtendedLiveJSON),
//             "Use extended live results json file. By default, only aggregate results of all "
//             "worker threads will be added. This option also adds results of individual threads "
//             "in standalone mode or results of individual services in distributed mode.")
/*lo*/	(ARG_LOGLEVEL_LONG, bpo::value(&this->logLevel),
			"Log level. (Default: 0; Verbose: 1; Debug: 2)")
/*ma*/	(ARG_MADVISE_LONG, bpo::value(&this->madviseFlagsOrigStr),
			"When using mmap, provide access hints via madvise(). This value is a comma-separated "
			"list of the following flags: seq, rand, willneed, dontneed, hugepage, nohugepage.")
/*mm*/	(ARG_MMAP_LONG, bpo::bool_switch(&this->useMmap),
			"Do file IO through memory mapping. Mmap writes cannot extend a file beyond its "
			"current size; if you try this, you will cause a Bus Error (SIGBUS). Thus, you "
			"typically use mmap writes together with \"--" ARG_TRUNCTOSIZE_LONG "\" or \"--"
			ARG_PREALLOCFILE_LONG "\". For random read tests, consider using direct IO and adding "
			"an madvise for random access to disable prefetching. But caching is in the nature of "
			"how mmap IO works, so direct IO won't disable caching in this case. Note also that "
			"memory maps count towards the total virtual address limit of a process and "
			"platform. A typical limit is 128TB, seen as 48 bits virtual address size in "
			"\"/proc/cpuinfo\".")
/*N*/	(ARG_NUMFILES_LONG "," ARG_NUMFILES_SHORT, bpo::value(&this->numFilesOrigStr),
			"Number of files per thread per directory. (Default: 1) Example: \""
			"-" ARG_NUMTHREADS_SHORT "2 -" ARG_NUMDIRS_SHORT "3 -" ARG_NUMFILES_SHORT "4\" will "
			"use 2x3x4=24 files.")
/*n*/	(ARG_NUMDIRS_LONG "," ARG_NUMDIRS_SHORT, bpo::value(&this->numDirsOrigStr),
			"Number of directories per thread. This can be 0 to disable creation of any subdirs, "
			"in which case all workers share the given dir. (Default: 1)")
    ;

    netBenchArgs.defineArgs(argsGenericDescription, argsHiddenDescription);
    mpiIoArgs.defineArgs(argsGenericDescription, argsHiddenDescription);

    argsGenericDescription.add_options()
/*no0*/	(ARG_IGNORE0USECERR_LONG, bpo::bool_switch(&this->ignore0USecErrors),
			"Do not warn if worker thread completion time is less than 1 microsecond.")
/*noc*/	(ARG_NOCSVLABELS_LONG, bpo::bool_switch(&this->noCSVLabels),
			"Do not print headline with labels to csv file.")
/*nod*/	(ARG_IGNOREDELERR_LONG, bpo::bool_switch(&this->ignoreDelErrors),
			"Ignore not existing files/dirs in deletion phase instead of treating this as error.")
/*nod*/	(ARG_NODIRECTIOCHECK_LONG, bpo::bool_switch(&this->noDirectIOCheck),
			"Don't check direct IO alignment and minimum block size. Many platforms require "
			"IOs to be aligned to certain minimum block sizes for direct IO.")
/*nof*/	(ARG_NOFDSHARING_LONG, bpo::bool_switch(&this->useNoFDSharing),
			"If benchmark path is a file or block device, let each worker thread open the given "
            "file/bdev separately instead of sharing the same file descriptor among all threads. "
            "(On Windows, each thread always uses its own handle.)")
/*nol*/	(ARG_NOLIVESTATS_LONG, bpo::bool_switch(&this->disableLiveStats),
			"Disable live statistics on console.")
/*nop*/	(ARG_NOPATHEXPANSION_LONG, bpo::bool_switch(&this->disablePathBracketsExpansion),
			"Disable expansion of number lists and ranges in square brackets for given paths.")
/*nor*/ (ARG_NORANDOMALIGN_LONG, bpo::bool_switch(&this->useRandomUnaligned),
            "Do not align offsets to multiples of given block size for random IO.")
/*nos*/	(ARG_NOSVCPATHSHARE_LONG, bpo::bool_switch(&this->noSharedServicePath),
			"Benchmark paths are not shared between service instances. Thus, each service instance "
			"will work on its own full dataset instead of a fraction of the data set.")
/*nu*/	(ARG_NUMHOSTS_LONG, bpo::value(&this->numHosts),
			"Number of hosts to use from given hosts list or hosts file. (Default: use all given "
			"hosts)")
/*of*/  (ARG_FILEOFFSET_LONG, bpo::value(&this->fileOffsetOrigStr),
            "Minimum offset within files/objects/block devices for all read/write operations. The "
            "given \"--" ARG_FILESIZE_LONG "\" is relative to this offset, so e.g. "
            "\"--" ARG_FILEOFFSET_LONG " 100M -" ARG_FILESIZE_SHORT " 50M\" means that all reads "
            "and writes happen in the 50MiB range starting at offset 100MiB. "
            "(Default: 0; supports base2 suffixes, e.g. \"2M\")")
/*op*/	(ARG_OPSLOGPATH_LONG, bpo::value(&this->opsLogPath),
			"Absolute path to logfile for all I/O operations (open, read, ...). In service mode, "
			"the service instances will log their operations locally to the given path. Log is in "
			"JSON format. (Default: disabled)")
/*op*/	(ARG_OPSLOGLOCKING_LONG, bpo::bool_switch(&this->useOpsLogLocking),
			"Use file locking to synchronize appends to \"--" ARG_OPSLOGPATH_LONG "\".")
/*ph*/	(ARG_PHASEDELAYTIME_LONG, bpo::value(&this->nextPhaseDelaySecs),
			"Delay between different benchmark phases in seconds. (Default: 0)")
/*pl*/  (ARG_PLUGINS_LONG, bpo::value(&this->pluginsStr),
            pluginsHelpStr.c_str() )
/*po*/	(ARG_SERVICEPORT_LONG, bpo::value(&this->servicePort),
			"TCP port of background service. 0 lets the OS choose a free port, which the "
            "service prints at start. (Default: " ARGDEFAULT_SERVICEPORT_STR ")")
/*qr*/	(ARG_PREALLOCFILE_LONG, bpo::bool_switch(&this->doPreallocFile),
			"Preallocate file disk space in a write phase via posix_fallocate().")
/*qu*/	(ARG_QUIT_LONG, bpo::bool_switch(&this->quitServices),
			"Quit services on given service mode hosts.")
/*r*/	(ARG_READ_LONG "," ARG_READ_SHORT, bpo::bool_switch(&this->runReadPhase),
			"Read files.")
/*ra*/	(ARG_RAMPSECS_LONG, bpo::value(&this->rampSecs),
            "Warm-up (ramp-up) time in seconds at the start of each write (\"-" ARG_CREATEFILES_SHORT
            "\") and read (\"-" ARG_READ_SHORT "\") phase. Other phases ignore this option. All "
            "counters and latency histograms get reset when the warm-up time has elapsed, so that "
            "only the steady-state remainder of the phase is measured and reported. Every worker "
            "that got work has to outlast the warm-up time, otherwise the phase fails. The warm-up "
            "time is part of (not added to) \"--" ARG_TIMELIMITSECS_LONG "\" and thus has to be "
            "smaller than it. Warm-up intervals are not written to \"--" ARG_CSVLIVEFILE_LONG "\". "
            "(Default: 0 for disabled)")
/*ra*/	(ARG_RANDOMOFFSETS_LONG, bpo::bool_switch(&this->useRandomOffsets),
			"Read/write at random offsets.")
/*ra*/	(ARG_RANDSEEKALGO_LONG, bpo::value(&this->randOffsetAlgo),
			"Random number algorithm for \"--" ARG_RANDOMOFFSETS_LONG "\". Values: \""
			RANDALGO_FAST_STR "\" for high speed but weaker randomness; \""
			RANDALGO_BALANCED_SEQUENTIAL_STR "\" for good balance of speed and randomness; \""
			RANDALGO_STRONG_STR "\" for high CPU cost but strong randomness. "
			"(Default: a special algo for maximum single pass block coverage in write phase for "
			"aligned IO and \"" RANDALGO_BALANCED_SEQUENTIAL_STR "\" for reads and unaligned IO)")
/*ra*/	(ARG_RANDOMAMOUNT_LONG, bpo::value(&this->randomAmountOrigStr),
			"Number of bytes to write/read when using random offsets. Only effective when "
			"benchmark path is a file or block device. (Default: Set to file size)")
/*ra*/	(ARG_RANKOFFSET_LONG, bpo::value(&this->rankOffset),
			"Rank offset for worker threads. (Default: 0)")
/*re*/	(ARG_READINLINE_LONG, bpo::bool_switch(&this->doReadInline),
			"When benchmark path is a directory, read files immediately after write while they are "
			"still open.")
/*re*/  (ARG_RESULTSFILE_LONG, bpo::value(&this->resFilePathTXT),
            "Path to file for human-readable results, similar to console output. If the file "
            "exists, new results will be appended. "
            "(Default: Store in \"/var/tmp\" under a subdir that contains the "
            "username.)")
/*ro*/	(ARG_ROTATEHOSTS_LONG, bpo::value(&this->rotateHostsNum),
			"Number by which to rotate hosts between phases to avoid caching effects. (Default: 0)")
/*rw*/	(ARG_RWMIXPERCENT_LONG, bpo::value(&this->rwMixReadPercent),
			"Percentage of blocks that should be read in a write phase. (Default: 0; Max: 100)")
/*rw*/	(ARG_RWMIXTHREADS_LONG, bpo::value(&this->numRWMixReadThreads),
            "Number of threads that should do reads in a write phase for mixed read/write. The "
            "number given here defines the subset of readers out of the total number of threads "
            "per host (\"-" ARG_NUMTHREADS_SHORT "\"). This assumes that the full dataset has been "
            "precreated via normal write. In S3 mode, this only works in combination with "
            "\"-" ARG_NUMDIRS_SHORT "\" and \"-" ARG_NUMFILES_SHORT "\". Read/write rate balance "
            "can be defined via \"--" ARG_RWMIXTHREADSPCT_LONG "\".")
/*rw*/	(ARG_RWMIXTHREADSPCT_LONG, bpo::value(&this->rwMixThreadsReadPercent),
            "Percentage of reads in a write phase when using \"--" ARG_RWMIXTHREADS_LONG "\". "
            "This implies frequent sleep and wakeup of reader and writer threads to maintain "
            "the given balance ratio and thus might impact the achievable maximum "
            "performance of a host in some scenarios. This needs to be used together with "
            "\"--" ARG_INFINITEIOLOOP_LONG "\" to prevent starvation of the I/O threads that run "
            "at the lower rate. Consider adding \"--" ARG_TIMELIMITSECS_LONG "\") for termination. "
            "(Value range: 1..99)")
/*s*/	(ARG_FILESIZE_LONG "," ARG_FILESIZE_SHORT, bpo::value(&this->fileSizeOrigStr),
			"File size. (Default: 0; supports base2 suffixes, e.g. \"2M\")")
    ;

    s3Args.defineArgs(argsGenericDescription, argsHiddenDescription);

    argsGenericDescription.add_options()
/*se*/	(ARG_RUNASSERVICE_LONG, bpo::bool_switch(&this->runAsService),
			"Run as service for distributed mode, waiting for requests from master.")
#ifdef SPDK_SUPPORT
/*sp*/	(ARG_SPDKCONFJSON_LONG, bpo::value(&this->spdkConfJSON),
            "JSON config for SPDK NVMe-oF initiator mode.")
/*sp*/	(ARG_SPDKCONFFILE_LONG, bpo::value(&this->spdkConfFile),
            "File to load JSON config from for SPDK NVMe-oF initiator mode.")
#endif // SPDK_SUPPORT
/*sh*/	(ARG_FILESHARESIZE_LONG, bpo::value(&this->fileShareSizeOrigStr),
			"In custom tree mode, this defines the file size as of which files are no longer "
			"exclusively assigned to a thread. This means multiple threads read/write different "
			"parts of files that exceed the given size. "
			"(Default: 0, which means " FILESHAREBLOCKFACTOR_STR " x blocksize)")
/*st*/	(ARG_STATFILES_LONG, bpo::bool_switch(&this->runStatFilesPhase),
			"Run file stat benchmark phase.")
/*st*/	(ARG_STATFILESINLINE_LONG, bpo::bool_switch(&this->doStatInline),
			"When benchmark path is a directory, stat files immediately after open in a write or "
			"read phase.")
/*st*/	(ARG_STARTTIME_LONG, bpo::value(&this->startTime),
			"Start time of first benchmark in UTC seconds since the epoch. Intended to synchronize "
			"start of benchmarks on different hosts, assuming they use synchronized clocks. "
			"(Hint: Try 'date +%s' to get seconds since the epoch.)")
/*st*/  (ARG_STRIDEDACCESS_LONG, bpo::bool_switch(&this->useStridedAccess),
            "Use strided read/write access pattern. Only available if given benchmark paths are "
            "files or block devices. Cannot be used with a block size mix.")
/*sv*/	(ARG_SHOWSVCELAPSED_LONG, bpo::bool_switch(&this->showServicesElapsed),
            "Legacy way to set \"--" ARG_SVCSTATS_LONG " " ARG_SVCSTATS_ELAPSED_NAME "\".")
/*sv*/  (ARG_SHOWSVCMINMAX_LONG, bpo::bool_switch(&this->showServicesMinMax),
            "Legacy way to set \"--" ARG_SVCSTATS_LONG " " ARG_SVCSTATS_MINMAX_NAME "\".")
/*sv*/	(ARG_SVCSHOWPING_LONG, bpo::bool_switch(&this->svcShowPing),
            "Legacy way to set \"--" ARG_SVCSTATS_LONG " " ARG_SVCSTATS_PING_NAME "\".")
/*sv*/  (ARG_SVCSTATS_LONG, bpo::value(&this->svcStatsOrigStr),
            "Per-service statistics of a distributed run in the result table on the console and in "
            "the json result file. This value is a comma-separated list of the following: "
            "\"" ARG_SVCSTATS_ELAPSED_NAME "\" for the completion time of each service instance "
            "ordered by slowest thread; \"" ARG_SVCSTATS_LAT_NAME "\" for the min/avg/max latency "
            "of each service instance; \"" ARG_SVCSTATS_PERCENT_NAME "\" for the latency "
            "percentiles of each service instance (see \"--" ARG_LATENCYPERCENT9S_LONG "\"); "
            "\"" ARG_SVCSTATS_LATHISTO_NAME "\" for the latency histogram of each service instance "
            "(json result file only); \"" ARG_SVCSTATS_MINMAX_NAME "\" for the service instances "
            "with the lowest and the highest IOPS and throughput (rate and host name, plus the "
            "average over the services) based on each service's own completion time, in netbench "
            "mode separately for servers and clients; \"" ARG_SVCSTATS_PING_NAME "\" for the "
            "response time of each service instance in the fullscreen live stats; "
            "\"" ARG_SVCSTATS_ALL_NAME "\" for all of these.")
/*sv*/  (ARG_SVCPASSWORDFILE_LONG, bpo::value(&this->svcPasswordFile),
            "Path to a text file containing a single line of text as shared secret between service "
            "instances and master. This is to prevent unauthorized requests to service instances.")
/*sv*/	(ARG_SVCUPDATEINTERVAL_LONG, bpo::value(&this->svcUpdateIntervalMS),
			"Update retrieval interval for service hosts in milliseconds. (Default: 500)")
/*sv*/	(ARG_SVCREADYWAITSECS_LONG, bpo::value(&this->svcReadyWaitSec),
			"Wait time (in seconds) for service instances to become ready. (Default: 5)")
/*sy*/	(ARG_SYNCPHASE_LONG, bpo::bool_switch(&this->runSyncPhase),
			"Sync Linux kernel page cache to stable storage before/after each phase.")
/*t*/	(ARG_NUMTHREADS_LONG "," ARG_NUMTHREADS_SHORT, bpo::value(&this->numThreads),
			"Number of I/O worker threads. (Default: 1)")
/*ti*/	(ARG_TIMELIMITSECS_LONG, bpo::value(&this->timeLimitSecs),
			"Time limit in seconds for each benchmark phase. If the limit is exceeded for a phase "
			"then no further phases will run. (Default: 0 for disabled)")
/*tr*/	(ARG_TREEFILE_LONG, bpo::value(&this->treeFilePath),
			"The path to a treefile containing a list of dirs and filenames to use. This is called "
			"\"custom tree mode\" and enables testing with mixed file sizes. The general benchmark "
			"path needs to be a directory. Paths contained in treefile are used relative to the "
			"general benchmark directory. The elbencho-scan-path tool is a way to create a "
			"treefile based on an existing data set. Otherwise, options are similar to \"--"
			ARG_HELPMULTIFILE_LONG "\" with the exception of file size and number of dirs/files, "
			"as these are defined in the treefile. (Note: The file list will be split across "
			"worker threads, but dir create/delete is not fully parallel, so don't use this for "
			"dir create/delete performance testing.) (Note: In this mode, the write/read phase "
            "files counter only counts files that have not been split across multiple workers.)")
/*tr*/	(ARG_TREERANDOMIZE_LONG, bpo::bool_switch(&this->useCustomTreeRandomize),
			"In custom tree mode: Randomize file order. Default is order by file size.")
/*tr*/	(ARG_TREEROUNDROBIN_LONG, bpo::bool_switch(&this->useCustomTreeRoundRobin),
            "In custom tree mode: Assign file blocks round-robin to workers. Default is to "
            "maximize consecutive ranges per worker.")
/*tr*/	(ARG_TREEROUNDUP_LONG, bpo::value(&this->treeRoundUpSizeOrigStr),
			"When loading a treefile, round up all contained file sizes to a multiple of the given "
			"size. This is useful for \"--" ARG_DIRECTIO_LONG "\" with its alignment requirements "
			"on many platforms. (Default: 0 for disabled)")
/*tr*/  (ARG_TREESCAN_LONG, bpo::value(&this->treeScanPath),
            "Path to scan on startup. The discovered entries will be stored in a treefile and "
            "the resulting treefile will be used for the run. Path can be a directory on a POSIX "
            "filesystem (\"file:///mnt/mystorage\") or an S3 bucket with optional prefix "
            "(\"s3://mybucket/myprefix\"). The location of the generated treefile can be changed "
            "from the default in \"/var/tmp\" by setting \"--" ARG_TREEFILE_LONG "\". The scan "
            "runs single-threaded. In case of a distributed run with services, the master instance "
            "(i.e. the host from which the test gets submitted) will run the scan. Only regular "
            "files will be used, symlinks and other special files will be ignored. S3 prefix from "
            "scan will not be stored in the treefile, so use \"--" ARG_S3OBJECTPREFIX_LONG "\" to "
            "set/change prefix for benchmark runs.")
/*tr*/	(ARG_TRUNCATE_LONG, bpo::bool_switch(&this->doTruncate),
			"Truncate files to 0 size when opening for writing.")
/*tr*/	(ARG_TRUNCTOSIZE_LONG, bpo::bool_switch(&this->doTruncToSize),
			"Truncate files to given \"--" ARG_FILESIZE_LONG "\" via ftruncate() when opening for "
			"writing. If the file previously was larger then the remainder is discarded.")
/*ve*/	(ARG_INTEGRITYCHECK_LONG, bpo::value(&this->integrityCheckSalt),
			"Enable data integrity check. Writes sum of given 64bit salt plus current 64bit offset "
			"as file or block device content, which can afterwards be verified in a read phase "
			"using the same salt (e.g. \"1\"). Different salt values can be used to ensure "
			"different contents when running multiple consecutive write and read verifications. "
			"(Default: 0 for disabled)")
/*ve*/	(ARG_VERIFYDIRECT_LONG, bpo::bool_switch(&this->doDirectVerify),
			"Verify data integrity by reading each block directly after writing. Use together with "
			"\"--" ARG_INTEGRITYCHECK_LONG "\", \"--" ARG_CREATEFILES_LONG "\".")
/*ve*/	(ARG_VERSION_LONG, "Show version and included optional build features.")
/*w*/	(ARG_CREATEFILES_LONG "," ARG_CREATEFILES_SHORT,
			bpo::bool_switch(&this->runCreateFilesPhase),
			"Write files. Create them if they don't exist.")
#ifdef LIBNUMA_SUPPORT
/*zo*/	(ARG_NUMAZONES_LONG, bpo::value(&this->numaZonesStr),
			"Comma-separated list of NUMA zones to bind this process to. If multiple zones are "
			"given, then worker threads are bound round-robin to the zones. The special value "
			"\"" NUMAZONES_ALL_ARG "\" is short for the list of all available NUMA zones. "
			"(Hint: See 'lscpu' for available NUMA zones.)")
#endif // LIBNUMA_SUPPORT
    ;

    for(Plugin* plugin : PluginRegistry::getAll() )
    {
        bpo::options_description pluginDescription(
            std::string("Plugin \"") + plugin->getName() + "\": " + plugin->getDescription(),
            TerminalTk::getTerminalLineLength(80) );

        plugin->defineArgs(pluginDescription);

        if(!pluginDescription.options().empty() )
            argsGenericDescription.add(pluginDescription);
    }

    checkDuplicateArgNames();
}

/**
 * Set default values for not provided command line args.
 */
void ProgArgs::defineDefaults()
{
	/* We define defaults here, because defining them as argsDescription will make them appear in
		the auto-generated help output in an ugly way. */

    s3Args.defineDefaults();
    netBenchArgs.defineDefaults();
    mpiIoArgs.defineDefaults();

    for(Plugin* plugin : PluginRegistry::getAll() )
        plugin->defineDefaults();

    // variable names in alphabetical order...

    this->assignGPUPerService = false;
    this->benchMode = BenchMode_UNDEFINED;
    this->blockSize = 1024*1024;
    this->blockSizeOrigStr = "1M";
    this->blockVarianceAlgo = RANDALGO_FAST_STR;
    this->blockVariancePercent = 100;
    this->disableLiveStats = false;
    this->disablePathBracketsExpansion = false;
    this->doDirectVerify = false;
    this->doDirSharing = false;
    this->doInfiniteIOLoop = false;
    this->doPreallocFile = false;
    this->doReadInline = false;
    this->doReverseSeqOffsets = false;
    this->doStatInline = false;
    this->doTruncate = false;
    this->doTruncToSize = false;
    this->fadviseFlags = 0;
    this->fileOffset = 0;
    this->fileOffsetOrigStr = "0";
    this->fileShareSize = 0;
    this->fileShareSizeOrigStr = "0";
    this->fileSize = 0;
    this->fileSizeOrigStr = "0";
    this->flockType = 0;
    this->graphHeight = GRAPH_HEIGHT_DEFAULT;
    this->ignore0USecErrors = false;
    this->ignoreDelErrors = false;
    this->integrityCheckSalt = 0;
    this->interruptServices = false;
    this->ioDepth = 1;
    this->iterations = 1;
    this->journalBlockSizeOrigStr = "4K";
    this->journalDirStr = "";
    this->journalSyncEnabled = false;
    this->limitReadBps = 0;
    this->limitReadBpsOrigStr = "0";
    this->limitWriteBps = 0;
    this->limitWriteBpsOrigStr = "0";
    this->liveStatsSleepMS = 2000;
    this->logLevel = Log_NORMAL;
    this->madviseFlags = 0;
    this->nextPhaseDelaySecs = 0;
    this->noCSVLabels = false;
    this->noDirectIOCheck = false;
    this->noSharedServicePath = false;
    this->numDataSetThreads = numThreads; // internally set for service mode
    this->numDirs = 1;
    this->numDirsOrigStr = "1";
    this->numFiles = 1;
    this->numFilesOrigStr = "1";
    this->numHosts = -1;
    this->numLatencyPercentile9s = 0;
    this->numRWMixReadThreads = 0;
    this->numThreads = 1;
    this->quitServices = false;
    this->rampSecs = 0;
    this->randOffsetAlgo = ""; /* empty means full coverage for
        writes, balanced_single for reads, but we currently don't want to use full coverage algo */
    this->rotateHostsNum = 0;
    this->randomAmount = 0;
    this->randomAmountOrigStr = "0";
    this->rankOffset = 0;
    this->runCreateDirsPhase = false;
    this->runCreateFilesPhase = false;
    this->runDeleteDirsPhase = false;
    this->runDeleteFilesPhase = false;
    this->runAsService = false;
    this->runDropCachesPhase = false;
    this->runReadPhase = false;
    this->runStatFilesPhase = false;
    this->runServiceInForeground = false;
    this->runSyncPhase = false;
    this->rwMixReadPercent = 0;
    this->rwMixThreadsReadPercent = 0;
    this->servicePort = ARGDEFAULT_SERVICEPORT;
    this->startTime = 0;
    this->stdoutDupFD = -1;
    this->showAllElapsed = false;
    this->showCPUUtilization = false;
    this->showDirStats = false;
    this->showGraph = false;
    this->showLatency = false;
    this->showLatencyHistogram = false;
    this->showLatencyHistogramGrouped = false;
    this->showLatencyPercentiles = false;
    this->showServicesElapsed = false;
    this->showServicesLatency = false;
    this->showServicesLatHisto = false;
    this->showServicesLatPercentiles = false;
    this->showServicesMinMax = false;
    this->showThroughputBase10 = false;
    this->svcReadyWaitSec = 5;
    this->svcShowPing = false;
    this->svcUpdateIntervalMS = 500;
    this->timeLimitSecs = 0;
    this->useAlternativeHTTPService = false;
    this->useRWMixPercent = false;
    this->useBriefLiveStats = false;
    this->useBriefLiveStatsNewLine = false;
    this->useCustomTreeRandomize = false;
    this->useCustomTreeRoundRobin = false;
    this->useGpuFileApi = false;
    this->useGpuFileDriverOpen = false;
    this->useGpuHostBufReg = false;
    this->useDirectIO = false;
    this->useExtendedLiveCSV = false;
    this->useExtendedLiveJSON = false;
    this->useGpuFileBufReg = false;
    this->useHDFS = false;
    this->useIoUring = false;
    this->useMmap = false;
    this->useNoFDSharing = false;
    this->useOpsLogLocking = false;
    this->useRandomOffsets = false;
    this->useRandomUnaligned = false;
    this->useRWMixReadThreads = false;
    this->useStridedAccess = false;
    this->treeRoundUpSize = 0;
    this->treeRoundUpSizeOrigStr = "0";
}

/**
 * Find bool progam args that got set to "false" on command line.
 *
 * Background: Boost program options can only set bool args to true. The alternative way of setting
 * values does not work with non-option args like paths. Thus, we need a work-around to provide
 * a way to override bool values (like enabled direct IO) from the command line if they are are set
 * in a config file...
 *
 * This intercepts command line arguments to manually process boolean overrides (e.g. "--direct=0"
 * or "-r=false").
 * It strips out explicitly disabled booleans and normalizes explicitly enabled booleans so that
 * boost::program_options can process them safely without complaining about a value for a bool
 * option that should not have a value.
 * This way, we can later filter them out when we read the config file, so that they never get set
 * to true.
 *
 * Note: Intentionally different from boost's "bpo::value<bool>" with "->implicit_value", here we
 *  only allow values within the same arg, not as a separate arg, to avoid any ambiguity with
 *  non-option arguments like benchmark paths in the args list.
 *
 * @param outModifiedArgv argv without the bool options with values, which would be seen as invalid
 *			by the boost option parser.
 * @param outDisabledBoolArgs the overriden bool options that shall not be used from a config file
 */
void ProgArgs::interceptBoolArgOverrides(const bpo::options_description& argsDescription,
    StringVec& outModifiedArgsStrings, std::vector<const char*>& outModifiedArgv,
    StringSet& outDisabledBoolArgs)
{
    for( int i = 0; i < argc; ++i )
    {
        std::string argStr = argv[i];

        // look for options with an '=' sign
        size_t eqPos = argStr.find( '=' );
        if( eqPos != std::string::npos && argStr.rfind( "-", 0 ) == 0 )
        {
            std::string key;
            std::string val = argStr.substr( eqPos + 1 );
            const bpo::option_description* optDesc = nullptr;

            if( argStr.rfind( "--", 0 ) == 0 )
            { // long option: e.g. "--direct=0" or "--write=false"
                key = argStr.substr( 2, eqPos - 2 );
                optDesc = argsDescription.find_nothrow( key, true ); // true = allow approx match
            }
            else
            if( eqPos == 2 )
            { // short option: e.g. "-r=0" or "-w=false"
                key = argStr.substr( 0, 2 ); // Includes the dash: "-r"
                optDesc =
                    argsDescription.find_nothrow( key, false ); // strict match for short options
            }

            // check if this key corresponds to a known bool_switch
            if( optDesc && optDesc->semantic()->max_tokens() == 0 )
            {
                std::string canonicalName = optDesc->long_name(); // safely gets "read" from "-r"

                if( val == "0" || val == "false" || val == "no" || val == "off" )
                {
                    outDisabledBoolArgs.insert( canonicalName ); // remember it was disabled

                    continue; // omit this disabled bool arg from modifiedArgv
                }
                else
                if( val == "1" || val == "true" || val == "yes" || val == "on" )
                { // having the option set without a value is equivalent to true, so remove value
                    outModifiedArgsStrings.push_back( "--" + canonicalName );
                    outModifiedArgv.push_back( outModifiedArgsStrings.back().c_str() );

                    continue;
                }
            }
        }

        // this is not an intercepted bool argument, so keep it as-is
        outModifiedArgv.push_back( argv[i] );
    }
}

/**
 * Initialize benchmark mode based on user config.
 *
 * Note: This is not called by services during bench phase prep, thus init of benchPathType is
 * separate in initBenchPathType and (for posix) prepareBenchPathFDsVec.
 */
void ProgArgs::initBenchMode()
{
    StringVec benchPathsVecTmp;

    /* note: at this point, normal benchPathsVec init is not done yet, so it is still empty. thus,
        we grab a copy directly from the command line arguments here. */

    if(argsVariablesMap.count(ARG_BENCHPATHS_LONG) )
        benchPathsVecTmp = argsVariablesMap[ARG_BENCHPATHS_LONG].as<StringVec>();

    if(StringTk::checkForPrefix(benchPathsVecTmp, BENCHPATH_PREFIX_POSIX) )
        benchMode = BenchMode_POSIX;
    else
    if(StringTk::checkForPrefix(benchPathsVecTmp, BENCHPATH_PREFIX_S3) ||
        !s3Args.getS3EndpointsStr().empty() )
        benchMode = BenchMode_S3;
    else
    if(useHDFS)
        benchMode = BenchMode_HDFS;
    else
    if(netBenchArgs.getUseNetBench() )
        benchMode = BenchMode_NETBENCH;
    else
    if(!spdkConfFile.empty() || !spdkConfJSON.empty() )
        benchMode = BenchMode_SPDK;
    else
    if(mpiIoArgs.getUseMpiIo() )
        benchMode = BenchMode_MPIIO;

    // default to posix mode if no other mode is set explicitly and not running as service
    if( (benchMode == BenchMode_UNDEFINED) && !runAsService)
        benchMode = BenchMode_POSIX;

    LOGGER(Log_DEBUG, "Benchmark mode: " << TranslatorTk::benchModeToModeName(benchMode) <<
        std::endl);
}

/**
 * Initialize implicit values that depend e.g. on user config but are not directly given as user
 * config values.
 *
 * NOTE: initBenchMode() must be called before this function.
 */
void ProgArgs::initImplicitValues()
{
	/* note: boost bool type options are always present in map (because they default to false), so
	    can't just be checked via argsVariablesMap.count(). */

    // sanity check: should never happen
	if( (benchMode == BenchMode_UNDEFINED) && !runAsService)
        throw ProgException(std::string(__func__) + ": Internal error: "
            "Cannot initialize implicit values without benchmark mode being set.");

    /* stdout reroute. has to be done as early as possible before any other message gets printed
         to stdout. */
    if(liveCSVFilePath == ARG_LIVECSV_STDOUT)
    {
        /* copy stdout fd, so that e.g. live csv output can still use it, while all other normal
            messages will go to stderr. */
        stdoutDupFD = dup(STDOUT_FILENO);
        if(stdoutDupFD == -1)
            throw ProgException(std::string("Unable to duplicate stdout file descriptor. ") +
                "SysErr: " + strerror(errno) );

        // override stdout with stderr, so that all normal log messages go to stderr
        dup2(STDERR_FILENO, STDOUT_FILENO);
    }

    if(!runAsService)
    {
        std::string userResDir = RESFILE_DIR_USER_DEFAULT;

        mkdir(userResDir.c_str(), S_IRWXU);

        if(resFilePathTXT.empty() )
            resFilePathTXT = userResDir + "/" + RESFILE_TXT_NAME_DEFAULT;

        if(resFilePathCSV.empty() )
            resFilePathCSV = userResDir + "/" + RESFILE_CSV_NAME_DEFAULT;

        if(resFilePathJSON.empty() )
            resFilePathJSON = userResDir + "/" + RESFILE_JSON_NAME_DEFAULT;

        // the graph needs the live stats intervals, which only run with a live csv file
        if(showGraph && liveCSVFilePath.empty() )
            liveCSVFilePath = userResDir + "/" + RESFILE_LIVECSV_NAME_DEFAULT;
    }

	if(argsVariablesMap.count(ARG_RWMIXPERCENT_LONG) )
		useRWMixPercent = true;

	if(argsVariablesMap.count(ARG_RWMIXTHREADS_LONG) )
		useRWMixReadThreads = true;

	numRWMixReadThreads = std::min(numRWMixReadThreads, numThreads);

    // compatibility aliases of the GPU options (only defined in CUDA builds)
    if(argsVariablesMap.count(ARG_CUFILE_LONG) )
        useGpuFileApi = true;
    if(argsVariablesMap.count(ARG_CUFILEDRIVEROPEN_LONG) )
        useGpuFileDriverOpen = true;
    if(argsVariablesMap.count(ARG_CUHOSTBUFREG_LONG) )
        useGpuHostBufReg = true;
    if(argsVariablesMap.count(ARG_GDSBUFREG_LONG) )
        useGpuFileBufReg = true;

    if(argsVariablesMap.count(ARG_GPUDIRECT_LONG) ||
        argsVariablesMap.count(ARG_GPUDIRECTSSTORAGE_LONG) )
    {
        useDirectIO = true;
        useGpuFileApi = true;
        useGpuFileBufReg = true;
    }

	if(useBriefLiveStatsNewLine)
		useBriefLiveStats = true;

    // csv file: remove commas from user-defined label
	benchLabelNoCommas = benchLabel;
	std::replace(benchLabelNoCommas.begin(), benchLabelNoCommas.end(), ',', ' ');

    netBenchArgs.initImplicitValues(*this);

	if(integrityCheckSalt && blockVariancePercent)
	{
		if(runCreateFilesPhase)
			LOGGER(Log_VERBOSE, "NOTE: Integrity check disables block variance." << std::endl);

		blockVariancePercent = 0;
	}

    /* a journal decides a block's expected content just like the integrity check does, so block
        variance would only compete with it and gets disabled the same way */
    if(!journalDirStr.empty() && blockVariancePercent)
    {
        if(runCreateFilesPhase)
            LOGGER(Log_VERBOSE, "NOTE: Journaled data verification disables block variance."
                << std::endl);

        blockVariancePercent = 0;
    }

#if !defined(__APPLE__)
    /* Durable journal updates are only worth anything if the target writes are durable when they
        complete: otherwise a committed generation can reach the disk while the data it describes
        is still in the page cache, which after a power failure looks exactly like corruption.
        (Not on macOS, where direct IO does not exist and would be rejected further down.) */
    if(journalSyncEnabled && !useDirectIO)
    {
        LOGGER(Log_VERBOSE, "NOTE: Durable journal updates require the target writes to be "
            "durable on completion. Enabling \"--" ARG_DIRECTIO_LONG "\"." << std::endl);

        useDirectIO = true;
    }
#endif // !apple

	loadServicePasswordFile(); // sets svcPasswordHash

    s3Args.initImplicitValues(*this);

    if(!treeScanPath.empty() && treeFilePath.empty() )
        treeFilePath = TREESCAN_OUTFILE_DEFAULT;

    if(!disableLiveStats && (stdoutDupFD != -1) )
    {
        LOGGER(Log_DEBUG, "Disabling live statistics because stdout has been re-routed." <<
            std::endl);

        disableLiveStats = true;
    }

}

/**
 * Convert human strings/units to machine units. This includes conversion of unit suffixes
 * (e.g. "4K") to actual numbers and human flags (e.g. madvise=rand,hugepage) to combined numeric
 * flags values.
 */
void ProgArgs::convertUnitStrings()
{
    applyBlockSizeStr();
    fileSize = UnitTk::numHumanToBytesBinary(fileSizeOrigStr, false);
    fileOffset = UnitTk::numHumanToBytesBinary(fileOffsetOrigStr, false);
    numDirs = UnitTk::numHumanToBytesBinary(numDirsOrigStr, false);
    numFiles = UnitTk::numHumanToBytesBinary(numFilesOrigStr, false);
    randomAmount = UnitTk::numHumanToBytesBinary(randomAmountOrigStr, false);
    fileShareSize = UnitTk::numHumanToBytesBinary(fileShareSizeOrigStr, false);
    treeRoundUpSize = UnitTk::numHumanToBytesBinary(treeRoundUpSizeOrigStr, false);
    journalBlockSize = UnitTk::numHumanToBytesBinary(journalBlockSizeOrigStr, false);
    limitReadBps = UnitTk::numHumanToBytesBinary(limitReadBpsOrigStr, false);
    limitWriteBps = UnitTk::numHumanToBytesBinary(limitWriteBpsOrigStr, false);

    netBenchArgs.convertUnitStrings();
    s3Args.convertUnitStrings();

    fadviseFlags = TranslatorTk::fadviseArgsStrToFlags(fadviseFlagsOrigStr);
    madviseFlags = TranslatorTk::madviseArgsStrToFlags(madviseFlagsOrigStr);
    flockType = TranslatorTk::flockArgsStrToType(flockTypeOrigStr);

    applySvcStatsStr();
}

/**
 * Set the per-service stats flags from the "--svcstats" list. The legacy options set the same
 * flags, so this only adds.
 *
 * @throw ProgException on invalid list element.
 */
void ProgArgs::applySvcStatsStr()
{
    StringVec svcStatsVec;

    boost::split(svcStatsVec, svcStatsOrigStr, boost::is_any_of(SVCSTATSLIST_DELIMITERS),
        boost::token_compress_on);

    for(const std::string& svcStat : svcStatsVec)
    {
        const bool all = (svcStat == ARG_SVCSTATS_ALL_NAME);

        if(svcStat.empty() )
            continue;
        else
        if(all || (svcStat == ARG_SVCSTATS_ELAPSED_NAME) )
            showServicesElapsed = true;

        if(all || (svcStat == ARG_SVCSTATS_LAT_NAME) )
            showServicesLatency = true;

        if(all || (svcStat == ARG_SVCSTATS_LATHISTO_NAME) )
            showServicesLatHisto = true;

        if(all || (svcStat == ARG_SVCSTATS_MINMAX_NAME) )
            showServicesMinMax = true;

        if(all || (svcStat == ARG_SVCSTATS_PERCENT_NAME) )
            showServicesLatPercentiles = true;

        if(all || (svcStat == ARG_SVCSTATS_PING_NAME) )
            svcShowPing = true;

        if(!all && (svcStat != ARG_SVCSTATS_ELAPSED_NAME) && (svcStat != ARG_SVCSTATS_LAT_NAME) &&
            (svcStat != ARG_SVCSTATS_LATHISTO_NAME) && (svcStat != ARG_SVCSTATS_MINMAX_NAME) &&
            (svcStat != ARG_SVCSTATS_PERCENT_NAME) && (svcStat != ARG_SVCSTATS_PING_NAME) )
            throw ProgException("Invalid \"--" ARG_SVCSTATS_LONG "\" value: " + svcStat);
    }
}

/**
 * Check parsed args and assign internal values.
 *
 * @throw ProgException if a problem is found.
 */
void ProgArgs::checkArgs()
{
	// parse/apply numa zone as early as possible to have all further allocations in right zone
	parseNumaZones();
	parseCPUCores();
	netBenchArgs.parseNetDevs(runAsService);
	parsePlugins();

    if(!graphHeight)
    {
        throw ProgException("\"--" ARG_GRAPHHEIGHT_LONG "\" must be at least 1.");
    }

	if(runAsService)
	{
		numThreads = 0; // master will set the actual number, so no reason to start with high num
		numDataSetThreads = numThreads;

		// service mode and host list for coordinated master mode are mutually exclusive
		if(!hostsStr.empty() )
			throw ProgException("Service mode and host list definition are mutually exclusive.");

        if(!journalDirStr.empty() )
            throw ProgException("Journaled data verification (\"--" ARG_JOURNALDIR_LONG "\") is "
                "not supported in service mode.");

        /* a service rank under mpirun got the coordinator's command line, so it must not write
            the coordinator's result files (the ops log stays, as the I/O happens here) */
        if(MpiLauncher::isAutoService() )
        {
            resFilePathTXT.clear();
            resFilePathCSV.clear();
            resFilePathJSON.clear();
            liveCSVFilePath.clear();
        }

		// check/apply override of benchmark paths
		if(argsVariablesMap.count(ARG_BENCHPATHS_LONG) )
			benchPathsVec = argsVariablesMap[ARG_BENCHPATHS_LONG].as<StringVec>();

		if(!benchPathsVec.empty() )
		{
			LOGGER(Log_NORMAL, "NOTE: Benchmark paths given. These paths will be used instead of "
				"any paths provided by master." << std::endl);
			benchPathsServiceOverrideVec = benchPathsVec;
		}

		// check/apply override of GPU IDs
		if(!gpuIDsStr.empty() )
		{
			LOGGER(Log_NORMAL, "NOTE: GPU IDs given. These GPU IDs will be used instead of any GPU "
				"ID list provided by master." << std::endl);
			gpuIDsServiceOverride = gpuIDsStr;
		}

		return;
	}

	///////////// if we get here, we are not running as service...

	parseHosts();
	parseGPUIDs();
	parseRandAlgos();
	s3Args.parseEndpoints(*this);
    loadSpdkConfigFile();

    if(!journalDirStr.empty() && !hostsVec.empty() )
    {
        throw ProgException("Journaled data verification (\"--" ARG_JOURNALDIR_LONG "\") is not "
            "supported together with \"--" ARG_HOSTS_LONG "\" (distributed mode).");
    }

	if( (interruptServices || quitServices) && hostsVec.empty() )
		throw ProgException("Service interruption/termination requires a host list.");

	if(interruptServices || quitServices)
		return; // interruption does not require any args except for host list

	parseAndCheckPaths();

	if(!numThreads)
		throw ProgException("Number of threads may not be zero.");

	if(!iterations)
		throw ProgException("Number of iterations may not be zero.");

    // a negative value wraps around and would overflow the timer deadline
    if(rampSecs > RAMPSECS_MAX)
        throw ProgException("\"--" ARG_RAMPSECS_LONG "\" may not be negative or larger than " +
            std::to_string(RAMPSECS_MAX) + " seconds (one year).");

    if(rampSecs && timeLimitSecs && (rampSecs >= timeLimitSecs) )
        throw ProgException("\"--" ARG_RAMPSECS_LONG "\" has to be smaller than \"--"
            ARG_TIMELIMITSECS_LONG "\", because the warm-up time is part of the phase time "
            "limit.");

	numDataSetThreads = (!hostsVec.empty() && getIsServicePathShared() ) ?
		(numThreads * hostsVec.size() ) : numThreads;

	if(!fileShareSize)
		fileShareSize = FILESHAREBLOCKFACTOR * blockSize;

    s3Args.updateFileShareSizeForInfiniteLoop(*this);

	scanCustomTree();

	loadCustomTreeFile();

    s3Args.precreateMpuSharingUploadIDs(*this); // requires customTree to be initialized

	if(useGpuFileApi && (ioDepth > 1) && (benchMode != BenchMode_S3) )
    { // async GPU-direct I/O goes through the batch API of cuFile/hipFile (GpuFileBatchEngine)
        if(ioDepth > GPUFILE_BATCH_MAX_DEPTH)
            throw ProgException("GPU-direct file API (cuFile/hipFile) batch queue supports at "
                "most " + std::to_string(GPUFILE_BATCH_MAX_DEPTH) + " entries per thread "
                "(\"--" ARG_IODEPTH_LONG "\"). Given: " + std::to_string(ioDepth) );

        for(const auto& sizeAndWeight : blockSizeMix.getSizesAndWeights() )
            if( (sizeAndWeight.first % GPUFILE_BATCH_ALIGN) != 0)
                throw ProgException("Block size for GPU-direct file API batch I/O "
                    "(\"--" ARG_IODEPTH_LONG "\" > 1) is not a multiple of required size. "
                    "Block size: " + std::to_string(sizeAndWeight.first) + "; "
                    "Required size: " + std::to_string(GPUFILE_BATCH_ALIGN) );

        if( (fileOffset % GPUFILE_BATCH_ALIGN) != 0)
            throw ProgException("Offset for GPU-direct file API batch I/O "
                "(\"--" ARG_IODEPTH_LONG "\" > 1) is not a multiple of required size. "
                "Offset: " + std::to_string(fileOffset) + "; "
                "Required size: " + std::to_string(GPUFILE_BATCH_ALIGN) );

        if(!useGpuFileDriverOpen)
        { // the batch handle gets set up in worker preparation, before the first file handle
            LOGGER(Log_VERBOSE, "NOTE: GPU-direct file API batch I/O requires the driver to be "
                "opened explicitly. Enabling \"--" ARG_GPUFILEDRIVEROPEN_LONG "\"." << std::endl);

            useGpuFileDriverOpen = true;
        }
    }

    if(useIoUring)
    {
#ifndef LIBURING_SUPPORT
        throw ProgException("io_uring requested (\"--" ARG_IOURING_LONG "\"), but this executable "
            "was built without liburing support.");
#endif // LIBURING_SUPPORT

        if(ioDepth < 2)
            throw ProgException("io_uring (\"--" ARG_IOURING_LONG "\") requires "
                "\"--" ARG_IODEPTH_LONG "\" greater than 1.");

        if( (benchMode != BenchMode_POSIX) || useGpuFileApi || useMmap)
            throw ProgException("io_uring (\"--" ARG_IOURING_LONG "\") is only available for "
                "asynchronous POSIX file and block device I/O, not for S3, HDFS, SPDK, MPI-IO, "
                "netbench, memory mapped I/O or the GPU-direct file API.");
    }

	if(useGpuFileApi && !useDirectIO)
	{
		LOGGER(Log_NORMAL,
			"NOTE: GPU-direct file API requires direct IO. "
			"Enabling \"--" ARG_DIRECTIO_LONG "\"." << std::endl);

		useDirectIO = true;
	}

    netBenchArgs.checkArgs(*this);
    mpiIoArgs.checkArgs(*this);

	if( (useRandomOffsets + useStridedAccess + doReverseSeqOffsets) > 1)
	    throw ProgException("Random, strided and reverse sequence offsets cannot be used "
	        "together.");

	if(useStridedAccess && blockSizeMix.isMix() )
	    throw ProgException("Strided access mode cannot be combined with a block size mix "
	        "(\"--" ARG_BLOCK_LONG "\").");

	if(doReverseSeqOffsets && blockSizeMix.isMix() )
	    throw ProgException("Reverse sequential access (\"--" ARG_REVERSESEQOFFSETS_LONG "\") "
	        "cannot be combined with a block size mix (\"--" ARG_BLOCK_LONG "\").");


	if( (useRandomOffsets || useStridedAccess || doReverseSeqOffsets) && useHDFS &&
	    runCreateFilesPhase)
		throw ProgException("HDFS does not support non-sequential offsets for writes.");

	if(!treeFilePath.empty() && useHDFS)
		throw ProgException("HDFS mode does not support custom tree files.");

	if(!gpuIDsStr.empty() && useHDFS)
		throw ProgException("HDFS mode does not support GPUs.");

	if(rwMixReadPercent && useHDFS)
		throw ProgException("HDFS does not support rwmix.");

	if( (ioDepth > 1) && useHDFS)
		throw ProgException("HDFS does not support IO depth larger than 1.");

	if(!noDirectIOCheck && useHDFS)
		noDirectIOCheck = true; // direct IO flag not relevant for hdfs buffering

    if(fileOffset && useHDFS && runCreateFilesPhase)
    {
        throw ProgException("HDFS does not support write offsets.");
    }

	if( (ioDepth > 1) && useMmap)
		throw ProgException("Memory mapped IO (mmap) does not support IO depth larger than 1.");

	if(!gpuIDsStr.empty() && useMmap)
		throw ProgException("Memory mapped IO (mmap) cannot be used with GPUs.");

    s3Args.checkArgs(*this);

    for(Plugin* plugin : PluginRegistry::getAll() )
        plugin->checkArgs(*this);

    if(hasUserSetRWMixPercent() && hasUserSetRWMixReadThreads() )
        throw ProgException("Option \"--" ARG_RWMIXPERCENT_LONG "\" cannot be used together with "
            "\"--" ARG_RWMIXTHREADS_LONG "\"");

    if(rwMixThreadsReadPercent && (limitReadBps || limitWriteBps) )
        throw ProgException("Option \"--" ARG_RWMIXTHREADSPCT_LONG "\" cannot be used together with "
            "\"--" ARG_LIMITREAD_LONG "\" or \"--" ARG_LIMITWRITE_LONG "\"");

    if(rwMixReadPercent && !gpuIDsVec.empty() && !useGpuFileApi)
        throw ProgException("Option \"--" ARG_RWMIXPERCENT_LONG "\" cannot be used together with "
            "GPU memory copy");

    if(integrityCheckSalt && rwMixReadPercent)
        throw ProgException("Option --" ARG_RWMIXPERCENT_LONG " cannot be used together with "
            "option \"--" ARG_INTEGRITYCHECK_LONG "\"");

    if(integrityCheckSalt && blockVariancePercent && runCreateFilesPhase)
        throw ProgException("Option \"--" ARG_INTEGRITYCHECK_LONG "\" requires "
            "\"--" ARG_BLOCKVARIANCE_LONG " 0\"");

    if(integrityCheckSalt && runCreateFilesPhase && useRandomOffsets)
        throw ProgException("Integrity check writes are not supported in combination with random "
            "offsets.");

    if(doDirectVerify && (!integrityCheckSalt || !runCreateFilesPhase) )
        throw ProgException("Direct verification requires --" ARG_INTEGRITYCHECK_LONG " and "
            "--" ARG_CREATEFILES_LONG);

    if(doDirectVerify && (ioDepth > 1) )
        throw ProgException("Direct verification cannot be used together with --" ARG_IODEPTH_LONG);

    if(!journalDirStr.empty() && integrityCheckSalt)
        throw ProgException("Journaled data verification (\"--" ARG_JOURNALDIR_LONG "\") cannot "
            "be used together with \"--" ARG_INTEGRITYCHECK_LONG "\".");

    if(doReadInline && (ioDepth > 1) )
        throw ProgException("Inline read cannot be used together with --" ARG_IODEPTH_LONG);

    if( (flockType == ARG_FLOCK_FULL) && (ioDepth > 1) && runCreateFilesPhase)
        throw ProgException("Full file write locks cannot be used together with async IO");

    if( (ioDepth > 1) && (limitReadBps || limitWriteBps) && getIsPosixFsMode() )
    { /* note: we don't check for "showLatency" & friends here because latency is always shown
        in csv/json */
        LOGGER(Log_NORMAL, "NOTE: Using rate limiter with \"iodepth > 1\" can result in some "
        "I/Os being dropped from latency stats." << std::endl);
    }

    if(!hostsVec.empty() )
        return;

    ///////////// if we get here, we are running in local standalone mode...

    checkPathDependentArgs();

    s3Args.checkCredentialArgs();
}

/**
 * Check arguments that depend on the bench path type, which also includes possibly auto-detected
 * file size in file/bdev mode. This is not intended to be called in master mode (e.g. because it
 * uses numDataSetThreads, which is set correctly only in service mode and local standalone mode).
 *
 * @throw ProgException if a problem is found.
 */
void ProgArgs::checkPathDependentArgs()
{
    #if defined(__APPLE__)
        // we have this here because this needs to run on service hosts, but not on master
        if(useDirectIO)
            throw ProgException("Direct IO is not supported on macOS. "
                "Consider using \"--" ARG_FADVISE_LONG "=" ARG_FADVISE_FLAG_DONTNEED_NAME "\".");
    #endif // apple

    #ifdef CYGWIN_SUPPORT
        // (also here because this needs to run on service hosts.) the native windows I/O path has
        // no cygwin file descriptor for the benchmark files, so these can't be offered on windows.
        if(useMmap)
            throw ProgException("Memory mapped IO (\"--" ARG_MMAP_LONG "\") is not supported on "
                "Windows.");

        if(flockType != ARG_FLOCK_NONE)
            throw ProgException("File locking (\"--" ARG_FLOCK_LONG "\") is not supported on "
                "Windows.");

        if(fadviseFlags || madviseFlags)
            throw ProgException("\"--" ARG_FADVISE_LONG "\" and \"--" ARG_MADVISE_LONG "\" are not "
                "supported on Windows.");

        if(runDropCachesPhase)
            throw ProgException("Dropping the page cache (\"--" ARG_DROPCACHESPHASE_LONG "\") is "
                "not supported on Windows.");

        if(blockSize >= (1ULL << 32) )
            throw ProgException("Block size must be smaller than 4 GiB on Windows.");
    #endif // CYGWIN_SUPPORT

	if( ( (benchPathType != BenchPathType_DIR) || !treeFilePath.empty() ) &&
		(argsVariablesMap.count(ARG_NUMDIRS_LONG) || argsVariablesMap.count(ARG_NUMDIRS_SHORT) ) )
		LOGGER(Log_NORMAL, "NOTE: \"--" ARG_NUMDIRS_LONG "\" is only effective when benchmark "
			"path is a directory (or bucket) and when no custom tree file is given." << std::endl);

	if( ( (benchPathType != BenchPathType_DIR) || !treeFilePath.empty() ) &&
		(argsVariablesMap.count(ARG_NUMFILES_LONG) || argsVariablesMap.count(ARG_NUMFILES_SHORT) ) )
		LOGGER(Log_NORMAL, "NOTE: \"--" ARG_NUMFILES_LONG "\" is only effective when benchmark "
			"path is a directory (or bucket) and when no custom tree file is given." << std::endl);

	if( (benchPathType != BenchPathType_DIR) && runStatFilesPhase)
		throw ProgException("File stat phase can only be used when benchmark path is a directory.");

	// ensure bench path is dir when tree file is given
	if( (benchPathType != BenchPathType_DIR) && !treeFilePath.empty() )
		throw ProgException("Custom tree mode requires benchmark path to be a directory.");

    s3Args.checkPathDependentArgs(*this);

	/* ensure only single bench dir with tree file (otherwise we can't guarantee that the right dir
		for each file exist in a certain bench path) */
	if(!treeFilePath.empty() &&  (benchPathsVec.size() > 1) )
		throw ProgException("Custom tree mode can only be used with a single benchmark path.");

	// prevent blockSize==0 if fileSize>0 should be read or written
	if(fileSize && !blockSize && (runReadPhase || runCreateFilesPhase) &&
	    (benchMode != BenchMode_NETBENCH) )
		throw ProgException("Block size must not be 0 when file size is given.");

    if(!journalDirStr.empty() && !journalBlockSize)
        throw ProgException("Journal block size (\"--" ARG_JOURNALBLOCK_LONG "\") must not be 0.");

    /* Round file size down to a multiple of the write journal's block size, because the journal
        tracks whole blocks.
        This has to happen here and not down in the journaling block at the end of this function:
        "randomAmount" is derived from fileSize further below, and a randomAmount larger than the
        range it gets drawn from would make the offset generator wrap around and rewrite blocks.
        Doing it before the block size reduction below also means that a block size which gets
        collapsed to the file size ends up journal-aligned as well. */
    if(!journalDirStr.empty() && fileSize && (fileSize % journalBlockSize) )
    {
        const uint64_t newFileSize = fileSize - (fileSize % journalBlockSize);

        /* not just defensive: a zero file size here would make the reduction below set
            blockSize=0 as well, and the "fileSize / blockSize" further down would divide by zero */
        if(!newFileSize)
            throw ProgException("Size (\"--" ARG_FILESIZE_LONG "\") is smaller than the write "
                "journal's block size (\"--" ARG_JOURNALBLOCK_LONG "\"). "
                "Size: " + std::to_string(fileSize) + "; "
                "Journal block size: " + std::to_string(journalBlockSize) );

        LOGGER(Log_NORMAL, "NOTE: File size has to be a multiple of the write journal's block "
            "size. Reducing file size. "
            "Old: " << fileSize << "; "
            "New: " << newFileSize << "; "
            "Journal block size: " << journalBlockSize << std::endl);

        fileSize = newFileSize;
    }

	// reduce block size to file size (unless file size unknown in custom tree mode)
	if( (blockSize > fileSize) && treeFilePath.empty() )
	{
		// only log if file size is not zero, so that we actually need block size
		if(fileSize  && (runReadPhase || runCreateFilesPhase) )
			LOGGER(Log_VERBOSE, "NOTE: Reducing block size to not exceed file size. "
				"Old: " << blockSize << "; " <<
				"New: " << fileSize << std::endl);

		blockSize = fileSize; // to avoid allocating large buffers if file size is small

		if(fileSize) // collapse mix to a single size matching the new scalar blockSize
			blockSizeMix = BlockSizeMix::parse(std::to_string(fileSize) );
	}

	// reduce file size to multiple of (smallest) block size for directIO and random IO
	if( (useDirectIO || useRandomOffsets || useStridedAccess) && fileSize &&
	    (runCreateFilesPhase || runReadPhase) && (fileSize % blockSizeMix.getMinSize() ) )
	{
		size_t newFileSize = fileSize - (fileSize % blockSizeMix.getMinSize() );

		LOGGER(Log_NORMAL, "NOTE: File size has to be a multiple of block size for direct IO, "
		    "random IO and strided IO. "
			"Reducing file size. " <<
			"Old: " << fileSize << "; " <<
			"New: " << newFileSize << std::endl);

		fileSize = newFileSize;
	}

    mpiIoArgs.checkPathDependentArgs(*this);

    /* offset only makes sense in combination with a non-zero file size (irrelevant for custom
        tree mode, where per-file size comes from the tree file, not from "--size") */
    if(fileOffset && !fileSize && treeFilePath.empty() && (runCreateFilesPhase || runReadPhase) )
        throw ProgException("File size must not be 0 when using \"--" ARG_FILEOFFSET_LONG "\".");

    // offset has to be a multiple of the smallest block size in the mix for directIO and random IO
    // (random-aligned IO only aligns offsets to the smallest size in the mix, not to every size)
    if(fileOffset && blockSize && (useDirectIO || useRandomOffsets || useStridedAccess) &&
        (runCreateFilesPhase || runReadPhase) && (fileOffset % blockSizeMix.getMinSize() ) )
        throw ProgException("Offset has to be a multiple of block size for direct IO, random IO "
            "and strided IO. "
            "Offset: " + std::to_string(fileOffset) + "; "
            "Block size: " + std::to_string(blockSizeMix.getMinSize() ) );

    // auto-set randomAmount if not set by user
	if(!randomAmount)
	{
		if( (benchPathType != BenchPathType_DIR) && useRandomOffsets)
			randomAmount = fileSize * benchPathsVec.size();
		else
		if( (benchPathType == BenchPathType_DIR) && !s3Args.getS3EndpointsVec().empty() &&
            s3Args.getUseS3RandObjSelect() )
			randomAmount = fileSize * (numDirs ? numDirs : 1) * numFiles * numDataSetThreads;
	}

	if(useDirectIO && fileSize && (runCreateFilesPhase || runReadPhase) )
	{
		if(!noDirectIOCheck && useRandomOffsets && useRandomUnaligned)
		{
			LOGGER(Log_VERBOSE, "NOTE: Direct IO requires alignment. "
				"Disabling \"--" ARG_NORANDOMALIGN_LONG "\". "
				"(\"--" ARG_NODIRECTIOCHECK_LONG "\" disables this check.)" << std::endl);

			useRandomUnaligned = false;
		}

		if(!noDirectIOCheck)
		{
			for(const auto& sizeAndWeight : blockSizeMix.getSizesAndWeights() )
			{
				if( (sizeAndWeight.first % DIRECTIO_MINSIZE) != 0)
					throw ProgException("Block size for direct IO is not a multiple of required "
						"size. "
						"(Note that a system's actual required size for direct IO might be even "
						"higher depending on system page size and drive sector size. "
						"\"--" ARG_NODIRECTIOCHECK_LONG "\" disables this check.) "
						"Block size: " + std::to_string(sizeAndWeight.first) + "; "
						"Required size: " + std::to_string(DIRECTIO_MINSIZE) );
			}
		}

        if(!noDirectIOCheck && ( (fileOffset % DIRECTIO_MINSIZE) != 0) )
            throw ProgException("Offset for direct IO is not a multiple of required size. "
                "(\"--" ARG_NODIRECTIOCHECK_LONG "\" disables this check.) "
                "Required size: " + std::to_string(DIRECTIO_MINSIZE) + "; "
                "Offset: " + std::to_string(fileOffset) );
	}

	if(useRandomOffsets && !useRandomUnaligned && blockSize &&
		(randomAmount % blockSizeMix.getMinSize() ) && (benchPathType != BenchPathType_DIR) )
	{
		size_t newRandomAmount = randomAmount - (randomAmount % blockSizeMix.getMinSize() );

		LOGGER(Log_NORMAL, "NOTE: Random amount for aligned IO is not a multiple of block size. "
			"Reducing random amount. " <<
			"Old: " << randomAmount << "; " <<
			"New: " << newRandomAmount << std::endl);

		randomAmount = newRandomAmount;
	}

	if( (benchPathType == BenchPathType_DIR) && useRandomOffsets && (fileSize < blockSize) &&
		treeFilePath.empty() )
		throw ProgException("For random offsets, file size must not be smaller than block size.");

	if( (benchPathType == BenchPathType_DIR) && useStridedAccess)
	    throw ProgException("Strided access mode is only available if given benchmark paths are "
	        "files or block devices.");

	// shared file or block device mode
	if(benchPathType != BenchPathType_DIR)
	{
		// note: we ensure before this point that fileSize, blockSize and thread count are not 0.

		const size_t numFiles = benchPathsVec.size();
		const uint64_t numBlocksPerFile = (fileSize / blockSize) +
			( (fileSize % blockSize) ? 1 : 0);
		const uint64_t numBlocksTotal = numBlocksPerFile * numFiles; // total for all files
		const uint64_t blockSetSize = blockSize * numDataSetThreads;

		if(useRandomOffsets && (randomAmount < blockSetSize) && !doInfiniteIOLoop)
			throw ProgException("Random I/O amount (--" ARG_RANDOMAMOUNT_LONG ") must be large "
				"enough so that each I/O thread can at least read/write one block. "
				"Current block size: " + std::to_string(blockSize) + "; "
				"Current dataset thread count: " + std::to_string(numDataSetThreads) + "; "
				"Resulting min valid random amount: " + std::to_string(blockSetSize) );

		// reduce randomAmount to multiple of blockSetSize
		// (check above ensures that randAmount>=blockSetSize)
		if(useRandomOffsets && !useRandomUnaligned && (randomAmount % blockSetSize) )
		{
			size_t newRandomAmount = randomAmount - (randomAmount % blockSetSize);

			LOGGER(Log_NORMAL, "NOTE: Random amount for aligned IO is not a multiple of block size "
				"times number of threads. Reducing random amount. " <<
				"Old: " << randomAmount << "; " <<
				"New: " << newRandomAmount << std::endl);

			randomAmount = newRandomAmount;
		}

		if(blockSize && (numBlocksTotal < numDataSetThreads) &&
		    (runCreateFilesPhase || runReadPhase) )
			throw ProgException("Aggregate usable file size must be large enough so that each I/O "
				"thread can at least read/write one block. "
				"Block size: " + std::to_string(blockSize) + "; "
				"Dataset thread count: " + std::to_string(numDataSetThreads) + "; "
				"Aggregate file size: " + std::to_string(numFiles*fileSize) + "; "
				"Aggregate blocks: " + std::to_string(numBlocksTotal) );

		if(useRandomOffsets && (fileSize < blockSize) && (runCreateFilesPhase || runReadPhase) )
			throw ProgException("File size must not be smaller than block size when random I/O "
				"with alignment is selected.");

		// verbose log messages...

		if(useRandomOffsets && (randomAmount % blockSetSize) )
			LOGGER(Log_VERBOSE, "NOTE: Random amount is not a multiple of block size times "
				"number of I/O threads, so the last I/O is not a full block." << std::endl);

		if(!useRandomOffsets && (numBlocksTotal % numDataSetThreads) )
			LOGGER(Log_VERBOSE, "NOTE: Number of blocks with given aggregate file size is not a "
				"multiple of given I/O threads, so the number of written blocks slightly differs "
				"(by at most one block) among I/O threads." << std::endl);

		// recheck randomAmount after alignment auto-decrease above
		if(useRandomOffsets && !randomAmount && fileSize && (runCreateFilesPhase || runReadPhase) )
			throw ProgException("File size must not be smaller than block size when random I/O "
				"with alignment is selected.");
	}

	if(benchPathType == BenchPathType_FILE)
		ignoreDelErrors = true; // multiple threads will try to delete the same files

    if(GpuVerifier::isBuilt() && useGpuFileApi && (benchMode == BenchMode_POSIX) &&
        (integrityCheckSalt || !journalDirStr.empty() ) )
    { // data gets filled and verified in GPU memory, which works on 64-bit words
        const uint64_t journalBlockSizeToCheck = journalDirStr.empty() ? 0 : journalBlockSize;

        for(const auto& sizeAndWeight : blockSizeMix.getSizesAndWeights() )
            if( (sizeAndWeight.first % GPUVERIFY_WORD_SIZE) != 0)
                throw ProgException("Block size for data verification with the GPU-direct file "
                    "API is not a multiple of required size. "
                    "Block size: " + std::to_string(sizeAndWeight.first) + "; "
                    "Required size: " + std::to_string(GPUVERIFY_WORD_SIZE) );

        if( (fileOffset % GPUVERIFY_WORD_SIZE) || (fileSize % GPUVERIFY_WORD_SIZE) ||
            (journalBlockSizeToCheck % GPUVERIFY_WORD_SIZE) )
            throw ProgException("Offset, file size and journal block size for data verification "
                "with the GPU-direct file API have to be multiples of required size. "
                "Offset: " + std::to_string(fileOffset) + "; "
                "File size: " + std::to_string(fileSize) + "; "
                "Journal block size: " + std::to_string(journalBlockSizeToCheck) + "; "
                "Required size: " + std::to_string(GPUVERIFY_WORD_SIZE) );
    }

    if(!journalDirStr.empty() )
    {
        if(benchPathType == BenchPathType_DIR)
            throw ProgException("Journaled data verification (\"--" ARG_JOURNALDIR_LONG "\") "
                "requires benchmark paths to be files or block devices.");

        if(useRandomOffsets && useRandomUnaligned)
            throw ProgException("Journaled data verification (\"--" ARG_JOURNALDIR_LONG "\") "
                "requires block-aligned random I/O. "
                "(\"--" ARG_NORANDOMALIGN_LONG "\" is incompatible with this.)");

        for(const auto& sizeAndWeight : blockSizeMix.getSizesAndWeights() )
            if( (sizeAndWeight.first % journalBlockSize) != 0)
                throw ProgException("Block size is not a multiple of the write journal's block "
                    "size (\"--" ARG_JOURNALBLOCK_LONG "\"). "
                    "Block size: " + std::to_string(sizeAndWeight.first) + "; "
                    "Journal block size: " + std::to_string(journalBlockSize) );

        if(fileOffset % journalBlockSize)
            throw ProgException("Offset (\"--" ARG_FILEOFFSET_LONG "\") is not a multiple of "
                "the write journal's block size (\"--" ARG_JOURNALBLOCK_LONG "\"). "
                "Offset: " + std::to_string(fileOffset) + "; "
                "Journal block size: " + std::to_string(journalBlockSize) );

        prepareJournals();
    }
}

/**
 * Scan "--journaldir" for existing journal sidecars, match them against the current target list,
 * open matches (validating journal block size and offset/size containment) and create fresh
 * journal+sidecar pairs for targets with no matching sidecar yet. Called once, single-threaded,
 * before any worker thread exists.
 *
 * @throw ProgException on any error (see JournalStore::init() ).
 */
void ProgArgs::prepareJournals()
{
    journalStore.init(*this);
}

/**
 * Parse benchPathStr to vector. If this is not the master of a distributed benchmark, also check
 * existence of paths and open them for pathFDsVec.
 *
 * benchPathStr will contain absolute paths afterwards.
 *
 * This also includes initialization of benchPathsVec and gpuFileHandleDataVec.
 *
 * @throw ProgException if a problem is found, e.g. path not existing.
 */
void ProgArgs::parseAndCheckPaths()
{
	benchPathsVec.resize(0); // reset before reuse in service mode

	/* bench paths can come in three ways:
		1) In service mode...
			a) As benchPathStr from master (using absolute paths).
			b) As benchPathsServiceOverrideVec, a user-given override list on service start.
		2) In master/standalone mode: As benchPathStr from command line.
		In all cases, benchPathsVec and benchPathStr will contain the paths afterwards. */

	if(getRunAsService() )
	{ // service: use user-given override list xor take paths from benchPathStr
		if(!benchPathsServiceOverrideVec.empty() )
		{ // user-given override list
			benchPathsVec = benchPathsServiceOverrideVec;
			benchPathStr = "";

			for(std::string path : benchPathsVec)
			{
				// resolve absolute path if path is not an s3 bucket
				benchPathStr += getIsPosixFsMode() ? absolutePath(path) : path;
				benchPathStr += std::string(BENCHPATH_DELIMITER)[0];
			}
		}
		else
		{ // no override given, use benchPathStr from master

			// (note: no TranslatorTk::splitAndExpandStr() here; paths from master are taken as-is.)
			boost::split(benchPathsVec, benchPathStr, boost::is_any_of(BENCHPATH_DELIMITER),
				boost::token_compress_on);
		}

		// delete empty string elements from vec (they come from delimiter use at beginning or end)
		TranslatorTk::eraseEmptyStringsFromVec(benchPathsVec);
        TranslatorTk::eraseBenchPathPrefixesFromVec(benchPathsVec);
	}
	else
	{ // master or local: take paths from command line as vector
		if(argsVariablesMap.count(ARG_BENCHPATHS_LONG) )
			benchPathsVec = argsVariablesMap[ARG_BENCHPATHS_LONG].as<StringVec>();

		// expand lists/ranges in square brackets
		if(!disablePathBracketsExpansion)
			TranslatorTk::expandSquareBrackets(benchPathsVec);

		// delete empty string elements from vec (they come from delimiter use at beginning or end)
		TranslatorTk::eraseEmptyStringsFromVec(benchPathsVec);
        TranslatorTk::eraseBenchPathPrefixesFromVec(benchPathsVec);

		s3Args.convertPathsToCustomTree(*this);

		// update benchPathStr to contain absolute paths (for distributed run & for verbose print)
		benchPathStr = "";
		for(std::string path : benchPathsVec)
		{
			// resolve absolute path if path is not an s3 bucket
			benchPathStr += getIsPosixFsMode() ? absolutePath(path) : path;
			benchPathStr += std::string(BENCHPATH_DELIMITER)[0];
		}
	}

    prepareSpdk(); // initionally before benchPathsVec.empty() check for namespace info mode

	if( (benchPathsVec.empty() || benchPathStr.empty() ) && !netBenchArgs.getUseNetBench() )
		throw ProgException("Benchmark path missing.");

	// skip open of local paths if this is the master of a distributed run
	if(!hostsStr.empty() )
		return;

	// if we get here then this is not the master of a distributed run...

    initBenchPathType(); // (posix mode init is in prepareBenchPathFDsVec)

    s3Args.prepareClientSingleton(*this);

    // skip open of local paths for anything other than posix (i.e. S3/HDFS/NetBench/SPDK)
    if(!getIsPosixFsMode() )
        return;

    // if we get here then we have a posix file system as bench path (posix or mpiio mode)

    prepareBenchPathFDsVec();
    prepareGpuFileHandleDataVec();
    prepareMmapVec();
}


/**
 * Initialize benchPathType based on user config for everything except posix mode, because posix
 * mode path type gets detected later in prepareBenchPathFDsVec based on stat().
 *
 * Note: In contrast to initBenchMode, this is also called by services during bench phase prep,
 * thus it's separate.
 */
 void ProgArgs::initBenchPathType()
 {
     StringVec benchPathsVecTmp;

     switch(benchMode)
     {
        case BenchMode_S3:
        case BenchMode_HDFS:
        case BenchMode_NETBENCH:
            benchPathType = BenchPathType_DIR;
            break;

        case BenchMode_SPDK:
            benchPathType = BenchPathType_BLOCKDEV;
            break;

        default:
            break;

        // note: no BenchMode_POSIX here, that gets done in prepareBenchPathFDsVec
     }


     LOGGER(Log_DEBUG, "Bench path type: " <<
        TranslatorTk::benchPathTypeToStr(benchPathType, this) << std::endl);
 }

/**
 * Fill benchPathFDsVec with open file descriptors from benchPathsVec.
 * Closing of old FDs usually happens in ProgArgs destructor or resetBenchPath(), but this method
 * also includes closing any previously set FDs in benchPathFDsVec.
 *
 * @throw ProgException on error, e.g. unable to open path.
 */
void ProgArgs::prepareBenchPathFDsVec()
{
	// close existing FDs before reuse in service mode
	for(int fd : benchPathFDsVec)
		close(fd);

	benchPathFDsVec.resize(0); // reset before reuse in service mode

	// check if each given path exists as dir and add it to pathFDsVec
	for(std::string path : benchPathsVec)
	{
		BenchPathType pathType = findBenchPathType(path);

		// fail if different path types are detected
		if(benchPathFDsVec.empty() )
			benchPathType = pathType; // init path type in first round
		else
		if(benchPathType != pathType)
			throw ProgException("Conflicting path type found. All benchmark paths need to have the "
				"same type. "
				"Path: " + path + "; "
				"Path of different type: " + benchPathsVec[0] );

		// sanity check: user prolly doesn't want to create files in /dev
		if( (benchPathType != BenchPathType_DIR) &&
			!path.rfind("/dev/", 0) &&
			!checkPathExists(path) )
			throw ProgException("Refusing to work with not existing entry in /dev: " + path);

		// sanity check: user prolly doesn't want to use /dev in dir mode
		if( (benchPathType == BenchPathType_DIR) &&
			( !path.rfind("/dev/", 0) || (path == "/dev") ) )
			throw ProgException("Refusing to work with directories in /dev: " + path);

		if( (benchPathType != BenchPathType_DIR) &&
			(runCreateDirsPhase || runDeleteDirsPhase) )
			throw ProgException("Directory create and delete options are only allowed if benchmark "
				"path is a directory.");

		if( (benchPathType == BenchPathType_BLOCKDEV) && runDeleteFilesPhase)
			throw ProgException("File delete option is not allowed if benchmark path is a block "
				"device.");

		int fd;
		int openFlags = 0;

		// note: keep flags below in sync with LocalWorker::initThreadFDVec

		if(pathType == BenchPathType_DIR)
			openFlags |= (O_DIRECTORY | O_RDONLY); // O_DIRECTORY only works with O_RDONLY on xfs
		else
		{ // file or blockdev mode
			if(runCreateFilesPhase || runDeleteFilesPhase)
				openFlags |= O_RDWR;
			else
				openFlags |= O_RDONLY;

#if !defined(__APPLE__)
            if(useDirectIO)
                openFlags |= O_DIRECT;
#endif // !apple

			// note: no O_TRUNC here, because prepareFileSize() later needs original size
			if( (pathType == BenchPathType_FILE) && runCreateFilesPhase)
				openFlags |= O_CREAT;
		}

#ifdef CYGWIN_SUPPORT
        /* the windows I/O path opens its own handles (also for the native device names, which
            cygwin can't open), so block devices get no cygwin fd here. files keep theirs for the
            size/truncate/preallocate handling in prepareFileSize(). */
        const bool needCygwinFD = (pathType != BenchPathType_BLOCKDEV);
#else
        const bool needCygwinFD = true;
#endif // CYGWIN_SUPPORT

        fd = needCygwinFD ? open(path.c_str(), openFlags, MKFILE_MODE) : -1;

        if(needCygwinFD && (fd == -1) )
			throw ProgException("Unable to open benchmark path: " + path + "; "
				"SysErr: " + strerror(errno) );

		benchPathFDsVec.push_back(fd);

		prepareFileSize(fd, path);
	}
}

/**
 * In file or blockdev mode, fill gpuFileHandleDataVec with registered file descriptors from
 * benchPathFDsVec. This is required for use of the GPU-direct file API.
 *
 * Deregistration usually happens in ProgArgs destructor or resetBenchPath(), but this method
 * also includes deregistration of any previously set FDs in gpuFileHandleDataVec.
 *
 * gpuFileHandleDataVec will be initialized (with unregistered handles) even if GPU-direct file API is not
 * selected to make things easier for localworkers.
 *
 * @throw ProgException on error, e.g. registration failed.
 */
void ProgArgs::prepareGpuFileHandleDataVec()
{
	// cleanup old registrations before vec reuse in service mode
	for(GpuFileHandleData& gpuFileHandleData : gpuFileHandleDataVec)
		gpuFileHandleData.deregisterHandle();

	gpuFileHandleDataVec.resize(0); // reset vec before reuse in service mode

	if(benchPathType == BenchPathType_DIR)
		return; // nothing to do in dir mode, because localworkers will do registration then

	for(int fd : benchPathFDsVec)
	{
		// add new element to vec and reference it
		gpuFileHandleDataVec.resize(gpuFileHandleDataVec.size() + 1);
		GpuFileHandleData& gpuFileHandleData = gpuFileHandleDataVec[gpuFileHandleDataVec.size() - 1];

		if(!useGpuFileApi)
			continue; // no registration to be done if GPU-direct file API is not used

		// note: cleanup won't be a prob if reg not done, as GpuFileHandleData can handle that case

		gpuFileHandleData.registerHandle<ProgException>(fd);
	}
}

/**
 * Fill mmapVec based on benchPathFDsVec with open file descriptors from benchPathsVec.
 * This is only effective in file/bdev mode for random IO (where we really need to have mapped all
 * files/bdevs instead of only one file/bdev per thread at a time), because there is typically a
 * 128TB max virtual address size limit per process (as seen in "lscpu | grep Address").
 *
 * Note: Mappings always start at offset 0 and thus have a length of "--offset" plus "--size", so
 * that the absolute file offset can directly be used as index into the mapping.
 *
 * Unmapping usually happens in ProgArgs destructor or resetBenchPath(), but this method also
 * includes unmapping of any previous mappings.
 *
 * @throw ProgException on error.
 */
void ProgArgs::prepareMmapVec()
{
	// cleanup any old memory mappings

	for(char*& mmapPtr : mmapVec)
	{
		if(mmapPtr == MAP_FAILED)
			continue;

        int unmapRes = munmap(mmapPtr, getFileEndOffset() );

		if(unmapRes == -1)
			ERRLOGGER(Log_NORMAL, "File memory unmap failed. "
				"SysErr: " << strerror(errno) << std::endl);

		mmapPtr = (char*)MAP_FAILED;
	}

	mmapVec.resize(0);

	if(!useMmap)
		return; // nothing to do

	if(benchPathType == BenchPathType_DIR)
		return; // each worker will do own init

	if(!useRandomOffsets)
		return; // each worker will do own init

	// prep mappings based on benchPathFDsVec

	mmapVec.resize(benchPathFDsVec.size(), (char*)MAP_FAILED);

	for(unsigned i=0; i < benchPathFDsVec.size(); i++)
	{
		int protectionMode = runCreateFilesPhase ? (PROT_WRITE | PROT_READ) : PROT_READ;
		int fd = benchPathFDsVec[i];

		if(fd == -1)
		{
			LOGGER(Log_DEBUG, "Cancelling mmap init loop because of fd \"-1\". "
				"Problem path: " << "File: " + benchPathsVec[i] << std::endl);
			break;
		}

		FileTk::fadvise<ProgException>(fd, fadviseFlags, benchPathsVec[i].c_str() );

        mmapVec[i] = (char*)FileTk::mmapAndMadvise<ProgException>(getFileEndOffset(),
            protectionMode, MAP_SHARED, fd, madviseFlags, benchPathsVec[i].c_str() );
	}
}


/**
 * Prepare SPDK: run namespace discovery via spdkClientSingleton and resolve the user's namespace
 * selection from it.
 *
 * For local/service runs (i.e. not the master of a distributed run) spdkClientSingleton is
 * not disconnected here so that LocalWorker::initSpdk() reuses this same discovery
 * connection instead of tearing it down and immediately reconnecting from scratch; cleanup for
 * that case is done in resetBenchPath() after all worker threads have finished.
 *
 * NOTE: It's possible that this gets called in standalone mode without any benchmark paths given,
 * in which case we list the discovered namespaces and then exit via throwing ProgException.
 *
 * @throw ProgException on error
 */
void ProgArgs::prepareSpdk()
{
#ifndef SPDK_SUPPORT
    if(benchMode == BenchMode_SPDK)
        throw ProgException("SPDK mode selected, but this executable was built without spdk");
#else // SPDK_SUPPORT

    if(benchMode != BenchMode_SPDK)
        return; // nothing to do

    LOGGER(Log_VERBOSE, "Preparing SPDK..." << std::endl);

    int initGlobalRes = SpdkNvmeClient::globalInit(spdkConfJSON);

    if(initGlobalRes != 0)
        throw ProgException("Unable to initialize SPDK: " + std::to_string(initGlobalRes) );

    LOGGER(Log_VERBOSE, "SPDK initialized successfully." << std::endl);


    // init spdk client and run discovery of namespaces...

    spdkClientSingleton = std::make_unique<SpdkNvmeClient>();
    SpdkNvmeClient& spdkClient = *spdkClientSingleton;

    bool initClientRes = spdkClient.init(spdkConfJSON);

    if(!initClientRes)
        throw ProgException("SPDK client init failed");

    UInt32Vec nsIDs = spdkClient.getNamespaceIds();

    if(nsIDs.empty() )
        throw ProgException("SPDK init did not discover any matching namespaces.");

    for(uint32_t nsID : nsIDs)
        LOGGER(Log_DEBUG, "Namespace: " << nsID << "; "
            "Size: " << spdkClient.getNamespaceSize(nsID) << " bytes" << std::endl);

	// apply user's namespace selection based on numeric ID, human-friendly name, UUID or NGUID

    SpdkTk::resolveNamespaceSelection(spdkClient, nsIDs, benchPathsVec, benchPathSpdkNsIdsVec);

    /* benchPathStr (which is the basis for service instances) is out of sync with benchPathsVec
        after regex match(es), so rebuild it */
    benchPathStr = StringTk::vecToStr(benchPathsVec, std::string(1, BENCHPATH_DELIMITER[0] ) );

    if( (benchPathsVec.empty() && !runAsService) || (logLevel >= Log_VERBOSE) )
    {
        SpdkTk::printNamespaceDiscoveryResult(spdkClient, nsIDs);

        if(benchPathsVec.empty() && !runAsService)
            throw ProgException("No namespaces given, exiting after listing available namespaces");
    }

    if(benchPathSpdkNsIdsVec.empty() )
        throw ProgException("No valid namespaces selected.");


    // iterate over selected namespaces for basic checks...
    uint64_t minNamespaceSize = spdkClient.getNamespaceSize(benchPathSpdkNsIdsVec[0] );
    uint32_t namespaceSectorSize = spdkClient.getNamespaceSectorSize(benchPathSpdkNsIdsVec[0] );
    for(uint32_t nsId : benchPathSpdkNsIdsVec)
    {
        minNamespaceSize = std::min(minNamespaceSize, spdkClient.getNamespaceSize(nsId) );

        if(spdkClient.getNamespaceSectorSize(nsId) != namespaceSectorSize)
            throw ProgException("Found different namespace sector sizes. This is not supported.");
    }

    if(fileOffset >= minNamespaceSize)
        throw ProgException("Given offset is not smaller than size of smallest namespace: " +
            std::to_string(minNamespaceSize) + " bytes");

    // fileSize not explicitly set, so use size of smallest namespace minus offset
    if(!fileSize)
    {
        fileSize = minNamespaceSize - fileOffset;
        LOGGER(Log_DEBUG, "Smallest namespace size: " << minNamespaceSize << " bytes" << std::endl);
    }
    else
    if(getFileEndOffset() > minNamespaceSize)
        throw ProgException("Given offset plus size exceeds size of smallest namespace: " +
            std::to_string(minNamespaceSize) + " bytes");

    if( (fileSize < namespaceSectorSize) || (fileSize % namespaceSectorSize) ||
        (fileOffset % namespaceSectorSize) )
        throw ProgException("File size and offset must be an even multiple of "
            "namespace sector size: " + std::to_string(namespaceSectorSize) + " bytes" );

    for(const auto& sizeAndWeight : blockSizeMix.getSizesAndWeights() )
    {
        if( (sizeAndWeight.first < namespaceSectorSize) ||
            (sizeAndWeight.first % namespaceSectorSize) )
            throw ProgException("Block size must be an even multiple of namespace sector size. "
                "Block size: " + std::to_string(sizeAndWeight.first) + "; "
                "Namespace sector size: " + std::to_string(namespaceSectorSize) + " bytes" );
    }

    // keep attached for re-use by worker threads if this is not a master of a distributed run
    if(!hostsVec.empty() )
        spdkClientSingleton->disconnect();

	/* conflict checks against other feature flags...
       we specifically need to prevent anything that uses posix FDs in LocalWorker, because
       LocalWorker copyies namespace IDs to FD vector to use generic blockdev functions for SPDK. */

    if(useGpuFileApi)
        throw ProgException("GPU-direct file API (cuFile/hipFile) not supported in SPDK mode");

    if(useMmap)
        throw ProgException("mmap not supported in SPDK mode");

    if(!flockTypeOrigStr.empty() )
        throw ProgException("flock not supported in SPDK mode");

    if(!fadviseFlagsOrigStr.empty() )
        throw ProgException("fadvise not supported in SPDK mode");

    if(useNoFDSharing)
        throw ProgException("Per-thread FDs option not supported in SPDK mode");

    if(runDeleteFilesPhase)
        throw ProgException("Delete not supported in SPDK mode");

    if(useRandomUnaligned)
        throw ProgException("Unaligned IO not supported in SPDK mode");


#endif // SPDK_SUPPORT
}

/**
 * In file mode and with random writes, truncate file to full size so that reads will work
 * afterwards across the full file size.
 *
 * @fd filedescriptor for file to be prepared if necessary.
 * @path only for error messages.
 * @throw ProgException on error.
 */
void ProgArgs::prepareFileSize(int fd, std::string& path)
{
	if(benchPathType == BenchPathType_FILE)
	{
		struct stat statBuf;

		int statRes = fstat(fd, &statBuf);

		if(statRes == -1)
			throw ProgException("Unable to check size of file through fstat: " + path + "; "
				"SysErr: " + strerror(errno) );

		off_t currentFileSize = statBuf.st_size;

		if(!fileSize && !statBuf.st_size && (runReadPhase || runCreateFilesPhase) )
			throw ProgException("File size must not be 0 when benchmark path is a file. "
				"File: " + path);

		if(!fileSize)
		{
            if(fileOffset >= (uint64_t)currentFileSize)
                throw ProgException("Given offset is not smaller than detected file size, so the "
                    "usable size would be zero. "
                    "File: " + path + "; "
                    "Detected size: " + std::to_string(currentFileSize) + "; "
                    "Given offset: " + std::to_string(fileOffset) );

			LOGGER(Log_NORMAL,
				"NOTE: Auto-setting file size. "
                "Size: " << (currentFileSize - fileOffset) << "; "
                "Offset: " << fileOffset << "; "
				"Path: " << path << std::endl);

            fileSize = currentFileSize - fileOffset;
		}

        if(!runCreateFilesPhase && ( (uint64_t)currentFileSize < getFileEndOffset() ) &&
			S_ISREG(statBuf.st_mode) ) // ignore character devices like "/dev/zero"
            throw ProgException("Given offset plus size to use is larger than detected size. "
				"File: " + path + "; "
				"Detected size: " + std::to_string(currentFileSize) + "; "
                "Given offset: " + std::to_string(fileOffset) + "; "
				"Given size: " + std::to_string(fileSize) );

		if(runCreateFilesPhase)
		{
			// truncate file to 0. (make sure to keep this after all other file size checks.)
			if(doTruncate)
			{
				int truncRes = ftruncate(fd, 0);
				if(truncRes == -1)
					throw ProgException("Unable to ftruncate file. "
						"File: " + path + "; "
						"Size: " + std::to_string(0) + "; "
						"SysErr: " + strerror(errno) );
			}

			// truncate file to given size if set by user or when running in random mode
			// (note: this is for reads in random mode to work across full length)
			if(doTruncToSize ||
                (useRandomOffsets && ( (size_t)currentFileSize < getFileEndOffset() ) ) )
			{
				LOGGER(Log_VERBOSE,
					"Truncating file to full size. "
					"Path: " << path << "; "
					"Size: " << currentFileSize << std::endl);

#ifdef CYGWIN_SUPPORT
                /* cygwin's ftruncate marks an extended file sparse (a hole, like on linux, so NTFS
                    doesn't zero-fill up to a later write offset), but a sparse file can't be
                    preallocated, so that case sets the size natively. */
                const bool truncRes = doPreallocFile ?
                    WinIOTk::setFileSize(path, getFileEndOffset() ) :
                    (ftruncate(fd, getFileEndOffset() ) != -1);
#else
                const bool truncRes = (ftruncate(fd, getFileEndOffset() ) != -1);
#endif // CYGWIN_SUPPORT
                if(!truncRes)
					throw ProgException("Unable to set file size through ftruncate. "
						"File: " + path + "; "
                        "Size: " + std::to_string(getFileEndOffset() ) + "; "
						"SysErr: " + strerror(errno) );
			}

			// preallocate file blocks if set by user
            if(doPreallocFile)
            {
                #if defined(__APPLE__)
                        throw ProgException("posix_fallocate is not supported on macOS. "
                            "Path: " + path + "; "
                            "Size: " + std::to_string(currentFileSize) );
                #elif defined(CYGWIN_SUPPORT)
                    if(!WinIOTk::preallocate(path, fileOffset, fileSize) )
                        throw ProgException("Unable to preallocate file disk space. "
                            "File: " + path + "; "
                            "Size: " + std::to_string(fileSize) + "; "
                            "SysErr: " + strerror(errno) );
                #else // linux
                    LOGGER(Log_DEBUG,
                        "Preallocating file blocks. "
                        "Path: " << path << "; "
                        "Size: " << currentFileSize << std::endl);

                    // (note: posix_fallocate does not set errno.)
                    int preallocRes = posix_fallocate(fd, fileOffset, fileSize);
                    if(preallocRes != 0)
                        throw ProgException(
                            "Unable to preallocate file disk space through posix_fallocate. "
                            "File: " + path + "; "
                            "Size: " + std::to_string(fileSize) + "; "
                            "SysErr: " + strerror(preallocRes) );
                #endif // linux
            }
		} // end of runCreateFilesPhase

		// warn when reading sparse (or compressed) files
		if(runReadPhase && !runCreateFilesPhase)
		{
			off_t allocatedFileSize;

			bool isFileSparseorCompressed =
				FileTk::checkFileSparseOrCompressed(statBuf, allocatedFileSize);

			double allocPercent = currentFileSize ?
				100 * (double(allocatedFileSize) / double(currentFileSize) ) : 100;

			// let user know about reading sparse/compressed files
			if(isFileSparseorCompressed)
				LOGGER(Log_NORMAL,
					"NOTE: Allocated file disk space smaller than file size. File seems sparse or "
					"compressed. (Sequential write can fill sparse areas.) "
					"Path: " << path << "; "
					"Allocated: " << std::setprecision(2) << std::fixed << allocPercent << "%" <<
					std::endl);
		}
	}

	if(benchPathType == BenchPathType_BLOCKDEV)
	{
#ifdef CYGWIN_SUPPORT
        const off_t blockdevSize = WinIOTk::getBlockDevSize(path);

        if(!blockdevSize)
            throw ProgException("Unable to check size of blockdevice: " + path + "; "
                "SysErr: " + strerror(errno) );
#else
		off_t blockdevSize = lseek(fd, 0, SEEK_END);

		if(blockdevSize == -1)
			throw ProgException("Unable to check size of blockdevice through lseek: " + path + "; "
				"SysErr: " + strerror(errno) );
#endif // CYGWIN_SUPPORT

		if(!blockdevSize)
			throw ProgException("Block device size seems to be 0: " + path);

        if(fileOffset >= (uint64_t)blockdevSize)
            throw ProgException("Given offset is not smaller than detected blockdevice size, so "
                "the usable size would be zero. "
                "Blockdevice: " + path + "; "
                "Detected size: " + std::to_string(blockdevSize) + "; "
                "Given offset: " + std::to_string(fileOffset) );

		if(!fileSize)
		{
			LOGGER(Log_NORMAL,
                "NOTE: Setting file size to block dev size minus offset: " <<
                (blockdevSize - fileOffset) << std::endl);
            fileSize = blockdevSize - fileOffset;
		}

        if(getFileEndOffset() > (uint64_t)blockdevSize)
            throw ProgException("Given offset plus size to use is larger than detected blockdevice "
                "size. "
				"Blockdevice: " + path + "; "
				"Detected size: " + std::to_string(blockdevSize) + "; "
                "Given offset: " + std::to_string(fileOffset) + "; "
				"Given size: " + std::to_string(fileSize) );

#ifndef CYGWIN_SUPPORT
		lseek(fd, 0, SEEK_SET); // seek back to start
#endif
	}
}

/**
 * Parse hosts string (and prepended servers string and appended clients string) to fill hostsVec.
 * Do nothing if hosts strings and hosts file paths are empty.
 *
 * hostsVec is the result of this. elements will have default port appended if no port was defined.
 *
 * @throw ProgException if a problem is found, e.g. hosts string was not empty, but parsed result
 * 		is empty.
 */
void ProgArgs::parseHosts()
{
    if(!numHosts)
    { // user explicitly selected zero hosts, so ignore any given hosts list or hosts file
        hostsStr = "";
        hostsFilePath = "";
        return;
    }

    if(netBenchArgs.getUseNetBench() )
        netBenchArgs.parseHosts(*this); // servers first, then clients
    else
        parseHostsList(hostsStr, hostsFilePath, hostsVec);

    // check for duplicates
    std::set<std::string> hostsSet(hostsVec.begin(), hostsVec.end() );
    if(hostsSet.size() != hostsVec.size() )
        throw ProgException("List of hosts contains duplicates. "
            "Number of duplicates: " + std::to_string(hostsVec.size() - hostsSet.size() ) + "; "
            "List: " + TranslatorTk::stringVecToString(hostsVec, ",") );

    // reduce to user-defined number of hosts
    // ("numHosts==-1" means "use all hosts")
    if( (numHosts != -1) && (hostsVec.size() > (unsigned)numHosts) )
        hostsVec.resize(numHosts);

    LOGGER(Log_DEBUG, __func__ << ": " <<
        "Finished parsing hosts list. "
        "numHosts: " << numHosts << "; "
        "hostsVec: " << TranslatorTk::stringVecToString(hostsVec, ",") << std::endl);
}

/**
 * Parse one hosts list (plus an optional hosts file) and append the hosts, each with a port, to
 * the given vector. Does nothing if both the string and the file path are empty.
 *
 * @param hostsStr comma/space-separated hosts, may contain square bracket ranges.
 * @param hostsFilePath path to file with line-separated hosts ("#" lines are comments).
 */
void ProgArgs::parseHostsList(std::string hostsStr, const std::string& hostsFilePath,
    StringVec& outHostsVec)
{
    if(hostsStr.empty() && hostsFilePath.empty() )
        return; // nothing to do

    if(!hostsFilePath.empty() )
    {
        std::ifstream hostsFile(hostsFilePath);

        if(!hostsFile)
            throw ProgException("Unable to read hosts file. Path: " + hostsFilePath);

        hostsStr += " "; // add separator to existing hosts

        std::string lineStr;

        while(std::getline(hostsFile, lineStr) )
        {
            if(lineStr.rfind("#", 0) == 0)
                continue; // skip lines starting with "#" as comment char

            hostsStr += lineStr + ",";
        }

        hostsFile.close();
    }

    StringVec currentHostsVec;

    // split by given delimiters and expand lists/ranges in square brackets
    TranslatorTk::splitAndExpandStr(hostsStr, HOSTLIST_DELIMITERS, currentHostsVec);

    // delete empty string elements from vec (they come from delimiter use at beginning or end)
    TranslatorTk::eraseEmptyStringsFromVec(currentHostsVec);

    // add default port to hosts (if not provided by user)
    for(std::string& host : currentHostsVec)
    {
        // match colons that are not inside square brackets (because of ipv6) in group 1
        std::regex pattern(R"(\[(?:[^\[\]]*)\]|(:))");

        std::sregex_iterator regexIter(host.begin(), host.end(), pattern);
        std::sregex_iterator end;

        ssize_t lastColonPos = -1;

        // find last colon in host string (ignoring matches within square brackets)
        for( ; regexIter != end; regexIter++)
        {
            // "[1]": only consider captured colon (group 1), not square brackets (group 0)
            if ((*regexIter)[1].matched)
                lastColonPos = regexIter->position(1);
        }

        // append default port (if not specified otherwise)
        if(lastColonPos == -1)
            host += HOST_PORT_SEPARATOR + std::to_string(servicePort);
    }

    if(currentHostsVec.empty() )
        throw ProgException(
            "Hosts defined, but parsing resulted in an empty list. "
            "Given list: \"" + hostsStr + "\"");

    outHostsVec.insert(outHostsVec.end(), currentHostsVec.begin(), currentHostsVec.end() );
}

/**
 * Set blockSizeMix and blockSize from blockSizeOrigStr. Netbench mode allows a block (send) size
 * of 0 for a receive-only stream, which the mix parser rejects.
 */
void ProgArgs::applyBlockSizeStr()
{
    // (services receive an empty string for size 0, because the mix has no entries then)
    if(netBenchArgs.getUseNetBench() && ( (blockSizeOrigStr == "0") || blockSizeOrigStr.empty() ) )
    {
        blockSizeMix = BlockSizeMix();
        blockSize = 0;
        return;
    }

    blockSizeMix = BlockSizeMix::parse(blockSizeOrigStr);
    blockSize = blockSizeMix.getMaxSize();
}

/**
 * Parse numa zones string to fill numaZonesVec. Do nothing if numa zones string is empty.
 * Also applies the given zones to the current thread.
 *
 * Note: We use libnuma in NumaTk, but we don't allow libnuma's NUMA string format to build
 * our vector. That allows us to easily bind I/O workers round-robin to given zones in vec.
 *
 * @throw ProgException if a problem is found, e.g. numa zones string was not empty, but parsed
 * 		result is empty.
 */
void ProgArgs::parseNumaZones()
{
	if(numaZonesStr.empty() )
		return; // nothing to do

	if(!NumaTk::isNumaInfoAvailable() )
		throw ProgException("No NUMA zone info available.");

	LOGGER(Log_DEBUG, __func__ << ": "
		"numCores: " << std::thread::hardware_concurrency() << "; "
		"cpu core affinity list: " << NumaTk::getCurrentCPUAffinityStrHuman() << std::endl);

	if(numaZonesStr == NUMAZONES_ALL_ARG)
		numaZonesStr = NumaTk::getAllNumaZonesStr();

	LOGGER(Log_DEBUG, "raw numaZonesStr: " + numaZonesStr << std::endl);

	StringVec zonesStrVec; // temporary for split()

	// split by given delimiters and expand lists/ranges in square brackets
	TranslatorTk::splitAndExpandStr(numaZonesStr, ZONELIST_DELIMITERS, zonesStrVec);

	// delete empty string elements from vec (they come from delimiter use at beginning or end)
	TranslatorTk::eraseEmptyStringsFromVec(zonesStrVec);

	if(zonesStrVec.empty() )
		throw ProgException("NUMA zones defined, but parsing resulted in an empty list: " +
			numaZonesStr);

	// rebuild numaZonesStr clean from trimmed vec, because libnuma has probs with leading delimter
	numaZonesStr = "";
	for(unsigned i=0; i < zonesStrVec.size(); i++)
		numaZonesStr += (i ? "," : "") + zonesStrVec[i];

	LOGGER(Log_DEBUG, __func__ << ": "
		"zonesStrVec: " << TranslatorTk::stringVecToString(zonesStrVec, " ") << std::endl);

	// convert from string vector to int vector
	for(std::string& zoneStr : zonesStrVec)
		numaZonesVec.push_back(std::stoi(zoneStr) );

	// apply given zones to current thread
	NumaTk::bindToNumaZones(numaZonesStr);

	LOGGER(Log_DEBUG, __func__ << ": "
		"numCores: " << std::thread::hardware_concurrency() << "; "
		"cpu core affinity list after: " << NumaTk::getCurrentCPUAffinityStrHuman() << std::endl);
}

/**
 * Parse cpu cores string to fill cpuCoresVec. Do nothing if cpu cores string is empty.
 * Also applies the given cores to the current thread.
 *
 * @throw ProgException if a problem is found, e.g. cpu cores string was not empty, but parsed
 * 		result is empty.
 */
void ProgArgs::parseCPUCores()
{
	if(cpuCoresStr.empty() )
		return; // nothing to do

	if(cpuCoresStr == CPUCORES_ALL_ARG)
		cpuCoresStr = NumaTk::getCurrentCPUAffinityStr();

	LOGGER(Log_DEBUG, __func__ << ": "
		"raw cpuCoresStr: " + cpuCoresStr << std::endl);

	StringVec coresStrVec; // temporary for split()

	// split by given delimiters and expand lists/ranges in square brackets
	TranslatorTk::splitAndExpandStr(cpuCoresStr, ZONELIST_DELIMITERS, coresStrVec);

	// delete empty string elements from vec (they come from delimiter use at beginning or end)
	TranslatorTk::eraseEmptyStringsFromVec(coresStrVec);

	if(coresStrVec.empty() )
		throw ProgException("CPU cores defined, but parsing resulted in an empty list: " +
			cpuCoresStr);

	// rebuild numaZonesStr clean from trimmed vec, because libnuma has probs with leading delimter
	cpuCoresStr = "";
	for(unsigned i=0; i < coresStrVec.size(); i++)
		cpuCoresStr += (i ? "," : "") + coresStrVec[i];

	// convert from string vector to int vector
	for(std::string& coreStr : coresStrVec)
		cpuCoresVec.push_back(std::stoi(coreStr) );

	/* note: we don't sort the vectors here, because user might initionally have chosen the order
		based on order of other args like gpu IDs. */

	LOGGER(Log_DEBUG, __func__ << ": "
		"numCores: " << std::thread::hardware_concurrency() << "; "
		"cpu core affinity list before: " << TranslatorTk::intVecToHumanStr(cpuCoresVec) <<
		std::endl);

	// apply given cores to current thread
	NumaTk::bindToCPUCores(cpuCoresVec);

	LOGGER(Log_DEBUG, __func__ << ": "
		"numCores: " << std::thread::hardware_concurrency() << "; "
		"cpu core affinity list after: " << NumaTk::getCurrentCPUAffinityStrHuman() << std::endl);
}

/**
 * Parse GPU IDs string to fill gpuIDsVec. Do nothing if gpuIDsStr is empty.
 *
 * @throw ProgException if a problem is found, e.g. gpuIDsStr string was not empty, but parsed
 * 		result is empty.
 */
void ProgArgs::parseGPUIDs()
{
	if(useGpuFileApi && gpuIDsStr.empty() )
		throw ProgException("GPU-direct file API requested, but no GPU specified.");

	if(gpuIDsStr.empty() )
		return; // nothing to do

    #ifndef GPU_SUPPORT
        throw ProgException("GPU IDs defined, but built without GPU support (CUDA/HIP).");
    #else
        if(gpuIDsStr == GPUIDS_ALL_ARG)
        {
            gpuIDsStr = "";
            int numGPUs = GpuTk::getDeviceCount<ProgException>();

            for(int i=0; i < numGPUs; i++)
                gpuIDsStr += ( (i > 0) ? "," + std::to_string(i) : std::to_string(i) );
        }
    #endif // GPU_SUPPORT

	LOGGER(Log_DEBUG, __func__ << ": "
		"raw gpuIDsStr: " + gpuIDsStr << std::endl);

	StringVec gpuIDsStrVec; // temporary for split()

	// split by given delimiters and expand lists/ranges in square brackets
	TranslatorTk::splitAndExpandStr(gpuIDsStr, GPULIST_DELIMITERS, gpuIDsStrVec);

	// delete empty string elements from vec (they come from delimiter use at beginning or end)
	TranslatorTk::eraseEmptyStringsFromVec(gpuIDsStrVec);

	if(gpuIDsStrVec.empty() )
		throw ProgException("GPU IDs defined, but parsing resulted in an empty list: " +
			gpuIDsStr);

	// convert from string vector to int vector
	for(std::string& gpuIDStr : gpuIDsStrVec)
		gpuIDsVec.push_back(std::stoi(gpuIDStr) );

    #ifndef GPUFILE_SUPPORT
        if(useGpuFileApi)
            throw ProgException(GPUFILE_NOT_BUILT_MSG);
    #else
        if(useGpuFileApi && useGpuFileDriverOpen)
        {
            GpuFileTk::driverOpen<ProgException>();
            isGpuFileDriverOpen = true;
        }
    #endif // GPUFILE_SUPPORT

	LOGGER(Log_DEBUG, __func__ << ": "
		"gpu vec: " << TranslatorTk::intVecToHumanStr(gpuIDsVec) << std::endl);
}


/**
 * Load SPDK config json file. Intended for standalone mode or master of a distributed run, because
 * this sets the spdkConfJSON variable, which gets transferred to service instances if needed.
 *
 * @throw ProgException if a problem is found.
 */
void ProgArgs::loadSpdkConfigFile()
{
#ifdef SPDK_SUPPORT
    if(spdkConfFile.empty() )
        return; // nothing to do

    std::ifstream fileStream(spdkConfFile);
    if (!fileStream.is_open())
    {
        throw ProgException("Failed to open SPDK config file: " + spdkConfFile);
    }

    std::stringstream buffer;
    buffer << fileStream.rdbuf();

    this->spdkConfJSON = buffer.str();

#endif // SPDK_SUPPORT
}

/**
 * Activate the plugins given in pluginsStr and deactivate all others.
 *
 * @throw ProgException if a plugin is not compiled in.
 */
void ProgArgs::parsePlugins()
{
    for(Plugin* plugin : PluginRegistry::getAll() )
        plugin->setActive(false);

    pluginsVec.clear();

    TranslatorTk::splitAndExpandStr(pluginsStr, HOSTLIST_DELIMITERS, pluginsVec);
    TranslatorTk::eraseEmptyStringsFromVec(pluginsVec);

    for(const std::string& name : pluginsVec)
    {
        Plugin* plugin = PluginRegistry::find(name);

        if(!plugin)
            throw ProgException("Plugin not available in this " EXE_NAME " build: " + name + ". "
                "Available plugins: " + PluginRegistry::getNamesStr() );

        plugin->setActive(true);
    }
}

/**
 * Boost does not detect duplicate option names, so make sure no plugin option collides with a
 * core option or with another plugin. (Plugins only define long option names.)
 *
 * @throw ProgException if a duplicate is found.
 */
void ProgArgs::checkDuplicateArgNames()
{
    StringSet names;

    for(const bpo::options_description* desc : {&argsGenericDescription, &argsHiddenDescription} )
        for(const auto& option : desc->options() )
            if(!names.insert(option->long_name() ).second)
                throw ProgException("Duplicate option name in core options or plugins: " +
                    option->long_name() );
}

/**
 * Parse random number generator selection for random offsets and block variance..
 */
void ProgArgs::parseRandAlgos()
{
	RandAlgoType randAlgoBlockVariance = RandAlgoSelectorTk::stringToEnum(blockVarianceAlgo);
	if(randAlgoBlockVariance == RandAlgo_INVALID)
		throw ProgException("Invalid random generator selection for block variance: " +
			blockVarianceAlgo);

	if(!randOffsetAlgo.empty() )
	{
        RandAlgoType randAlgoOffsets = RandAlgoSelectorTk::stringToEnum(randOffsetAlgo);
        if(randAlgoOffsets == RandAlgo_INVALID)
            throw ProgException("Invalid random generator selection for random offsets: " +
                randOffsetAlgo);
	}
}

/**
 * Scan a given dir or S3 bucket with optional prefix ("s3://mybucket/myprefix") to use instead of
 * providing a treefile. The result is a treefile which gets stored under treeFilePath. For
 * distributed runs with services, the scan runs on the master instance.
 */
void ProgArgs::scanCustomTree()
{
    if(treeScanPath.empty() )
        return;

    if(runAsService)
        throw ProgException("Tree scan cannot be used in service instance startup mode.");

    // check for BENCHPATH_PREFIX_S3 prefix
    if(StringTk::checkForPrefix(treeScanPath, BENCHPATH_PREFIX_S3) )
    {
        s3Args.scanCustomTree(*this);
        return;
    }

	// we're scanning a POSIX path...

    LOGGER(Log_DEBUG, "Starting POSIX tree scan..." << std::endl);

    StringTk::checkAndErasePrefix(treeScanPath, BENCHPATH_PREFIX_POSIX);

    FileTk::scanCustomTree(*this, treeScanPath, treeFilePath);
}

/**
 * If tree file is given, load PathStores from tree file. Otherwise do nothing.
 *
 * @throw ProgException on error, such as tree file not exists.
 */
void ProgArgs::loadCustomTreeFile()
{
	if(treeFilePath.empty() )
		return; // nothing to do

	// load directory tree

	if(runCreateDirsPhase || runDeleteDirsPhase)
	{
		customTree.dirs.loadDirsFromFile(treeFilePath);
		customTree.dirs.sortByPathLen();
	}

	// load file trees

	if(runCreateFilesPhase || runStatFilesPhase || runReadPhase || runDeleteFilesPhase ||
		s3Args.getRunS3AclPut() || s3Args.getRunS3AclGet() || s3Args.getRunS3BucketAclPut() ||
		s3Args.getRunS3BucketAclGet() )
	{
		// load tree of non-shared files (i.e. files that are equal to or smaller than blocksize)

		// (note: fileShareSize is guaranteed to not be 0, thus the "fileShareSize-1" is ok)
		customTree.filesNonShared.setBlockSize(blockSize);
		customTree.filesNonShared.loadFilesFromFile(
			treeFilePath, 0, fileShareSize-1, treeRoundUpSize);
		customTree.filesNonShared.sortByFileSize();

		// load tree of shared files (i.e. files that are greater than blocksize)

		/* (note: workers use the same condition in prepareCustomTreePathStores() to decide special
            handing of tree file) */
		if(runAsService && (benchMode == BenchMode_S3) && runCreateFilesPhase &&
			(numDataSetThreads != numThreads) && !s3Args.getUseS3MPUSharing() )
		{
			/* shared s3 uploads of an object possible, but only among threads within the same
				service instance (due to the uploadID not beeing shared among service instances).
				thus we split into full files per service according to rank offset. workers can
				afterwards grab shared files from this by subtracting the service's rank offset */

			size_t serviceRank = rankOffset / numThreads;
			size_t numServiceRanksTotal = numDataSetThreads / numThreads;
			PathStore filesSharedTemp;

			// build temporary list of files that are shareable based on their size
			filesSharedTemp.setBlockSize(blockSize);
			filesSharedTemp.loadFilesFromFile(treeFilePath, fileShareSize, ~0ULL, treeRoundUpSize);
			filesSharedTemp.sortByFileSize();

			// apply individual list of shared files for this worker
			// (note: getWorkerSublistNonShared() to get full files, not parts of files)
			customTree.filesShared.setBlockSize(blockSize);
			filesSharedTemp.getWorkerSublistNonShared(serviceRank, numServiceRanksTotal, false,
				customTree.filesShared);
		}
		else
		{
			// this is the normal case: fair sharing across all services/workers based on blocksize

			customTree.filesShared.setBlockSize(blockSize);
			customTree.filesShared.loadFilesFromFile(
				treeFilePath, fileShareSize, ~0ULL, treeRoundUpSize);
			customTree.filesNonShared.sortByFileSize();
		}
	}
}


/**
 * Load svcPasswordFile and set svcPasswordHash. svcPasswordHash will be left empty if no password
 * file is given.
 *
 * @throw ProgException on error, e.g. file open failed or file empty.
 */
void ProgArgs::loadServicePasswordFile()
{
    if(svcPasswordFile.empty() )
        return; // nothing to do

    std::string lineStr;

    std::ifstream fileStream(svcPasswordFile);
    if(!fileStream)
        throw ProgException("Opening service password file failed: " + svcPasswordFile);

    // read first line
    std::getline(fileStream, lineStr);

    if(lineStr.empty() )
        throw ProgException("First line in service password file is empty: " + svcPasswordFile);

    svcPasswordHash = HashTk::simple128(lineStr);
}

/**
 * Turn given path into an absolute path. If given path was absolute before, it is returned
 * unmodified. Otherwise the path to the current work dir is prepended.
 *
 * This is intentionally not using realpath() to allow symlinks pointing to different dirs on
 * different hosts in distributed mode. On the other hand, we need absolute paths for distributed
 * mode to be independent of the current work dir, hence this approach.
 *
 * @pathStr possibly relative path, may not be empty.
 * @return absolute path.
 * @throw ProgException on error, e.g. pathStr empty or unable to resolve current working dir.
 */
std::string ProgArgs::absolutePath(std::string pathStr)
{
	if(pathStr.empty() )
		throw ProgException("The absolutePath() method can't handle empty paths");

	if(pathStr[0] == '/')
		return pathStr; // pathStr was already absolute, so nothing to do

#ifdef CYGWIN_SUPPORT
    // native windows notation: drive letter ("C:\dir", "C:/dir") or UNC path ("\\server\share")
    bool isDrivePath = (pathStr.size() >= 3) && isalpha( (unsigned char)pathStr[0]) &&
        (pathStr[1] == ':') && ( (pathStr[2] == '\\') || (pathStr[2] == '/') );
    bool isUNCPath = (pathStr.size() >= 2) && (pathStr[0] == '\\') && (pathStr[1] == '\\');

    if(isDrivePath || isUNCPath)
        return pathStr;
#endif // CYGWIN_SUPPORT

	std::array<char, PATH_MAX> currentWorkDir;

	char* getCWDRes = getcwd(currentWorkDir.data(), PATH_MAX);
	if(!getCWDRes)
		throw ProgException(std::string("Failed to resolve current work dir. ") +
			"SysErr: " + strerror(errno) );

	std::string returnPath = std::string(currentWorkDir.data() ) + "/" + pathStr;;

	return returnPath;
}

/**
 * Find out type of given path. Fail if none of BenchPathType.
 *
 * @pathStr path for which we want to find out the type; defaults to BenchPathType_FILE is entry
 * 	does not exist.
 * @throw ProgException if path type is none of BenchPathType or if stat() error occurs.
 */
BenchPathType ProgArgs::findBenchPathType(std::string pathStr)
{
	struct stat statBuf;

#ifdef CYGWIN_SUPPORT
    if(WinIOTk::isWinDevicePath(pathStr) )
        return BenchPathType_BLOCKDEV; // (e.g. "\\\\.\\PhysicalDrive2", which cygwin can't stat)
#endif // CYGWIN_SUPPORT

	int statRes = stat(pathStr.c_str(), &statBuf);
	if(statRes == -1)
	{
		if(errno != ENOENT)
			throw ProgException("Unable to check type of benchmark path: " + pathStr + "; "
				"SysErr: " + strerror(errno) );

		return BenchPathType_FILE;
	}

    switch(statBuf.st_mode & S_IFMT)
    {
		case S_IFBLK: return BenchPathType_BLOCKDEV;
		case S_IFDIR: return BenchPathType_DIR;
		case S_IFREG: return BenchPathType_FILE;
		case S_IFCHR: return BenchPathType_FILE; // for "/dev/null"
    }

    throw ProgException("Invalid path type: " + pathStr);
}

/**
 * Find out if the given path exists as dir or file.
 *
 * @pathStr the path to be checked for existence.
 * @return false if not exists, true in all other cases (including errors other than not-exists).
 */
bool ProgArgs::checkPathExists(std::string pathStr)
{
	struct stat statBuf;

	int statRes = stat(pathStr.c_str(), &statBuf);
	if(statRes == -1)
	{
		if(errno == ENOENT)
			return false;

		return true;
	}

   return true;
}

/**
 * Check if user gave the argument to print help. If this returns true, then the rest of the
 * settings in this class is not initialized, so may not be used.
 *
 * @return true if help text was requested.
 */
bool ProgArgs::hasUserRequestedHelp()
{
	if(argsVariablesMap.count(ARG_HELP_LONG) ||
		argsVariablesMap.count(ARG_HELP_SHORT) ||
		argsVariablesMap.count(ARG_HELPBLOCKDEV_LONG) ||
		argsVariablesMap.count(ARG_HELPLARGE_LONG) ||
		argsVariablesMap.count(ARG_HELPMULTIFILE_LONG) ||
		argsVariablesMap.count(ARG_HELPMPI_LONG) ||
		argsVariablesMap.count(ARG_HELPNETBENCH_LONG) ||
		argsVariablesMap.count(ARG_HELPS3_LONG) ||
		argsVariablesMap.count(ARG_HELPDISTRIBUTED_LONG) ||
		argsVariablesMap.count(ARG_HELPALLOPTIONS_LONG) )
		return true;

	return false;
}

/**
 * Print help text based on user-given selection.
 */
void ProgArgs::printHelp()
{
	if(argsVariablesMap.count(ARG_HELP_LONG) ||
		argsVariablesMap.count(ARG_HELP_SHORT) )
		printHelpOverview();
	else
	if(argsVariablesMap.count(ARG_HELPBLOCKDEV_LONG) ||
		argsVariablesMap.count(ARG_HELPLARGE_LONG) )
		printHelpBlockDev();
	else
	if(argsVariablesMap.count(ARG_HELPMULTIFILE_LONG) )
		printHelpMultiFile();
	else
	if(argsVariablesMap.count(ARG_HELPMPI_LONG) )
		mpiIoArgs.printHelp();
	else
	if(argsVariablesMap.count(ARG_HELPNETBENCH_LONG) )
		netBenchArgs.printHelp();
	else
#ifdef S3_SUPPORT
	if(argsVariablesMap.count(ARG_HELPS3_LONG) )
		s3Args.printHelp();
	else
#endif // S3_SUPPORT
	if(argsVariablesMap.count(ARG_HELPDISTRIBUTED_LONG) )
		printHelpDistributed();
	else
	if(argsVariablesMap.count(ARG_HELPALLOPTIONS_LONG) )
		printHelpAllOptions();
}

void ProgArgs::printHelpOverview()
{
	std::cout <<
		EXE_NAME " - A distributed benchmark for files, objects and blocks" ENDL
		std::endl <<
		"Version: " EXE_VERSION ENDL
		std::endl <<
		"Tests include throughput, IOPS and access latency. Live statistics show how the" ENDL
		"system behaves under load and whether it is worth waiting for the end result." ENDL
		std::endl <<
		"Get started by selecting what you want to test..." ENDL
		std::endl <<
		"Large shared files or block devices (e.g. streaming or random IOPS):" ENDL
		"  $ " EXE_NAME " --" ARG_HELPLARGE_LONG ENDL
		std::endl <<
		"Multiple dirs and files per thread (e.g. lots of small files):" ENDL
		"  $ " EXE_NAME " --" ARG_HELPMULTIFILE_LONG ENDL
		std::endl <<
#ifdef S3_SUPPORT
		"S3 object storage:" ENDL
		"  $ " EXE_NAME " --" ARG_HELPS3_LONG ENDL
		std::endl <<
#endif // S3_SUPPORT
		"Multiple clients (e.g. shared file systems):" ENDL
		"  $ " EXE_NAME " --" ARG_HELPDISTRIBUTED_LONG ENDL
		std::endl <<
		"Network benchmarking between hosts:" ENDL
		"  $ " EXE_NAME " --" ARG_HELPNETBENCH_LONG ENDL
		std::endl <<
		"Launch via mpirun/srun (any mode) and MPI-IO:" ENDL
		"  $ " EXE_NAME " --" ARG_HELPMPI_LONG ENDL
		std::endl <<
		"See all available options (e.g. csv file output):" ENDL
		"  $ " EXE_NAME " --" ARG_HELPALLOPTIONS_LONG ENDL
		std::endl <<
		"Happy benchmarking!" << std::endl;
}

void ProgArgs::printHelpAllOptions()
{
	std::cout <<
		"Overview of all available options." ENDL
		std::endl <<
		"Usage: ./" EXE_NAME " [OPTIONS] PATH [MORE_PATHS]" ENDL
		std::endl;

	std::cout << "All options in alphabetical order:" << std::endl;
	std::cout << argsGenericDescription << std::endl;
}

void ProgArgs::printHelpBlockDev()
{
	std::cout <<
		"Block device & large shared file testing." ENDL
		std::endl <<
		"Usage: ./" EXE_NAME " [OPTIONS] PATH [MORE_PATHS]" ENDL
		std::endl;

	bpo::options_description argsBlockdevBasicDescription(
		"Basic Options", TerminalTk::getTerminalLineLength(80) );

	argsBlockdevBasicDescription.add_options()
		(ARG_CREATEFILES_LONG "," ARG_CREATEFILES_SHORT, bpo::bool_switch(&this->runCreateFilesPhase),
			"Write to given block device(s) or file(s).")
		(ARG_READ_LONG "," ARG_READ_SHORT, bpo::bool_switch(&this->runReadPhase),
			"Read from given block device(s) or file(s).")
		(ARG_FILESIZE_LONG "," ARG_FILESIZE_SHORT, bpo::value(&this->fileSize),
			"Block device or file size to use. (Default: 0)")
		(ARG_BLOCK_LONG "," ARG_BLOCK_SHORT, bpo::value(&this->blockSize),
			"Number of bytes to read/write in a single operation. (Default: 1M)")
		(ARG_NUMTHREADS_LONG "," ARG_NUMTHREADS_SHORT, bpo::value(&this->numThreads),
			"Number of I/O worker threads. (Default: 1)")
    ;

    std::cout << argsBlockdevBasicDescription << std::endl;

	bpo::options_description argsBlockdevFrequentDescription(
		"Frequently Used Options", TerminalTk::getTerminalLineLength(80) );

	argsBlockdevFrequentDescription.add_options()
		(ARG_DIRECTIO_LONG, bpo::bool_switch(&this->useDirectIO),
			"Use direct IO to avoid buffering/caching.")
        (ARG_FILEOFFSET_LONG, bpo::value(&this->fileOffsetOrigStr),
            "Minimum offset within block device(s) or file(s) for all read/write operations. The "
            "given \"--" ARG_FILESIZE_LONG "\" is relative to this offset. (Default: 0)")
		(ARG_IODEPTH_LONG, bpo::value(&this->ioDepth),
			"Depth of I/O queue per thread for asynchronous read/write. Setting this to 2 or "
            "higher turns on async I/O (libaio, or io_uring with \"--" ARG_IOURING_LONG "\"). "
            "(Default: 1)")
		(ARG_RANDOMOFFSETS_LONG, bpo::bool_switch(&this->useRandomOffsets),
			"Read/write at random offsets.")
		(ARG_RANDOMAMOUNT_LONG, bpo::value(&this->randomAmount),
			"Number of bytes to write/read when using random offsets. (Default: Set to aggregate "
			"file size)")
		(ARG_NORANDOMALIGN_LONG, bpo::bool_switch(&this->useRandomUnaligned),
			"Do not align offsets to block size for random IO.")
		(ARG_LATENCY_LONG, bpo::bool_switch(&this->showLatency),
			"Show minimum, average and maximum latency for read/write operations.")
	;

    std::cout << argsBlockdevFrequentDescription << std::endl;

	bpo::options_description argsBlockdevMiscDescription(
		"Miscellaneous Options", TerminalTk::getTerminalLineLength(80) );

	argsBlockdevMiscDescription.add_options()
		(ARG_NUMAZONES_LONG, bpo::value(&this->numaZonesStr),
			"Comma-separated list of NUMA zones to bind this process to. If multiple zones are "
			"given, then worker threads are bound round-robin to the zones. "
			"(Hint: See 'lscpu' for available NUMA zones.)")
		(ARG_LATENCYPERCENTILES_LONG, bpo::bool_switch(&this->showLatencyPercentiles),
			"Show latency percentiles.")
		(ARG_LATENCYHISTOGRAM_LONG, bpo::bool_switch(&this->showLatencyHistogram),
			"Show latency histogram.")
        (ARG_LATENCYHISTOGRAMGROUPED_LONG, bpo::bool_switch(&this->showLatencyHistogramGrouped),
            "Show consolidated, decade-grouped latency histogram summary. More readable than \"--"
            ARG_LATENCYHISTOGRAM_LONG "\" when latency values have a lot of variance.")
        (ARG_GRAPH_LONG, bpo::bool_switch(&this->showGraph),
            "Show a graph of the throughput over time in the phase results.")
		(ARG_SHOWALLELAPSED_LONG, bpo::bool_switch(&this->showAllElapsed),
			"Show elapsed time to completion of each I/O worker thread.")
	;

    std::cout << argsBlockdevMiscDescription << std::endl;

    std::cout <<
    	"Examples:" ENDL
		"  Sequentially write 4 large files and test random read IOPS for max 20 seconds:" ENDL
		"    $ " EXE_NAME " -w -b 4M -t 16 --direct -s 20g \"/mnt/myfs/file[1-4]\"" ENDL
		"    $ " EXE_NAME " -r -b 4k -t 16 --iodepth 16 --direct --rand --timelimit 20 \\" ENDL
		"        \"/mnt/myfs/file[1-4]\"" ENDL
		std::endl <<
		"  Test 4KiB multi-threaded write IOPS of devices /dev/nvme0n1 & /dev/nvme1n1:" ENDL
		"    $ " EXE_NAME " -w -b 4K -t 16 --iodepth 16 --direct --rand \\" ENDL
		"        /dev/nvme0n1 /dev/nvme1n1" ENDL
		std::endl <<
		"  Test 4KiB block random read latency of device /dev/nvme0n1:" ENDL
		"    $ " EXE_NAME " -r -b 4K --lat --direct --rand /dev/nvme0n1" ENDL
#ifdef GPU_SUPPORT
		std::endl <<
		"  Stream data from large file into memory of first 2 GPUs:" ENDL
		"    $ " EXE_NAME " -r -b 1M -t 8 --gpuids 0,1 \\" ENDL
		"        /mnt/myfs/file1" ENDL
#endif
#ifdef GPUFILE_SUPPORT
		std::endl <<
		"  Stream data from large file into all GPUs via GPU-direct storage access:" ENDL
		"    $ " EXE_NAME " -r -b 1M -t 8 --gpuids all --gpudirect \\" ENDL
		"        /mnt/myfs/file1" ENDL
#endif
		std::endl;
}

void ProgArgs::printHelpMultiFile()
{
	std::cout <<
		"Multi-file / multi-directory testing." ENDL
		std::endl <<
		"Usage: ./" EXE_NAME " [OPTIONS] DIRECTORY [MORE_DIRECTORIES]" ENDL
		std::endl;

	bpo::options_description argsMultiFileBasicDescription(
		"Basic Options", TerminalTk::getTerminalLineLength(80) );

	argsMultiFileBasicDescription.add_options()
		(ARG_CREATEDIRS_LONG "," ARG_CREATEDIRS_SHORT, bpo::bool_switch(&this->runCreateDirsPhase),
			"Create directories. (Already existing dirs are not treated as error.)")
		(ARG_CREATEFILES_LONG "," ARG_CREATEFILES_SHORT,
			bpo::bool_switch(&this->runCreateFilesPhase),
			"Write files. Create them if they don't exist.")
		(ARG_READ_LONG "," ARG_READ_SHORT, bpo::bool_switch(&this->runReadPhase),
			"Read files.")
		(ARG_STATFILES_LONG, bpo::bool_switch(&this->runStatFilesPhase),
			"Read file status attributes (file size, owner etc).")
		(ARG_DELETEFILES_LONG "," ARG_DELETEFILES_SHORT,
			bpo::bool_switch(&this->runDeleteFilesPhase),
			"Delete files.")
		(ARG_DELETEDIRS_LONG "," ARG_DELETEDIRS_SHORT, bpo::bool_switch(&this->runDeleteDirsPhase),
			"Delete directories.")
		(ARG_NUMTHREADS_LONG "," ARG_NUMTHREADS_SHORT, bpo::value(&this->numThreads),
			"Number of I/O worker threads. (Default: 1)")
		(ARG_NUMDIRS_LONG "," ARG_NUMDIRS_SHORT, bpo::value(&this->numDirs),
			"Number of directories per I/O worker thread. This can be 0 to disable creation of any "
			"subdirs, in which case all workers share the given dir. (Default: 1)")
		(ARG_NUMFILES_LONG "," ARG_NUMFILES_SHORT, bpo::value(&this->numFilesOrigStr),
			"Number of files per thread per directory. (Default: 1) Example: \""
			"-" ARG_NUMTHREADS_SHORT "2 -" ARG_NUMDIRS_SHORT "3 -" ARG_NUMFILES_SHORT "4\" will "
			"use 2x3x4=24 files.")
		(ARG_FILESIZE_LONG "," ARG_FILESIZE_SHORT, bpo::value(&this->fileSize),
			"File size. (Default: 0)")
		(ARG_BLOCK_LONG "," ARG_BLOCK_SHORT, bpo::value(&this->blockSize),
			"Number of bytes to read/write in a single operation. (Default: 1M)")
    ;

    std::cout << argsMultiFileBasicDescription << std::endl;

	bpo::options_description argsMultiFileFrequentDescription(
		"Frequently Used Options", TerminalTk::getTerminalLineLength(80) );

	argsMultiFileFrequentDescription.add_options()
		(ARG_DIRECTIO_LONG, bpo::bool_switch(&this->useDirectIO),
			"Use direct IO.")
		(ARG_IODEPTH_LONG, bpo::value(&this->ioDepth),
			"Depth of I/O queue per thread for asynchronous read/write. Setting this to 2 or "
            "higher turns on async I/O (libaio, or io_uring with \"--" ARG_IOURING_LONG "\"). "
            "(Default: 1)")
		(ARG_LATENCY_LONG, bpo::bool_switch(&this->showLatency),
			"Show minimum, average and maximum latency for read/write operations and entries. "
			"In read and write phases, entry latency includes file open, read/write and close.")
	;

    std::cout << argsMultiFileFrequentDescription << std::endl;

	bpo::options_description argsMultiFileMiscDescription(
		"Miscellaneous Options", TerminalTk::getTerminalLineLength(80) );

	argsMultiFileMiscDescription.add_options()
		(ARG_NUMAZONES_LONG, bpo::value(&this->numaZonesStr),
			"Comma-separated list of NUMA zones to bind this process to. If multiple zones are "
			"given, then worker threads are bound round-robin to the zones. "
			"(Hint: See 'lscpu' for available NUMA zones.)")
		(ARG_LATENCYPERCENTILES_LONG, bpo::bool_switch(&this->showLatencyPercentiles),
			"Show latency percentiles.")
		(ARG_LATENCYHISTOGRAM_LONG, bpo::bool_switch(&this->showLatencyHistogram),
			"Show latency histogram.")
        (ARG_LATENCYHISTOGRAMGROUPED_LONG, bpo::bool_switch(&this->showLatencyHistogramGrouped),
            "Show consolidated, decade-grouped latency histogram summary. More readable than \"--"
            ARG_LATENCYHISTOGRAM_LONG "\" when latency values have a lot of variance.")
        (ARG_GRAPH_LONG, bpo::bool_switch(&this->showGraph),
            "Show a graph of the throughput (or entries per second) over time in the phase "
            "results.")
		(ARG_IGNOREDELERR_LONG, bpo::bool_switch(&this->ignoreDelErrors),
			"Ignore not existing files/dirs in deletion phase instead of treating this as error.")
	;

    std::cout << argsMultiFileMiscDescription << std::endl;

    std::cout <<
    	"Examples:" ENDL
		"  Test 2 threads, each creating 3 directories with 4 1MiB files inside:" ENDL
		"    $ " EXE_NAME " -w -d -t 2 -n 3 -N 4 -s 1m -b 1m /data/testdir" ENDL
		std::endl <<
		"  Same as above with long option names:" ENDL
		"    $ " EXE_NAME " --write --mkdirs --threads 2 --dirs 3 --files 4 --size 1m \\" ENDL
		"        --block 1m /data/testdir" ENDL
		std::endl <<
		"  Test 2 threads, each reading 4 1MB files from 3 directories in 128KiB blocks:" ENDL
		"    $ " EXE_NAME " -r -t 2 -n 3 -N 4 -s 1m -b 128k /data/testdir" ENDL
#ifdef GPU_SUPPORT
		std::endl <<
		"  As above, but also copy data into memory of first 2 GPUs:" ENDL
		"    $ " EXE_NAME " -r -t 2 -n 3 -N 4 -s 1m -b 128k \\" ENDL
		"        --gpuids 0,1 /data/testdir" ENDL
#endif
#ifdef GPUFILE_SUPPORT
		std::endl <<
		"  As above, but read data into first 2 GPUs via GPU-direct storage access:" ENDL
		"    $ " EXE_NAME " -r -t 2 -n 3 -N 4 -s 1m -b 128k \\" ENDL
		"        --gpuids 0,1 --gpudirect /data/testdir" ENDL
#endif
		std::endl <<
		"  Delete files and directories created by example above:" ENDL
		"    $ " EXE_NAME " -F -D -t 2 -n 3 -N 4 /data/testdir" <<
		std::endl;
}


void ProgArgs::printHelpDistributed()
{
	std::cout <<
		"Distributed benchmarking with multiple clients." ENDL
		std::endl <<
		"Usage:" ENDL
		"  First, start " EXE_NAME " in service mode on multiple hosts:" ENDL
		"  $ " EXE_NAME " --service [OPTIONS]" ENDL
		std::endl <<
		"  Then run master anywhere on the network to start benchmarks on service hosts:" ENDL
		"  $ " EXE_NAME " --hosts HOST_1,...,HOST_N [OPTIONS] PATH [MORE_PATHS]" ENDL
		std::endl <<
		"  When you're done, quit all services:" ENDL
		"  $ " EXE_NAME " --hosts HOST_1,...,HOST_N --quit" ENDL
		std::endl;

	bpo::options_description argsDistributedBasicDescription(
		"Basic Options", TerminalTk::getTerminalLineLength(80) );

    argsDistributedBasicDescription.add_options()
        (ARG_HOSTS_LONG, bpo::value(&this->hostsStr),
            "List of hosts in service mode (separated by comma, space, or newline) for coordinated "
            "benchmark. When this argument is used, this program instance runs in master mode to "
            "coordinate the given service mode hosts. The given number of threads, dirs and files "
            "is per-service then. (Format: hostname[:port])")
        (ARG_HOSTSFILE_LONG, bpo::value(&this->hostsFilePath),
            "Path to file containing line-separated service hosts to use for benchmark. Lines "
            "starting with \"#\" will be ignored. (Format: hostname[:port])")
        (ARG_RUNASSERVICE_LONG, bpo::bool_switch(&this->runAsService),
            "Run as service for distributed mode, waiting for requests from master.")
        (ARG_QUIT_LONG, bpo::bool_switch(&this->quitServices),
            "Quit services on given service mode hosts.")
    ;

    std::cout << argsDistributedBasicDescription << std::endl;

	bpo::options_description argsDistributedFrequentDescription(
		"Frequently Used Options", TerminalTk::getTerminalLineLength(80) );

	argsDistributedFrequentDescription.add_options()
		(ARG_NUMAZONES_LONG, bpo::value(&this->numaZonesStr),
			"Comma-separated list of NUMA zones to bind this service to. If multiple zones are "
			"given, then worker threads are bound round-robin to the zones. "
			"(Hint: See 'lscpu' for available NUMA zones.)")
		(ARG_SERVICEPORT_LONG, bpo::value(&this->servicePort),
			"TCP communication port of service. (Default: " ARGDEFAULT_SERVICEPORT_STR ") "
			"Different ports can be used to run multiple service instances on different NUMA "
            "zones of a host. 0 lets the OS choose a free port, which the service prints at "
            "start.")
	;

    std::cout << argsDistributedFrequentDescription << std::endl;

	bpo::options_description argsDistributedMiscDescription(
		"Miscellaneous Options", TerminalTk::getTerminalLineLength(80) );

	argsDistributedMiscDescription.add_options()
		(ARG_NOSVCPATHSHARE_LONG, bpo::bool_switch(&this->noSharedServicePath),
			"Benchmark paths are not shared between service hosts. Thus, each service host will"
			"work on the full given dataset instead of its own fraction of the data set.")
        (ARG_SVCSTATS_LONG, bpo::value(&this->svcStatsOrigStr),
            "Per-service statistics of a distributed run in the result table on the console and in "
            "the json result file. This value is a comma-separated list of the following: "
            "\"" ARG_SVCSTATS_ELAPSED_NAME "\" for the completion time of each service instance "
            "ordered by slowest thread; \"" ARG_SVCSTATS_LAT_NAME "\" for the min/avg/max latency "
            "of each service instance; \"" ARG_SVCSTATS_PERCENT_NAME "\" for the latency "
            "percentiles of each service instance (see \"--" ARG_LATENCYPERCENT9S_LONG "\"); "
            "\"" ARG_SVCSTATS_LATHISTO_NAME "\" for the latency histogram of each service instance "
            "(json result file only); \"" ARG_SVCSTATS_MINMAX_NAME "\" for the service instances "
            "with the lowest and the highest IOPS and throughput (rate and host name, plus the "
            "average over the services) based on each service's own completion time, in netbench "
            "mode separately for servers and clients; \"" ARG_SVCSTATS_PING_NAME "\" for the "
            "response time of each service instance in the fullscreen live stats; "
            "\"" ARG_SVCSTATS_ALL_NAME "\" for all of these.")
		(ARG_INTERRUPT_LONG, bpo::bool_switch(&this->interruptServices),
			"Interrupt current benchmark phase on given service mode hosts.")
		(ARG_FOREGROUNDSERVICE_LONG, bpo::bool_switch(&this->runServiceInForeground),
			"When running as service, stay in foreground and connected to console instead of "
			"detaching from console and daemonizing into background.")
	;

    std::cout << argsDistributedMiscDescription << std::endl;

    std::cout <<
    	"Examples:" ENDL
		"  Start services on hosts node001 and node002:" ENDL
		"    $ ssh node001 " EXE_NAME " --service" ENDL
		"    $ ssh node002 " EXE_NAME " --service" ENDL
		std::endl <<
		"  Run distributed test on node001 and node002, using 4 threads per service" ENDL
		"  instance and creating 8 dirs per thread, each containing 16 1MiB files:" ENDL
		"    $ " EXE_NAME " --hosts \"node00[1-2]\" \\" ENDL
		"        -t 4 -d -n 8 -w -N 16 -s 1M /data/testdir" ENDL
		std::endl <<
		"  Quit services on host IPs 192.168.0.1 and 192.168.0.3:" ENDL
		"    $ " EXE_NAME " --hosts \"192.168.0.[1,3]\" --quit" <<
		std::endl;
}

/**
 * Check if user gave the argument to print version and build info. If this returns true, then the
 * rest of the settings in this class is not initialized, so may not be used.
 *
 * @return true if version info was requested.
 */
bool ProgArgs::hasUserRequestedVersion()
{
	if(argsVariablesMap.count(ARG_VERSION_LONG) )
		return true;

	return false;
}

/**
 * Check if user gave the argument to do only a dry run.
 *
 * @return true if dry run requested.
 */
bool ProgArgs::hasUserRequestedDryRun()
{
	if(argsVariablesMap.count(ARG_DRYRUN_LONG) )
		return true;

	return false;
}

/**
 * Print version and included optional build features.
 */
void ProgArgs::printVersionAndBuildInfo()
{
	std::ostringstream includedStream; // included optional build features
	std::ostringstream notIncludedStream; // not included optional build features

	std::cout << EXE_NAME << std::endl;
	std::cout << " * Version: " EXE_VERSION << std::endl;
	std::cout << " * Net protocol version: " HTTP_PROTOCOLVERSION << std::endl;
	std::cout << " * Build date: " __DATE__ << " " << __TIME__ << std::endl;

#ifdef ALTHTTPSVC_SUPPORT
	includedStream << "althttpsvc ";
#else
	notIncludedStream << "althttpsvc ";
#endif

#ifdef BACKTRACE_SUPPORT
	includedStream << "backtrace ";
#else
	notIncludedStream << "backtrace ";
#endif

#ifdef COREBIND_SUPPORT
	includedStream << "corebind ";
#else
	notIncludedStream << "corebind ";
#endif

#ifdef CUDA_SUPPORT
	includedStream << "cuda ";
#else
	notIncludedStream << "cuda ";
#endif

#ifdef CUFILE_SUPPORT
	includedStream << "cufile/gds ";
#else
	notIncludedStream << "cufile/gds ";
#endif

#ifdef GPUVERIFY_SUPPORT
    includedStream << "gpuverify ";
#else
    notIncludedStream << "gpuverify ";
#endif

#ifdef HDFS_SUPPORT
	includedStream << "hdfs ";
#else
	notIncludedStream << "hdfs ";
#endif

#ifdef HIP_SUPPORT
    includedStream << "hip ";
#else
    notIncludedStream << "hip ";
#endif

#ifdef HIPFILE_SUPPORT
    includedStream << "hipfile ";
#else
    notIncludedStream << "hipfile ";
#endif

#ifdef LIBAIO_SUPPORT
	includedStream << "libaio ";
#else
	notIncludedStream << "libaio ";
#endif

#ifdef LIBURING_SUPPORT
    includedStream << "liburing ";
#else
    notIncludedStream << "liburing ";
#endif

    netBenchArgs.printBuildInfo(includedStream, notIncludedStream);

#ifdef LIBNUMA_SUPPORT
	includedStream << "libnuma ";
#else
	notIncludedStream << "libnuma ";
#endif

    mpiIoArgs.printBuildInfo(includedStream, notIncludedStream);

#ifdef USE_MIMALLOC
	includedStream << "mimalloc ";
#else
	notIncludedStream << "mimalloc ";
#endif

    s3Args.printBuildInfo(includedStream, notIncludedStream);

#ifdef SPDK_SUPPORT
    includedStream << FEATURE_NAME_SPDK << " ";
#else
    notIncludedStream << FEATURE_NAME_SPDK << " ";
#endif

#ifdef SYNCFS_SUPPORT
	includedStream << "syncfs ";
#else
	notIncludedStream << "syncfs ";
#endif

#ifdef SYSCALLH_SUPPORT
	includedStream << "syscallh ";
#else
	notIncludedStream << "syscallh ";
#endif

#ifdef THREADNAME_SUPPORT
	includedStream << "threadname ";
#else
	notIncludedStream << "threadname ";
#endif

	std::cout << " * Included optional build features: " <<
		(includedStream.str().empty() ? "-" : includedStream.str() ) << std::endl;
	std::cout << " * Excluded optional build features: " <<
		(notIncludedStream.str().empty() ? "-" : notIncludedStream.str() ) << std::endl;
    std::cout << " * Included plugins: " << PluginRegistry::getNamesStr(" ") << std::endl;

    if(!NetBenchProgArgs::getLibfabricVersionStr().empty() )
        std::cout << " * libfabric version: " << NetBenchProgArgs::getLibfabricVersionStr() <<
            std::endl;

    std::cout << " * System steady clock precision: " <<
        ( (double)std::chrono::steady_clock::period::num / std::chrono::steady_clock::period::den)
        << " sec" << std::endl;
}

/**
 * Sets the arguments that are relevant for a new benchmark in service mode.
 *
 * @throw ProgException if configuration error is detected or if bench dirs cannot be accessed.
 */
void ProgArgs::setFromPropertyTreeForService(bpt::ptree& tree)
{
	// note: alphabetical order by variable name ("benchLabel", "benchPathStr" etc)

	benchLabel = tree.get<std::string>(ARG_BENCHLABEL_LONG);
    benchMode = (BenchMode)tree.get<unsigned short>(ARG_BENCHMODE_LONG);
	benchPathStr = tree.get<std::string>(ARG_BENCHPATHS_LONG);
    blockSizeOrigStr = tree.get<std::string>(ARG_BLOCK_LONG);
	blockVarianceAlgo = tree.get<std::string>(ARG_BLOCKVARIANCEALGO_LONG);
	blockVariancePercent = tree.get<unsigned>(ARG_BLOCKVARIANCE_LONG);
	doDirectVerify = tree.get<bool>(ARG_VERIFYDIRECT_LONG);
	doDirSharing = tree.get<bool>(ARG_DIRSHARING_LONG);
	doInfiniteIOLoop = tree.get<bool>(ARG_INFINITEIOLOOP_LONG);
	doPreallocFile = tree.get<bool>(ARG_PREALLOCFILE_LONG);
	doReadInline = tree.get<bool>(ARG_READINLINE_LONG);
	doReverseSeqOffsets = tree.get<bool>(ARG_REVERSESEQOFFSETS_LONG);
	doStatInline = tree.get<bool>(ARG_STATFILESINLINE_LONG);
	doTruncate = tree.get<bool>(ARG_TRUNCATE_LONG);
	doTruncToSize = tree.get<bool>(ARG_TRUNCTOSIZE_LONG);
	fadviseFlags = tree.get<unsigned>(ARG_FADVISE_LONG);
    fileOffset = tree.get<uint64_t>(ARG_FILEOFFSET_LONG);
	fileShareSize = tree.get<uint64_t>(ARG_FILESHARESIZE_LONG);
	fileSize = tree.get<uint64_t>(ARG_FILESIZE_LONG);
	flockType = tree.get<unsigned short>(ARG_FLOCK_LONG);
	gpuIDsStr = tree.get<std::string>(ARG_GPUIDS_LONG);
	ignore0USecErrors = tree.get<bool>(ARG_IGNORE0USECERR_LONG);
	ignoreDelErrors = tree.get<bool>(ARG_IGNOREDELERR_LONG);
	integrityCheckSalt = tree.get<uint64_t>(ARG_INTEGRITYCHECK_LONG);
	ioDepth = tree.get<size_t>(ARG_IODEPTH_LONG);
	limitReadBps = tree.get<uint64_t>(ARG_LIMITREAD_LONG);
	limitWriteBps = tree.get<uint64_t>(ARG_LIMITWRITE_LONG);
	madviseFlags = tree.get<unsigned>(ARG_MADVISE_LONG);
	noDirectIOCheck = tree.get<bool>(ARG_NODIRECTIOCHECK_LONG);
	numDirs = tree.get<size_t>(ARG_NUMDIRS_LONG);
	numFiles = tree.get<size_t>(ARG_NUMFILES_LONG);
	numRWMixReadThreads = tree.get<size_t>(ARG_RWMIXTHREADS_LONG);
	numThreads = tree.get<size_t>(ARG_NUMTHREADS_LONG);
	opsLogPath = tree.get<std::string>(ARG_OPSLOGPATH_LONG);
    rampSecs = tree.get<size_t>(ARG_RAMPSECS_LONG);
	randOffsetAlgo = tree.get<std::string>(ARG_RANDSEEKALGO_LONG);
	randomAmount = tree.get<uint64_t>(ARG_RANDOMAMOUNT_LONG);
	runCreateDirsPhase = tree.get<bool>(ARG_CREATEDIRS_LONG);
	runCreateFilesPhase = tree.get<bool>(ARG_CREATEFILES_LONG);
	runDeleteDirsPhase = tree.get<bool>(ARG_DELETEDIRS_LONG);
	runDeleteFilesPhase = tree.get<bool>(ARG_DELETEFILES_LONG);
	runDropCachesPhase = tree.get<bool>(ARG_DROPCACHESPHASE_LONG);
	runReadPhase = tree.get<bool>(ARG_READ_LONG);
	runStatFilesPhase = tree.get<bool>(ARG_STATFILES_LONG);
	runSyncPhase = tree.get<bool>(ARG_SYNCPHASE_LONG);
    rwMixReadPercent = tree.get<unsigned>(ARG_RWMIXPERCENT_LONG);
    rwMixThreadsReadPercent = tree.get<unsigned>(ARG_RWMIXTHREADSPCT_LONG);
    showThroughputBase10 = tree.get<bool>(ARG_THROUGHPUTBASE10_LONG);
    spdkConfJSON = tree.get<std::string>(ARG_SPDKCONFJSON_LONG);
	treeRoundUpSize = tree.get<uint64_t>(ARG_TREEROUNDUP_LONG);
	useGpuFileApi = tree.get<bool>(ARG_CUFILE_LONG);
	useGpuFileDriverOpen = tree.get<bool>(ARG_CUFILEDRIVEROPEN_LONG);
	useGpuHostBufReg = tree.get<bool>(ARG_CUHOSTBUFREG_LONG);
	useCustomTreeRandomize = tree.get<bool>(ARG_TREERANDOMIZE_LONG);
    useCustomTreeRoundRobin = tree.get<bool>(ARG_TREEROUNDROBIN_LONG);
	useDirectIO = tree.get<bool>(ARG_DIRECTIO_LONG);
	useGpuFileBufReg = tree.get<bool>(ARG_GDSBUFREG_LONG);
	useHDFS = tree.get<bool>(ARG_HDFS_LONG);
    useIoUring = tree.get<bool>(ARG_IOURING_LONG);
	useMmap = tree.get<bool>(ARG_MMAP_LONG);
	useNoFDSharing = tree.get<bool>(ARG_NOFDSHARING_LONG);
	useOpsLogLocking = tree.get<bool>(ARG_OPSLOGLOCKING_LONG);
	useRandomUnaligned = tree.get<bool>(ARG_NORANDOMALIGN_LONG);
	useRandomOffsets = tree.get<bool>(ARG_RANDOMOFFSETS_LONG);
	useStridedAccess = tree.get<bool>(ARG_STRIDEDACCESS_LONG);

    s3Args.setFromPropertyTree(tree);
    netBenchArgs.setFromPropertyTree(tree);
    mpiIoArgs.setFromPropertyTree(tree);

    // plugins: only transferred if the master activated any (see getAsPropertyTreeForService() )
    pluginsStr = tree.get(ARG_PLUGINS_LONG, std::string() );
    parsePlugins();

    for(Plugin* plugin : PluginRegistry::getAll() )
    {
        plugin->defineDefaults();

        if(plugin->isActive() )
        {
            const bpt::ptree emptyTree;
            plugin->setFromPropertyTree(
                tree.get_child(std::string("plugin.") + plugin->getName(), emptyTree) );
        }
    }

    // apply received block size mix...

    applyBlockSizeStr();

	// dynamically calculated values for service hosts...

	rankOffset = tree.get<size_t>(ARG_RANKOFFSET_LONG);

	numDataSetThreads = tree.get<size_t>(ARG_NUMDATASETTHREADS_LONG);

	// prepend upload dir to tree file
	treeFilePath = tree.get<std::string>(ARG_TREEFILE_LONG);
	if(!treeFilePath.empty() )
	{
		char* filenameDup = strdup(treeFilePath.c_str() );
		if(!filenameDup)
			throw ProgException("Failed to alloc mem for filename dup: " + treeFilePath);

		// note: basename() ensures that there is no "../" or subdirs in the given filename
		std::string filename = basename(filenameDup);

		free(filenameDup);

		treeFilePath = SERVICE_UPLOAD_BASEPATH(servicePort) + "/" + filename;

		loadCustomTreeFile();
	}

	s3Args.parseEndpoints(*this);

	// rebuild benchPathsVec/benchPathFDsVec and check if bench dirs are accessible
	parseAndCheckPaths();

	checkPathDependentArgs();

	// apply GPU IDs override if given
	if(!gpuIDsStr.empty() && !gpuIDsServiceOverride.empty() )
		gpuIDsStr = gpuIDsServiceOverride;

	parseGPUIDs();
}

/**
 * Gets the arguments that are relevant for a new benchmark in service mode.
 *
 * @workerRank to calc rankOffset for host (unless user requested all to work on same dataset)
 */
void ProgArgs::getAsPropertyTreeForService(bpt::ptree& outTree, size_t serviceRank) const
{
	// note: alphabetical order by ARG_... name

	outTree.put(ARG_BLOCK_LONG, blockSizeMix.toString() );
	outTree.put(ARG_BLOCKVARIANCE_LONG, blockVariancePercent);
	outTree.put(ARG_BLOCKVARIANCEALGO_LONG, blockVarianceAlgo);
	outTree.put(ARG_BENCHLABEL_LONG, benchLabel);
    outTree.put(ARG_BENCHMODE_LONG, benchMode);
	outTree.put(ARG_BENCHPATHS_LONG, benchPathStr);
	outTree.put(ARG_CREATEDIRS_LONG, runCreateDirsPhase);
	outTree.put(ARG_CREATEFILES_LONG, runCreateFilesPhase);
	outTree.put(ARG_CUFILE_LONG, useGpuFileApi);
	outTree.put(ARG_CUFILEDRIVEROPEN_LONG, useGpuFileDriverOpen);
	outTree.put(ARG_CUHOSTBUFREG_LONG, useGpuHostBufReg);
	outTree.put(ARG_DELETEDIRS_LONG, runDeleteDirsPhase);
	outTree.put(ARG_DELETEFILES_LONG, runDeleteFilesPhase);
	outTree.put(ARG_DIRSHARING_LONG, doDirSharing);
	outTree.put(ARG_DIRECTIO_LONG, useDirectIO);
	outTree.put(ARG_DROPCACHESPHASE_LONG, runDropCachesPhase);
	outTree.put(ARG_FADVISE_LONG, fadviseFlags);
    outTree.put(ARG_FILEOFFSET_LONG, fileOffset);
	outTree.put(ARG_FILESHARESIZE_LONG, fileShareSize);
	outTree.put(ARG_FILESIZE_LONG, fileSize);
	outTree.put(ARG_FLOCK_LONG, flockType);
	outTree.put(ARG_GDSBUFREG_LONG, useGpuFileBufReg);
	outTree.put(ARG_HDFS_LONG, useHDFS);
	outTree.put(ARG_IGNORE0USECERR_LONG, ignore0USecErrors);
	outTree.put(ARG_IGNOREDELERR_LONG, ignoreDelErrors);
	outTree.put(ARG_INFINITEIOLOOP_LONG, doInfiniteIOLoop);
	outTree.put(ARG_INTEGRITYCHECK_LONG, integrityCheckSalt);
	outTree.put(ARG_IODEPTH_LONG, ioDepth);
    outTree.put(ARG_IOURING_LONG, useIoUring);
	outTree.put(ARG_LIMITREAD_LONG, limitReadBps);
	outTree.put(ARG_LIMITWRITE_LONG, limitWriteBps);
	outTree.put(ARG_MADVISE_LONG, madviseFlags);
	outTree.put(ARG_MMAP_LONG, useMmap);
	outTree.put(ARG_NUMDATASETTHREADS_LONG, numDataSetThreads);
	outTree.put(ARG_NUMDIRS_LONG, numDirs);
	outTree.put(ARG_NUMFILES_LONG, numFiles);
	outTree.put(ARG_NUMTHREADS_LONG, numThreads);
	outTree.put(ARG_NOFDSHARING_LONG, useNoFDSharing);
	outTree.put(ARG_NODIRECTIOCHECK_LONG, noDirectIOCheck);
	outTree.put(ARG_OPSLOGLOCKING_LONG, useOpsLogLocking);
	outTree.put(ARG_OPSLOGPATH_LONG, opsLogPath);
	outTree.put(ARG_PREALLOCFILE_LONG, doPreallocFile);
    outTree.put(ARG_RAMPSECS_LONG, rampSecs);
	outTree.put(ARG_NORANDOMALIGN_LONG, useRandomUnaligned);
	outTree.put(ARG_RANDOMAMOUNT_LONG, randomAmount);
	outTree.put(ARG_RANDOMOFFSETS_LONG, useRandomOffsets);
	outTree.put(ARG_RANDSEEKALGO_LONG, randOffsetAlgo);
	outTree.put(ARG_READ_LONG, runReadPhase);
	outTree.put(ARG_READINLINE_LONG, doReadInline);
	outTree.put(ARG_REVERSESEQOFFSETS_LONG, doReverseSeqOffsets);
	outTree.put(ARG_RWMIXPERCENT_LONG, rwMixReadPercent);
	outTree.put(ARG_RWMIXTHREADS_LONG, numRWMixReadThreads);
	outTree.put(ARG_RWMIXTHREADSPCT_LONG, rwMixThreadsReadPercent);
	outTree.put(ARG_SPDKCONFJSON_LONG, spdkConfJSON);
    outTree.put(ARG_STATFILES_LONG, runStatFilesPhase);
    outTree.put(ARG_STATFILESINLINE_LONG, doStatInline);
    outTree.put(ARG_STRIDEDACCESS_LONG, useStridedAccess);
    outTree.put(ARG_SYNCPHASE_LONG, runSyncPhase);
    outTree.put(ARG_THROUGHPUTBASE10_LONG, showThroughputBase10);
	outTree.put(ARG_TRUNCATE_LONG, doTruncate);
	outTree.put(ARG_TRUNCTOSIZE_LONG, doTruncToSize);
	outTree.put(ARG_TREERANDOMIZE_LONG, useCustomTreeRandomize);
    outTree.put(ARG_TREEROUNDROBIN_LONG, useCustomTreeRoundRobin);
	outTree.put(ARG_TREEROUNDUP_LONG, treeRoundUpSize);
	outTree.put(ARG_VERIFYDIRECT_LONG, doDirectVerify);

    s3Args.getAsPropertyTree(outTree);
    netBenchArgs.getAsPropertyTree(*this, outTree, serviceRank);
    mpiIoArgs.getAsPropertyTree(outTree);

    if(!pluginsVec.empty() )
    {
        outTree.put(ARG_PLUGINS_LONG, pluginsStr);

        for(Plugin* plugin : PluginRegistry::getAll() )
        {
            if(!plugin->isActive() )
                continue;

            bpt::ptree pluginTree;
            plugin->getAsPropertyTree(pluginTree);
            outTree.put_child(std::string("plugin.") + plugin->getName(), pluginTree);
        }
    }


	// dynamically calculated values for service hosts...

	size_t remoteRankOffset = getIsServicePathShared() ?
		rankOffset + (serviceRank * numThreads) : rankOffset;

	outTree.put(ARG_RANKOFFSET_LONG, remoteRankOffset);

	outTree.put(ARG_TREEFILE_LONG, treeFilePath.empty() ? "" : SERVICE_UPLOAD_TREEFILE);

	if(!assignGPUPerService || gpuIDsVec.empty() )
		outTree.put(ARG_GPUIDS_LONG, gpuIDsStr);
	else
	{ // assign one GPU per service instance
		size_t gpuIndex = serviceRank % gpuIDsVec.size();
		outTree.put(ARG_GPUIDS_LONG, std::to_string(gpuIDsVec[gpuIndex] ) );
	}

}

/**
 * Get configuration as vector of strings, so that it can be used e.g. for CSV output.
 */
void ProgArgs::getAsStringVec(StringVec& outLabelsVec, StringVec& outValuesVec) const
{
	outLabelsVec.push_back("label");
	outValuesVec.push_back(benchLabelNoCommas);

	outLabelsVec.push_back("path type");
	outValuesVec.push_back(TranslatorTk::benchPathTypeToStr(benchPathType, this) );

	outLabelsVec.push_back("paths");
	outValuesVec.push_back(std::to_string(benchPathsVec.size() ) );

	outLabelsVec.push_back("hosts");
	outValuesVec.push_back(std::to_string(hostsVec.empty() ? 1 : hostsVec.size() ) );

	outLabelsVec.push_back("threads");
	outValuesVec.push_back(std::to_string(numThreads) );

	outLabelsVec.push_back("dirs");
	outValuesVec.push_back( (benchPathType != BenchPathType_DIR) ? "" : std::to_string(numDirs) );

	outLabelsVec.push_back("files");
	outValuesVec.push_back( (benchPathType != BenchPathType_DIR) ? "" : std::to_string(numFiles) );

	outLabelsVec.push_back("file size");
	outValuesVec.push_back(std::to_string(fileSize) );

	outLabelsVec.push_back("block size");
	outValuesVec.push_back(std::to_string(blockSize) );

	outLabelsVec.push_back("direct IO");
	outValuesVec.push_back(std::to_string(useDirectIO) );

	outLabelsVec.push_back("random");
	outValuesVec.push_back(std::to_string(useRandomOffsets) );

	outLabelsVec.push_back("random aligned");
	outValuesVec.push_back(!useRandomOffsets ? "" : std::to_string(!useRandomUnaligned) );

	outLabelsVec.push_back("IO depth");
	outValuesVec.push_back(std::to_string(ioDepth) );

	outLabelsVec.push_back("shared paths");
	outValuesVec.push_back(hostsVec.empty() ? "" : std::to_string(getIsServicePathShared() ) );

	outLabelsVec.push_back("truncate");
	outValuesVec.push_back( (benchPathType == BenchPathType_BLOCKDEV) ?
		"" : std::to_string(doTruncate) );
}

/**
 * Reset benchmark path, close associated file descriptors (incl. GPU-direct file API driver) and free/reset
 * any other resources that are associated with the previous benchmark phase. Intended to be used
 * in service mode to not waste/block resources while idle, but also for local standalone mode e.g.
 * to cleanup singleton S3 client before global S3 uninit.
 */
void ProgArgs::resetBenchPath()
{
    LOGGER(Log_DEBUG, "Resetting bench path..." << std::endl);

    journalStore.closeAll();

#ifdef SPDK_SUPPORT
    spdkClientSingleton.reset(); // release connection from prepareSpdk()
#endif // SPDK_SUPPORT

    s3Args.reset();

	// cleanup any old memory mappings
    for(char*& mmapPtr : mmapVec)
	{
		if(mmapPtr == MAP_FAILED)
			continue;

        int unmapRes = munmap(mmapPtr, getFileEndOffset() );

		if(unmapRes == -1)
			ERRLOGGER(Log_NORMAL, "File memory unmap failed. "
				"SysErr: " << strerror(errno) << std::endl);

		mmapPtr = (char*)MAP_FAILED;
	}

	mmapVec.resize(0);

	// dereg prev registered handles. (GpuFileHandleData can handle the case of entries not reg'ed.)
	for(GpuFileHandleData& gpuFileHandleData : gpuFileHandleDataVec)
			gpuFileHandleData.deregisterHandle();

	gpuFileHandleDataVec.resize(0); // reset before reuse in service mode
	gpuIDsVec.resize(0); // reset before reuse in service mode
	gpuIDsStr = ""; // reset before reuse in service mode

    // close open file descriptors
    for(int fd : benchPathFDsVec)
        close(fd);

    benchPathFDsVec.resize(0); // reset before reuse in service mode
    benchPathSpdkNsIdsVec.resize(0); // reset before reuse in service mode

	benchPathsVec.resize(0); // reset before reuse in service mode
	benchPathStr = "";

	// reset custom tree mode path stores
	customTree.dirs.clear();
	customTree.filesNonShared.clear();
	customTree.filesShared.clear();

    netBenchArgs.reset();

    LocalWorker::resetSingletons();

    if(isGpuFileDriverOpen)
        GpuFileTk::driverClose();

    isGpuFileDriverOpen = false;
}

/**
 * Get info (path type, auto-detected file size etc.) about benchmark paths. Used for reply to
 * master as result or preparation phase.
 *
 * @outTree path info for given paths.
 */
void ProgArgs::getBenchPathInfoTree(bpt::ptree& outTree)
{
	outTree.put(ARG_BENCHPATHS_LONG, benchPathStr);
	outTree.put(XFER_PREP_BENCHPATHTYPE, benchPathType);
	outTree.put(XFER_PREP_NUMBENCHPATHS, benchPathsVec.size() );
	outTree.put(ARG_FILESIZE_LONG, fileSize);
	outTree.put(ARG_BLOCK_LONG, blockSize);
	outTree.put(ARG_RANDOMAMOUNT_LONG, randomAmount);
}

/**
 * Check whether info from services is consistent among services and consistent with what master
 * sent for preparation, so intended to be called only in master mode after BenchPathInfo has been
 * received from services.
 *
 * @benchPathInfos BenchPathInfo of service hosts; element order must match getHostsVec().
 * @throw ProgException on error, e.g. inconsitency between different services.
 */
void ProgArgs::checkServiceBenchPathInfos(BenchPathInfoVec& benchPathInfos)
{
	// sanity check
	if(benchPathInfos.size() != hostsVec.size() )
		throw ProgException("Unexpected different number of elements for services and provided "
			"bench path infos");

	BenchPathInfo& firstInfo = benchPathInfos[0];

	// compare 1st info in provided list to our current info...

	if(firstInfo.numBenchPaths != benchPathsVec.size() )
		throw ProgException(
			"Service instance benchmark paths count does not match master paths count. "
			"Service: " + hostsVec[0] + "; "
			"Master paths: " + std::to_string(benchPathsVec.size() ) + " "
				"(" + benchPathStr + "); "
			"Service paths: " + std::to_string(firstInfo.numBenchPaths) + " "
				"(" + firstInfo.benchPathStr + ")");

	if(firstInfo.fileSize != fileSize)
		LOGGER(Log_NORMAL, "NOTE: Service instance adapted file size. "
			"New file size: " << firstInfo.fileSize << "; " <<
			"Service: " << hostsVec[0] << std::endl);

	if(firstInfo.blockSize != blockSize)
		LOGGER(Log_NORMAL, "NOTE: Service instance adapted block size. "
			"New block size: " << firstInfo.blockSize << "; " <<
			"Service: " << hostsVec[0] << std::endl);

	if(useRandomOffsets && (firstInfo.randomAmount != randomAmount) )
		LOGGER(Log_NORMAL, "NOTE: Service instance adapted random data amount. "
			"New random amount: " << firstInfo.randomAmount << "; " <<
			"Service: " << hostsVec[0] << std::endl);

	// apply settings provided by 1st info in list

	benchPathType = firstInfo.benchPathType;
	fileSize = firstInfo.fileSize;
	randomAmount = firstInfo.randomAmount;
	blockSize = firstInfo.blockSize;

	// compare all other bench path infos to 1st info in list
	for(size_t i=1; i < benchPathInfos.size(); i++)
	{
		BenchPathInfo& otherInfo = benchPathInfos[i];

		if(firstInfo.benchPathType != otherInfo.benchPathType)
			throw ProgException(
				"Conflicting benchmark path types on different service instances. "
				"Service_A: " + hostsVec[0] + "; "
				"Service_B: " + hostsVec[i] + "; "
				"Service_A paths: " + firstInfo.benchPathStr + "; "
				"Service_B paths: " + otherInfo.benchPathStr);

		if(firstInfo.numBenchPaths != otherInfo.numBenchPaths)
			throw ProgException(
				"Conflicting number of benchmark paths on different service instances. "
				"Service_A: " + hostsVec[0] + "; "
				"Service_B: " + hostsVec[i] + "; "
				"Service_A paths: " + std::to_string(firstInfo.numBenchPaths) + "; "
				"Service_B paths: " + std::to_string(otherInfo.numBenchPaths) );

		if(firstInfo.fileSize != otherInfo.fileSize)
			throw ProgException(
				"Conflicting file size on different service instances. "
				"Service_A: " + hostsVec[0] + "; "
				"Service_B: " + hostsVec[i] + "; "
				"Service_A file size: " + std::to_string(firstInfo.fileSize) + "; "
				"Service_B file size: " + std::to_string(otherInfo.fileSize) );

		if(firstInfo.blockSize != otherInfo.blockSize)
			throw ProgException(
				"Conflicting block sizes on different service instances. "
				"Service_A: " + hostsVec[0] + "; "
				"Service_B: " + hostsVec[i] + "; "
				"Service_A block size: " + std::to_string(firstInfo.blockSize) + "; "
				"Service_B block size: " + std::to_string(otherInfo.blockSize) );

		if(useRandomOffsets && (firstInfo.randomAmount != otherInfo.randomAmount) )
			throw ProgException(
				"Conflicting random amount on different service instances. "
				"Service_A: " + hostsVec[0] + "; "
				"Service_B: " + hostsVec[i] + "; "
				"Service_A random amount: " + std::to_string(firstInfo.randomAmount) + "; "
				"Service_B random amount: " + std::to_string(otherInfo.randomAmount) );
	}
}

/**
 * Check an existing non-empty CSV file for compatibility. This means we count the number of commas
 * in the header line to see if it matches the current number of commas. This way, we can avoid
 * adding to a CSV file that was written with a different version and thus uses a different number
 * of columns.
 *
 * @throw ProgException on incompatibility
 */
void ProgArgs::checkCSVFileCompatibility()
{
	if(resFilePathCSV.empty() )
		return; // nothing to do

	if(FileTk::checkFileEmpty(resFilePathCSV) )
		return; // no csv file yet or file is empty, so nothing to do

	std::string lineStr;

	std::ifstream fileStream(resFilePathCSV.c_str() );
	if(!fileStream)
		throw ProgException("Opening csv file for compatibility check failed: " + resFilePathCSV);

	// read first line
	std::getline(fileStream, lineStr);

	int numCommas = std::count(lineStr.begin(), lineStr.end(), ',');

	if(numCommas != CSVFILE_EXPECTED_COMMAS)
		throw ProgException("CSV output file exists. Trying to append, but column compatibility "
			"check failed. "
			"Was this file generated by a different " EXE_NAME " version? "
			"Found commas: " + std::to_string(numCommas) + "; "
			"Expected commas: " + std::to_string(CSVFILE_EXPECTED_COMMAS) + "; "
			"File: " + resFilePathCSV);
}

/**
 * Rotate hosts vector by user-defined number.
 *
 * This is a no-op if user did not specify rotation or if netbench mode is used.
 *
 * This is not thread-safe because it's intended to be called between test phases and with a
 * correponsing restart of workers.
 */
void ProgArgs::rotateHosts()
{
	if( (hostsVec.size() < 2) || netBenchArgs.getUseNetBench() )
		return;

	for(unsigned i = 0; i < rotateHostsNum; i++)
		std::rotate(hostsVec.begin(), hostsVec.begin() + 1, hostsVec.end() );
}
