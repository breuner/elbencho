// SPDX-FileCopyrightText: 2020-2026 Sven Breuner and elbencho contributors
// SPDX-License-Identifier: GPL-3.0-only

#ifndef PROGARGS_H_
#define PROGARGS_H_

#include <boost/program_options.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <time.h>

#include "Common.h"
#include "toolkits/gpu/GpuFileHandleData.h"
#include "Logger.h"
#include "modes/mpiio/MpiIoProgArgs.h"
#include "modes/netbench/NetBenchProgArgs.h"
#include "modes/s3/S3ProgArgs.h"
#include "PathStore.h"
#include "toolkits/BlockSizeMix.h"
#include "toolkits/JournalStore.h"
#include "toolkits/SystemTk.h" // IWYU pragma: keep (false clangd unused include warning)

#ifdef SPDK_SUPPORT
#include "toolkits/spdk/SpdkNvmeClient.h"
#endif // SPDK_SUPPORT


namespace bpo = boost::program_options;
namespace bpt = boost::property_tree;

/* command line args and config file options (sorted alphabetically by "ARG_..." column).
    note: keep length of "_LONG" argument names without values within a max length of 16 chars
        and "_LONG" argument names with values to a max of 12 chars, as the description column
        in the help output otherwise gets too small. */
#define ARG_ALTHTTPSERVER_LONG           "althttpsvc"
#define ARG_THROUGHPUTBASE10_LONG        "base10"
#define ARG_BENCHLABEL_LONG              "label"
#define ARG_BENCHMODE_LONG               "benchmode" // internal (not directly set by user)
#define ARG_BENCHPATHS_LONG              "path"
#define ARG_BLOCK_LONG                   "block"
#define ARG_BLOCK_SHORT                  "b"
#define ARG_BLOCKVARIANCE_LONG           "blockvarpct"
#define ARG_BLOCKVARIANCEALGO_LONG       "blockvaralgo"
#define ARG_BRIEFLIVESTATS_LONG          "live1"
#define ARG_CONFIGFILE_LONG              "configfile"
#define ARG_CONFIGFILE_SHORT             "c"
#define ARG_CPUCORES_LONG                "cores"
#define ARG_CPUUTIL_LONG                 "cpu"
#define ARG_CREATEDIRS_LONG              "mkdirs"
#define ARG_CREATEDIRS_SHORT             "d"
#define ARG_CREATEFILES_LONG             "write"
#define ARG_CREATEFILES_SHORT            "w"
#define ARG_CSVFILE_LONG                 "csvfile"
#define ARG_CSVLIVEFILE_LONG             "livecsv"
#define ARG_CSVLIVEEXTENDED_LONG         "livecsvex"
#define ARG_CUFILE_LONG                  "cufile" // alias in CUDA builds & service transfer key
#define ARG_CUFILEDRIVEROPEN_LONG        "cufiledriveropen" // (see ARG_CUFILE_LONG)
#define ARG_CUHOSTBUFREG_LONG            "cuhostbufreg" // (see ARG_CUFILE_LONG)
#define ARG_DELETEDIRS_LONG              "deldirs"
#define ARG_DELETEDIRS_SHORT             "D"
#define ARG_DELETEFILES_LONG             "delfiles"
#define ARG_DELETEFILES_SHORT            "F"
#define ARG_DIRECTIO_LONG                "direct"
#define ARG_DIRSHARING_LONG              "dirsharing"
#define ARG_DIRSTATS_LONG                "dirstats"
#define ARG_DROPCACHESPHASE_LONG         "dropcache"
#define ARG_DRYRUN_LONG                  "dryrun"
#define ARG_FADVISE_LONG                 "fadv"
#define ARG_FILEOFFSET_LONG              "offset"
#define ARG_FILESHARESIZE_LONG           "sharesize"
#define ARG_FILESIZE_LONG                "size"
#define ARG_FILESIZE_SHORT               "s"
#define ARG_FLOCK_LONG                   "flock"
#define ARG_FOREGROUNDSERVICE_LONG       "foreground"
#define ARG_GDSBUFREG_LONG               "gdsbufreg" // (see ARG_CUFILE_LONG)
#define ARG_GPUDIRECT_LONG               "gpudirect"
#define ARG_GPUDIRECTSSTORAGE_LONG       "gds" // alias in CUDA builds
#define ARG_GPUFILE_LONG                 "gpufile"
#define ARG_GPUFILEBUFREG_LONG           "gpufilebufreg"
#define ARG_GPUFILEDRIVEROPEN_LONG       "gpufiledriveropen"
#define ARG_GPUHOSTBUFREG_LONG           "gpuhostbufreg"
#define ARG_GPUIDS_LONG                  "gpuids"
#define ARG_GPUPERSERVICE_LONG           "gpuperservice"
#define ARG_GRAPH_LONG                   "graph"
#define ARG_GRAPHHEIGHT_LONG             "graphheight"
#define ARG_HDFS_LONG                    "hdfs"
#define ARG_HELP_LONG                    "help"
#define ARG_HELP_SHORT                   "h"
#define ARG_HELPALLOPTIONS_LONG          "help-all"
#define ARG_HELPBLOCKDEV_LONG            "help-bdev" // for backwards compat (new: help-large)
#define ARG_HELPDISTRIBUTED_LONG         "help-dist"
#define ARG_HELPLARGE_LONG               "help-large"
#define ARG_HELPMPI_LONG                 "help-mpi"
#define ARG_HELPMULTIFILE_LONG           "help-multi"
#define ARG_HELPNETBENCH_LONG            "help-netbench"
#define ARG_HELPS3_LONG                  "help-s3"
#define ARG_HOSTS_LONG                   "hosts"
#define ARG_HOSTSFILE_LONG               "hostsfile"
#define ARG_IGNORE0USECERR_LONG          "no0usecerr"
#define ARG_IGNOREDELERR_LONG            "nodelerr"
#define ARG_INFINITEIOLOOP_LONG          "infloop"
#define ARG_INTEGRITYCHECK_LONG          "verify"
#define ARG_INTERRUPT_LONG               "interrupt"
#define ARG_IODEPTH_LONG                 "iodepth"
#define ARG_IOURING_LONG                 "iouring"
#define ARG_ITERATIONS_LONG              "iterations"
#define ARG_ITERATIONS_SHORT             "i"
#define ARG_JOURNALBLOCK_LONG            "journalblock"
#define ARG_JOURNALDIR_LONG              "journaldir"
#define ARG_JOURNALSYNC_LONG             "journalsync"
#define ARG_JSONFILE_LONG                "jsonfile"
#define ARG_JSONLIVEEXTENDED_LONG        "livejsonex"
#define ARG_JSONLIVEFILE_LONG            "livejson"
#define ARG_LATENCY_LONG                 "lat"
#define ARG_LATENCYHISTOGRAM_LONG        "lathisto"
#define ARG_LATENCYHISTOGRAMGROUPED_LONG "lathistogrpd"
#define ARG_LATENCYPERCENT9S_LONG        "latpercent9s"
#define ARG_LATENCYPERCENTILES_LONG      "latpercent"
#define ARG_LIMITREAD_LONG               "limitread"
#define ARG_LIMITWRITE_LONG              "limitwrite"
#define ARG_LIVEINTERVAL_LONG            "liveint"
#define ARG_LIVESTATSNEWLINE_LONG        "live1n"
#define ARG_LOGLEVEL_LONG                "log"
#define ARG_MADVISE_LONG                 "madv"
#define ARG_MMAP_LONG                    "mmap"
#define ARG_NOCSVLABELS_LONG             "nocsvlabels"
#define ARG_NODETACH_LONG                "nodetach"
#define ARG_NODIRECTIOCHECK_LONG         "nodiocheck"
#define ARG_NOFDSHARING_LONG             "nofdsharing"
#define ARG_NOLIVESTATS_LONG             "nolive"
#define ARG_NOPATHEXPANSION_LONG         "nopathexp"
#define ARG_NORANDOMALIGN_LONG           "norandalign"
#define ARG_NOSVCPATHSHARE_LONG          "nosvcshare"
#define ARG_NUMAZONES_LONG               "zones"
#define ARG_NUMDATASETTHREADS_LONG       "datasetthreads" // internal (not set by user)
#define ARG_NUMDIRS_LONG                 "dirs"
#define ARG_NUMDIRS_SHORT                "n"
#define ARG_NUMFILES_LONG                "files"
#define ARG_NUMFILES_SHORT               "N"
#define ARG_NUMHOSTS_LONG                "numhosts"
#define ARG_NUMTHREADS_LONG              "threads"
#define ARG_NUMTHREADS_SHORT             "t"
#define ARG_OPSLOGLOCKING_LONG           "opsloglock"
#define ARG_OPSLOGPATH_LONG              "opslog"
#define ARG_PHASEDELAYTIME_LONG          "phasedelay"
#define ARG_PLUGINS_LONG                 "plugins"
#define ARG_PREALLOCFILE_LONG            "preallocfile"
#define ARG_QUIT_LONG                    "quit"
#define ARG_RAMPSECS_LONG                "ramp"
#define ARG_RANDOMAMOUNT_LONG            "randamount"
#define ARG_RANDOMOFFSETS_LONG           "rand"
#define ARG_RANDSEEKALGO_LONG            "randalgo"
#define ARG_RANKOFFSET_LONG              "rankoffset"
#define ARG_READ_LONG                    "read"
#define ARG_READ_SHORT                   "r"
#define ARG_READINLINE_LONG              "readinline"
#define ARG_RESULTSFILE_LONG             "resfile"
#define ARG_REVERSESEQOFFSETS_LONG       "backward"
#define ARG_ROTATEHOSTS_LONG             "rotatehosts"
#define ARG_RUNASSERVICE_LONG            "service"
#define ARG_RWMIXPERCENT_LONG            "rwmixpct"
#define ARG_RWMIXTHREADS_LONG            "rwmixthr"
#define ARG_RWMIXTHREADSPCT_LONG         "rwmixthrpct"
#define ARG_SERVICEPORT_LONG             "port"
#define ARG_SHOWALLELAPSED_LONG          "allelapsed"
#define ARG_SHOWSVCELAPSED_LONG          "svcelapsed"
#define ARG_SHOWSVCMINMAX_LONG           "svcminmax"
#define ARG_SPDKCONFFILE_LONG            "spdkconffile"
#define ARG_SPDKCONFJSON_LONG            "spdkconf"
#define ARG_STARTTIME_LONG               "start"
#define ARG_STATFILES_LONG               "stat"
#define ARG_STATFILESINLINE_LONG         "statinline"
#define ARG_STRIDEDACCESS_LONG           "strided"
#define ARG_SVCPASSWORDFILE_LONG         "svcpwfile"
#define ARG_SVCSHOWPING_LONG             "svcping"
#define ARG_SVCSTATS_LONG                "svcstats"
#define ARG_SVCUPDATEINTERVAL_LONG       "svcupint"
#define ARG_SVCREADYWAITSECS_LONG        "svcwait"
#define ARG_SYNCPHASE_LONG               "sync"
#define ARG_TIMELIMITSECS_LONG           "timelimit"
#define ARG_TREEFILE_LONG                "treefile"
#define ARG_TREERANDOMIZE_LONG           "treerand"
#define ARG_TREEROUNDROBIN_LONG          "treeroundrob"
#define ARG_TREEROUNDUP_LONG             "treeroundup"
#define ARG_TREESCAN_LONG                "treescan"
#define ARG_TRUNCATE_LONG                "trunc"
#define ARG_TRUNCTOSIZE_LONG             "trunctosize"
#define ARG_VERIFYDIRECT_LONG            "verifydirect"
#define ARG_VERSION_LONG                 "version"


#define ARGDEFAULT_SERVICEPORT              1611
#define ARGDEFAULT_SERVICEPORT_STR          STRINGIZE(ARGDEFAULT_SERVICEPORT)

#define FILESHAREBLOCKFACTOR                32 // custom tree: blockSize factor as of which to share
#define FILESHAREBLOCKFACTOR_STR            STRINGIZE(FILESHAREBLOCKFACTOR)


#define SERVICE_UPLOAD_BASEPATH(servicePort)    (ELBENCHO_VAR_TMP + "/" + EXE_NAME "_" + \
                                                SystemTk::getUsername() + "_" + \
                                                "p" + std::to_string(servicePort) )
#define SERVICE_UPLOAD_TREEFILE                 "treefile.txt"
#define S3_IMPLICIT_TREEFILE_PATH               (ELBENCHO_VAR_TMP + "/" + EXE_NAME "_" + \
                                                SystemTk::getUsername() + "_" + \
                                                "treefile_implicit.txt")
#define SERVICE_UPLOAD_MPUSHARINGFILE           "mpufile.txt"
#define S3_IMPLICIT_MPUSHAING_PATH              (ELBENCHO_VAR_TMP + "/" + EXE_NAME "_" + \
                                                SystemTk::getUsername() + "_" + \
                                                "mpufile_implicit.txt")


// values for "--svcstats" (per-service statistics)
#define SVCSTATSLIST_DELIMITERS             ", \n\r" // delimiters for svcstats args string
#define ARG_SVCSTATS_ALL_NAME               "all"
#define ARG_SVCSTATS_ELAPSED_NAME           "elapsed"
#define ARG_SVCSTATS_LAT_NAME               "lat"
#define ARG_SVCSTATS_LATHISTO_NAME          "lathisto"
#define ARG_SVCSTATS_MINMAX_NAME            "minmax"
#define ARG_SVCSTATS_PERCENT_NAME           "percent"
#define ARG_SVCSTATS_PING_NAME              "ping"

// flags for fadvise
#define FADVISELIST_DELIMITERS              ", \n\r" // delimiters for fadvise args string

#define ARG_FADVISE_FLAG_SEQ                1
#define ARG_FADVISE_FLAG_SEQ_NAME           "seq"
#define ARG_FADVISE_FLAG_RAND               2
#define ARG_FADVISE_FLAG_RAND_NAME          "rand"
#define ARG_FADVISE_FLAG_WILLNEED           4
#define ARG_FADVISE_FLAG_WILLNEED_NAME      "willneed"
#define ARG_FADVISE_FLAG_DONTNEED           8
#define ARG_FADVISE_FLAG_DONTNEED_NAME      "dontneed"
#define ARG_FADVISE_FLAG_NOREUSE            16
#define ARG_FADVISE_FLAG_NOREUSE_NAME       "noreuse"

// flags for madvise
#define MADVISELIST_DELIMITERS              ", \n\r" // delimiters for madvise args string

#define ARG_MADVISE_FLAG_SEQ                1
#define ARG_MADVISE_FLAG_SEQ_NAME           "seq"
#define ARG_MADVISE_FLAG_RAND               2
#define ARG_MADVISE_FLAG_RAND_NAME          "rand"
#define ARG_MADVISE_FLAG_WILLNEED           4
#define ARG_MADVISE_FLAG_WILLNEED_NAME      "willneed"
#define ARG_MADVISE_FLAG_DONTNEED           8
#define ARG_MADVISE_FLAG_DONTNEED_NAME      "dontneed"
#define ARG_MADVISE_FLAG_HUGEPAGE           16
#define ARG_MADVISE_FLAG_HUGEPAGE_NAME      "hugepage"
#define ARG_MADVISE_FLAG_NOHUGEPAGE         32
#define ARG_MADVISE_FLAG_NOHUGEPAGE_NAME    "nohugepage"

// values for file locking
#define ARG_FLOCK_NONE                      0
#define ARG_FLOCK_NONE_NAME                 ""
#define ARG_FLOCK_RANGE                     1
#define ARG_FLOCK_RANGE_NAME                "range" // lock only the specific range of each IO
#define ARG_FLOCK_FULL                      2
#define ARG_FLOCK_FULL_NAME                 "full" // lock entire file instead of only a range

#define RAND_PREFIX_MARK_CHAR               '%' // name prefix char to replace with random value
#define RAND_PREFIX_MARKS_SUBSTR            "%%%" // three times RAND_PREFIX_MARK_CHAR

#define ARG_LIVECSV_STDOUT                  "stdout" // special filename value to send to stdout

#define BENCHPATH_PREFIX_POSIX              "file://" // prefix for bench paths on posix-style fs
#define BENCHPATH_PREFIX_S3                 "s3://" // prefix for bench paths on s3


/**
 * Program arguments parser and central config store.
 */
class ProgArgs
{
    friend class MpiIoProgArgs;
    friend class NetBenchProgArgs;
    friend class S3ProgArgs;

    public:
        ProgArgs(int argc, char** argv);
        ~ProgArgs();
        void defineAllowedArgs();
        bool hasUserRequestedHelp();
        void printHelp();
        bool hasUserRequestedVersion();
        bool hasUserRequestedDryRun();
        void printVersionAndBuildInfo();
        void printDryRunInfo();
        void setFromPropertyTreeForService(bpt::ptree& tree);
        void getAsPropertyTreeForService(bpt::ptree& outTree, size_t serviceRank) const;
        void getAsStringVec(StringVec& outLabelsVec, StringVec& outValuesVec) const;
        void resetBenchPath();
        void rotateHosts();
        void getBenchPathInfoTree(bpt::ptree& outTree);
        void checkServiceBenchPathInfos(BenchPathInfoVec& benchPathInfos);


    private:
        bpo::options_description argsGenericDescription;
        bpo::options_description argsHiddenDescription;
        bpo::variables_map argsVariablesMap;

        int argc; // command line argument count (as in main(argc, argv) )
        char** argv; // command line arg vector (as in main(argc, argv) )

        CustomTree customTree; // file and dir paths for custom tree mode

        std::string progPath; // absolute path to program binary
        std::string benchPathStr; // benchmark path(s), separated by BENCHPATH_DELIMITER
        StringVec benchPathsVec; // benchPathStr split into individual paths
        StringVec benchPathsServiceOverrideVec; // set in service mode to override bench paths
        IntVec benchPathFDsVec; // file descriptors to individual bench paths
        IntVec benchPathSpdkNsIdsVec; // spdk numeric namespace IDs
        BenchPathType benchPathType; /* for local runs auto-detected based on benchPathStr;
                                        in master mode received from service hosts */

        bool isGpuFileDriverOpen{false}; // to ensure GpuFileTk::driverOpen/-Close is only called once
        GpuFileHandleDataVec gpuFileHandleDataVec; /* registered GPU-direct file handles in file/bdev mode;
                            vec will also be filled (with unreg'ed handles) if GPU-direct file API is not
                            selected to make things easier for localworkers */

#ifdef SPDK_SUPPORT
        std::unique_ptr<SpdkNvmeClient> spdkClientSingleton; /* to avoid two connection attempts
            for prepareSpdk here and another one for the first LocalWorker */
#endif // SPDK_SUPPORT

        int stdoutDupFD; // dup of stdout file descriptor if overridden e.g. due to csv to stdout

        S3ProgArgs s3Args; // s3 mode options (defined, checked & transferred by that class)
        NetBenchProgArgs netBenchArgs; // netbench options (see modes/netbench/)
        MpiIoProgArgs mpiIoArgs; // MPI-IO mode options (see modes/mpiio/)

        // config options in alphabetic order...

        bool assignGPUPerService; // assign GPUs from gpuIDsVec round robin per service
        std::string benchLabel; // user-defined label for benchmark run
        std::string benchLabelNoCommas; // implict based on benchLabel with commas removed for csv
        BenchMode benchMode; // current benchmark mode (posix, s3, hdfs, netbench)
        size_t blockSize; // max size in blockSizeMix; number of bytes for a single read()/write()
        std::string blockSizeOrigStr; /* original blockSize str from user with unit; optionally a
            weighted block size mix (e.g. "4k:3,64k:1" for 3 parts 4KiB and 1 part 64KiB (75%/25%);
            weights are optional and default to 1. */
        BlockSizeMix blockSizeMix; // parsed from blockSizeOrigStr; single entry if no mix given
        unsigned blockVariancePercent; // % of blocks that should differ between writes
        std::string blockVarianceAlgo; // rand algo for buffer fill variance
        std::string configFilePath; // Configuration input using a config file (empty for none)
        std::string cpuCoresStr; // comma-separated cpu cores that this process may run on
        IntVec cpuCoresVec; // list from cpuCoresStr broken down into individual elements
        bool disableLiveStats; // disable live stats
        bool disablePathBracketsExpansion; // true to disable square brackets expansion for paths
        bool doDirectVerify; // verify data integrity by reading immediately after write
        bool doDirSharing; // workers use same dirs in dir mode (instead of unique dir per worker)
        bool doInfiniteIOLoop; // let each thread loop on its phase work infinitely
        bool doPreallocFile; // prealloc file space on creation via posix_fallocate()
        bool doReadInline; // true to read immediately after creation while file still open
        bool doReverseSeqOffsets; // backwards sequential read/write
        bool doStatInline; // true to stat immediately after creation while file still open
        bool doTruncate; // truncate files to 0 size on open for writing
        bool doTruncToSize; // truncate files to size on creation via ftruncate()
        unsigned fadviseFlags; // flags for fadvise() (ARG_FADVISE_FLAG_x)
        std::string fadviseFlagsOrigStr; // flags for fadvise() (ARG_FADVISE_FLAG_x_NAME)
        uint64_t fileOffset; // min offset within files/objects/blockdevs for all read/write ops
        std::string fileOffsetOrigStr; // original fileOffset str from user with unit
        uint64_t fileShareSize; /* in custom tree mode, file size as of which to write/read shared.
                                    (default 0 means 32 times blockSize) */
        std::string fileShareSizeOrigStr; // original fileShareSize str from user with unit
        uint64_t fileSize; // size per file, relative to fileOffset
        std::string fileSizeOrigStr; // original fileSize str from user with unit
        unsigned short flockType; // internal type of file lock based on user string (ARG_FLOCK_x)
        std::string flockTypeOrigStr; // type of file lock on command line (ARG_FLOCK_x_NAME)
        std::string gpuIDsServiceOverride; // set in service mode to override gpu IDs
        std::string gpuIDsStr; // list of gpu IDs, separated by GPULIST_DELIMITERS
        IntVec gpuIDsVec; // gpuIDsStr broken down into individual GPU IDs
        std::string hostsFilePath; // path to file for service hosts
        StringVec hostsVec; // service hosts broken down into individual hostname[:port]
        std::string hostsStr; // list of service hosts, element format is hostname[:port]
        bool ignore0USecErrors; // ignore worker completion in less than 1 millisecond
        bool ignoreDelErrors; // ignore ENOENT errors on file/dir deletion
        size_t ioDepth; // depth of io queue per thread for libaio
        uint64_t integrityCheckSalt; // salt to add to data integrity checksum (0 disables check)
        bool interruptServices; // send interrupt msg to given hosts to stop current phase
        size_t iterations; // Number of iterations of the same benchmark
        uint64_t journalBlockSize; // min block size tracked by write journal (see journalDirStr)
        std::string journalBlockSizeOrigStr; // original journalBlockSize str from user with unit
        std::string journalDirStr; // dir for write journal bin+sidecar files ("" means disabled)
        bool journalSyncEnabled; // msync() journal updates for durability (see journalDirStr)
        JournalStore journalStore; // owns all per-target Journal instances for this run
        unsigned short logLevel; // filter level for log messages (higher will not be logged)
        uint64_t limitReadBps; // read limit per thread in bytes per sec
        std::string limitReadBpsOrigStr; // original limitReadBps str from user with unit
        uint64_t limitWriteBps; // write limit per thread in bytes per sec
        std::string limitWriteBpsOrigStr; // original limitWriteBps str from user with unit
        std::string liveCSVFilePath; // live stats file path for csv format (or empty for none)
        std::string liveJSONFilePath; // live stats file path for json format (or empty for none)
        size_t liveStatsSleepMS; // interval between live stats console/csv updates
        unsigned madviseFlags; // flags for madvise() (ARG_MADVISE_FLAG_x)
        std::string madviseFlagsOrigStr; // flags for madvise() (ARG_MADVISE_FLAG_x_NAME)
        BufferVec mmapVec; /* pointers to mmap regions if user selected mmap IO; number of
            entries and their order matches fdVec. only used in file/bdev random mode. */
        unsigned nextPhaseDelaySecs; // delay between bench phases in seconds
        bool noCSVLabels; // true to not print headline with labels to csv file
        bool noDirectIOCheck; // ignore directIO alignment and block size sanity checks
        bool noSharedServicePath; // true if bench paths not shared between service instances
        std::string numaZonesStr; // comma-separated numa zones that this process may run on
        IntVec numaZonesVec; // list from numaZoneStr broken down into individual elements
        int numHosts; // number of hosts to use from hostsStr/hostsFilePath ("-1" means "all")
        size_t numDataSetThreads; /* global threads working on same dataset for service mode hosts
                                    based on isBenchPathShared; otherwise equal to numThreads */
        size_t numDirs; // directories per thread
        std::string numDirsOrigStr; // original numDirs str from user with unit
        size_t numFiles; // files per directory
        std::string numFilesOrigStr; // original numDirs str from user with unit
        unsigned short numLatencyPercentile9s; // decimal 9s to show (0=99%, 1=99.9%, 2=99.99%, ...)
        size_t numRWMixReadThreads; // number of rwmix read threads in file/bdev write phase
        size_t numThreads; // parallel I/O worker threads per instance
        std::string opsLogPath; // path to operations log file (empty to disable)
        std::string pluginsStr; // comma-separated names of plugins to activate
        StringVec pluginsVec; // pluginsStr broken down into individual names
        bool quitServices; // send quit (via interrupt msg) to given hosts to exit service
        size_t rampSecs; // warm-up secs at start of read/write phases, after which stats get reset
        uint64_t randomAmount; // random bytes to read/write per file (when randomOffsets is used)
        std::string randomAmountOrigStr; // original randomAmount str from user with unit
        std::string randOffsetAlgo; // rand algo for random offsets
        size_t rankOffset; // offset for worker rank numbers
        std::string resFilePathCSV; // phase results file path for csv format (or empty for none)
        std::string resFilePathJSON; // phase results file path for json format (or empty for none)
        std::string resFilePathTXT; // results output file path (or empty for no results file)
        unsigned short rotateHostsNum; // number by which to rotate hosts between phases
        bool runAsService; // run as service for remote coordination by master
        bool runCreateDirsPhase; // create directories
        bool runCreateFilesPhase; // create files
        bool runDeleteDirsPhase; // delete dirs
        bool runDeleteFilesPhase; // delete files
        bool runDropCachesPhase; // run "echo 3>drop_caches" phase to drop kernel page cache
        bool runReadPhase; // read files
        bool runServiceInForeground; // true to not daemonize service process into background
        bool runStatFilesPhase; // stat files
        bool runSyncPhase; // run the sync() phase to commit all dirty page cache buffers
        unsigned rwMixReadPercent; // % of blocks that should be read (the rest will be written)
        unsigned rwMixThreadsReadPercent; // % of blocks to be read (the rest will be written)
        unsigned short servicePort; // HTTP/TCP port for service
        bool showGraph; // show graph of throughput (or entries/s) over time in phase results
        unsigned graphHeight; // height of the phase results graph in lines
        bool showAllElapsed; // print elapsed time of each I/O worker thread
        bool showCPUUtilization; // show cpu utilization in phase stats results
        bool showDirStats; // show processed dirs stats in file write/read phase of dir mode
        bool showLatency; // show min/avg/max latency
        bool showLatencyHistogram; // show latency histogram
        bool showLatencyHistogramGrouped; // show consolidated, decade-grouped latency histogram
        bool showLatencyPercentiles; // show latency percentiles
        bool showServicesElapsed; // print elapsed time of each service by slowest thread
        bool showServicesLatency; // print min/avg/max latency of each service
        bool showServicesLatHisto; // add latency histogram of each service to json file
        bool showServicesLatPercentiles; // print latency percentiles of each service
        bool showServicesMinMax; // print services with lowest/highest IOPS and throughput
        bool showThroughputBase10; // show throughput in base10 instead base2 (MB/s instead MiB/s)
        std::string spdkConfFile; // path to spdk json config file (sets spdkConfJSON)
        std::string spdkConfJSON; // json config for spdk
        time_t startTime; /* UTC start time to coordinate multiple benchmarks, in seconds since the
                            epoch. 0 means immediate start. */
        std::string svcPasswordFile; // protect against unauthorized service commands
        std::string svcPasswordHash; // implicitly set if svcPasswordFile is given, empty otherwise
        size_t svcReadyWaitSec; // startup wait time for services to be ready in seconds
        bool svcShowPing; // show service response time in fullscreen live stats
        std::string svcStatsOrigStr; // per-service stats to show (ARG_SVCSTATS_x_NAME list)
        size_t svcUpdateIntervalMS; // update retrieval interval for service hosts in milliseconds
        std::string treeFilePath; // path to file containing custom tree (list of dirs and files)
        uint64_t treeRoundUpSize; /* in treefile, round up file sizes to multiple of given size.
            (useful for directIO with its alignment reqs on some file systems. 0 disables this.) */
        std::string treeRoundUpSizeOrigStr; // original treeRoundUpSize str from user with unit
        std::string treeScanPath; // path to dir/bucket to scan as custom tree
        size_t timeLimitSecs; // time limit in seconds for each phase (0 to disable)
        bool useAlternativeHTTPService; // use alternative http service implememtation
        bool useBriefLiveStats; // single-line live stats
        bool useBriefLiveStatsNewLine; /* newline instead of line erase on update. implicitly sets
                                            useBriefLiveStats=true */
        bool useGpuFileApi; // use GPU-direct file API (cuFile/hipFile) for reads/writes to/from GPU memory
        bool useGpuFileDriverOpen; // true to explicitly open the GPU-direct file API driver
        bool useGpuHostBufReg; // register/pin host buffer to speed up copy into GPU memory
        bool useCustomTreeRandomize; // randomize order of custom tree files
        bool useCustomTreeRoundRobin; // assign blocks round-robin to workers
        bool useDirectIO; // open files with O_DIRECT
        bool useExtendedLiveCSV; // false for total/aggregate results only, true for per-worker
        bool useExtendedLiveJSON; // false for total/aggregate results only, true for per-worker
        bool useGpuFileBufReg; // register GPU buffers for DMA when using the GPU-direct file API
        bool useHDFS; // use Hadoop HDFS
        bool useIoUring; // io_uring instead of libaio for async I/O (ioDepth > 1)
        bool useMmap; // use memory mapped IO
        bool useNoFDSharing; // when true, each worker does its own file open in file/bdev mode
        bool useOpsLogLocking; // use file locking to sync opsLogPath writes
        bool useRandomUnaligned; // don't use block-aligned offsets for random IO
        bool useRandomOffsets; // use random offsets for file reads/writes
        bool useRWMixPercent; // implicitly set in case of rwmixpct (even if ==0)
        bool useRWMixReadThreads; // implicitly set in case of rwmixthr (even if ==0)
        bool useStridedAccess; // use strided file access pattern for shared files


        void defineDefaults();
        void interceptBoolArgOverrides(const bpo::options_description& argsDescription,
            StringVec& modifiedArgsStrings, std::vector<const char*>& modifiedArgv,
            StringSet& disabledBoolArgs);
        void initBenchMode();
        void initImplicitValues();
        void convertUnitStrings();
        void applySvcStatsStr();
        void checkArgs();
        void checkPathDependentArgs();
        void parseAndCheckPaths();
        void initBenchPathType();
        void prepareBenchPathFDsVec();
        void prepareGpuFileHandleDataVec();
        void prepareMmapVec();
        void prepareSpdk();
        void prepareFileSize(int fd, std::string& path);
        void prepareJournals();
        void parseHosts();
        void parseHostsList(std::string hostsStr, const std::string& hostsFilePath,
            StringVec& outHostsVec);
        void applyBlockSizeStr();
        void parseNumaZones();
        void parseCPUCores();
        void parseGPUIDs();
        void parseRandAlgos();
        void loadSpdkConfigFile();
        void parsePlugins();
        void checkDuplicateArgNames();
        void scanCustomTree();
        void loadCustomTreeFile();
        void loadServicePasswordFile();
        std::string absolutePath(std::string pathStr);
        BenchPathType findBenchPathType(std::string pathStr);
        bool checkPathExists(std::string pathStr);
        void checkCSVFileCompatibility();

        void printHelpOverview();
        void printHelpAllOptions();
        void printHelpBlockDev();
        void printHelpMultiFile();
        void printHelpDistributed();


    // inliners
    public:
        int getProgArgCount() const { return argc; }
        char** getProgArgVec() const { return argv; }

        std::string getProgPath() const { return progPath; }
        std::string getBenchPathStr() const { return benchPathStr; }
        const StringVec& getBenchPaths() const { return benchPathsVec; }
        const StringVec& getBenchPathsServiceOverride() const
            { return benchPathsServiceOverrideVec; }
        const IntVec& getBenchPathFDs() const { return benchPathFDsVec; }
        const IntVec& getBenchPathSpdkNsIds() const { return benchPathSpdkNsIdsVec; }
        BenchPathType getBenchPathType() const { return benchPathType; }
        bool getIsPosixFsMode() const // local file system paths (posix & mpiio mode)
            { return (benchMode == BenchMode_POSIX) || (benchMode == BenchMode_MPIIO); }
        const S3ProgArgs& getS3Args() const { return s3Args; }
        const NetBenchProgArgs& getNetBenchArgs() const { return netBenchArgs; }
        const MpiIoProgArgs& getMpiIoArgs() const { return mpiIoArgs; }
        void prepareNetBenchRun() { netBenchArgs.prepareRun(*this); }
        void setS3InterruptionRequested() { s3Args.setS3InterruptionRequested(); }

        // getters for indirect values in alphabetic order...

        uint64_t getFileEndOffset() const { return fileOffset + fileSize; } // fileOffset + fileSize
        bool getRunS3DelObjectMetadata() const
            { return s3Args.getS3ObjectMetadataRequested() && runDeleteFilesPhase; }
        bool getRunS3GetBucketMetadata() const { return s3Args.getS3BucketMetadataRequested(); }
        bool getRunS3DelBucketMetadata() const
            { return s3Args.getS3BucketMetadataRequested() && runDeleteDirsPhase; }
        bool getRunS3GetObjectMetadata() const { return s3Args.getS3ObjectMetadataRequested(); }
        bool getRunS3PutBucketMetadata() const
            { return s3Args.getS3BucketMetadataRequested() && runCreateDirsPhase; }
        bool getRunS3PutObjectMetadata() const
            { return s3Args.getS3ObjectMetadataRequested() && runCreateFilesPhase; }

        /**
         * @return true if the given phase has a second counter set: rwmix reads, or the received
         *      side in netbench mode.
         */
        bool hasRWMixReadCounters(BenchPhase benchPhase) const
        {
            return (benchPhase == BenchPhase_CREATEFILES) &&
                (rwMixReadPercent || numRWMixReadThreads || netBenchArgs.getUseNetBench() );
        }

        // getters for config options in alphabetic order...

        bool getAssignGPUPerService() const { return assignGPUPerService; }
        BenchMode getBenchMode() const { return benchMode; }
        unsigned getBlockVariancePercent() const { return blockVariancePercent; }
        std::string getBlockVarianceAlgo() const { return blockVarianceAlgo; }
        size_t getBlockSize() const { return blockSize; }
        const BlockSizeMix& getBlockSizeMix() const { return blockSizeMix; }
        bool isBlockSizeMixDefined() const { return blockSizeMix.isMix(); }
        std::string getBenchLabel() const { return benchLabel; }
        const std::string& getBenchLabelNoCommas() const { return benchLabelNoCommas; }
        GpuFileHandleDataVec& getGpuFileHandleDataVec() { return gpuFileHandleDataVec; }
        std::string getConfigFilePath() const { return configFilePath; }
        const IntVec& getCPUCoresVec() const { return cpuCoresVec; }
        std::string getCPUCoresStr() const { return cpuCoresStr; }
        const PathStore& getCustomTreeDirs() const { return customTree.dirs; }
        const PathStore& getCustomTreeFilesNonShared() const { return customTree.filesNonShared; }
        const PathStore& getCustomTreeFilesShared() const { return customTree.filesShared; }
        bool getDisableLiveStats() const { return disableLiveStats; }
        bool getDoDirSharing() const { return doDirSharing; }
        bool getDoDirectVerify() const { return doDirectVerify; }
        bool getDoInfiniteIOLoop() const { return doInfiniteIOLoop; }
        bool getDoPreallocFile() const { return doPreallocFile; }
        bool getDoReadInline() const { return doReadInline; }
        bool getDoReverseSeqOffsets() const { return doReverseSeqOffsets; }
        bool getDoStatInline() const { return doStatInline; }
        bool getDoTruncate() const { return doTruncate; }
        bool getDoTruncToSize() const { return doTruncToSize; }
        unsigned getFadviseFlags() const { return fadviseFlags; }
        std::string getFadviseFlagsOrigStr() const { return fadviseFlagsOrigStr; }
        uint64_t getFileOffset() const { return fileOffset; }
        std::string getFileOffsetOrigStr() const { return fileOffsetOrigStr; }
        uint64_t getFileShareSize() const { return fileShareSize; }
        uint64_t getFileSize() const { return fileSize; }
        std::string getFileSizeOrigStr() const { return fileSizeOrigStr; }
        unsigned short getFLockType() const { return flockType; }
        std::string getFLockTypeOrigStr() const { return flockTypeOrigStr; }
        std::string getGPUIDsStr() const { return gpuIDsStr; }
        const IntVec& getGPUIDsVec() const { return gpuIDsVec; }
        std::string getGPUIDsServiceOverride() const { return gpuIDsServiceOverride; }
        std::string getHostsStr() const { return hostsStr; }
        std::string getHostsFilePath() const { return hostsFilePath; }
        const StringVec& getHostsVec() const { return hostsVec; }
        bool getIgnore0USecErrors() const { return ignore0USecErrors; }
        bool getIgnoreDelErrors() const { return ignoreDelErrors; }
        uint64_t getIntegrityCheckSalt() const { return integrityCheckSalt; }
        size_t getIODepth() const { return ioDepth; }
        bool getInterruptServices() const { return interruptServices; }
        bool getIsServicePathShared() const { return !noSharedServicePath; }
        size_t getIterations() const { return iterations; }
        uint64_t getJournalBlockSize() const { return journalBlockSize; }
        const std::string& getJournalDirStr() const { return journalDirStr; }
        bool getJournalSyncEnabled() const { return journalSyncEnabled; }
        bool isJournalingEnabled() const { return journalStore.isEnabled(); }
        Journal* getJournalForTarget(size_t targetIdx) const
            { return journalStore.getJournalForTarget(targetIdx); }
        uint64_t getLimitReadBps() const { return limitReadBps; }
        uint64_t getLimitWriteBps() const { return limitWriteBps; }
        std::string getLiveCSVFilePath() const { return liveCSVFilePath; }
        std::string getLiveJSONFilePath() const { return liveJSONFilePath; }
        size_t getLiveStatsSleepMS() const { return liveStatsSleepMS; }
        LogLevel getLogLevel() const { return (LogLevel)logLevel; }
        unsigned getMadviseFlags() const { return madviseFlags; };
        const BufferVec& getMmapVec() const { return mmapVec; }
        unsigned getNextPhaseDelaySecs() const { return nextPhaseDelaySecs; }
        std::string getNumaZonesStr() const { return numaZonesStr; }
        const IntVec& getNumaZonesVec() const { return numaZonesVec; }
        size_t getNumDirs() const { return numDirs; }
        size_t getNumDataSetThreads() const { return numDataSetThreads; }
        size_t getNumFiles() const { return numFiles; }
        int getNumHosts() const { return numHosts; }
        unsigned getNumLatencyPercentile9s() const { return numLatencyPercentile9s; }
        size_t getNumRWMixReadThreads() const { return numRWMixReadThreads; }
        size_t getNumThreads() const { return numThreads; }
        bool getNoDirectIOCheck() const { return noDirectIOCheck; }
        bool getPrintCSVLabels() const { return !noCSVLabels; }
        std::string getOpsLogPath() const { return opsLogPath; }
        const StringVec& getPluginsVec() const { return pluginsVec; }
        bool getQuitServices() const { return quitServices; }
        size_t getRampSecs() const { return rampSecs; }
        std::string getRandOffsetAlgo() const { return randOffsetAlgo; }
        uint64_t getRandomAmount() const { return randomAmount; }
        size_t getRankOffset() const { return rankOffset; }
        std::string getResFilePathCSV() const { return resFilePathCSV; }
        std::string getResFilePathJSON() const { return resFilePathJSON; }
        std::string getResFilePathTXT() const { return resFilePathTXT; }
        unsigned getRotateHostsNum() const { return rotateHostsNum; }
        bool getRunAsService() const { return runAsService; }
        bool getRunCreateDirsPhase() const { return runCreateDirsPhase; }
        bool getRunCreateFilesPhase() const { return runCreateFilesPhase; }
        bool getRunDeleteDirsPhase() const { return runDeleteDirsPhase; }
        bool getRunDeleteFilesPhase() const { return runDeleteFilesPhase; }
        bool getRunDropCachesPhase() const { return runDropCachesPhase; }
        bool getRunReadPhase() const { return runReadPhase; }
        bool getRunServiceInForeground() const { return runServiceInForeground; }
        bool getRunStatFilesPhase() const { return runStatFilesPhase; }
        bool getRunSyncPhase() const { return runSyncPhase; }
        unsigned getRWMixReadPercent() const { return rwMixReadPercent; }
        unsigned getRWMixThreadsReadPercent() const { return rwMixThreadsReadPercent; }
        unsigned short getServicePort() const { return servicePort; }
        bool getShowAllElapsed() const { return showAllElapsed; }
        bool getShowCPUUtilization() const { return showCPUUtilization; }
        bool getShowDirStats() const { return showDirStats; }
        bool getShowGraph() const { return showGraph; }
        unsigned getGraphHeight() const { return graphHeight; }
        bool getShowLatency() const { return showLatency; }
        bool getShowLatencyHistogram() const { return showLatencyHistogram; }
        bool getShowLatencyHistogramGrouped() const { return showLatencyHistogramGrouped; }
        bool getShowLatencyPercentiles() const { return showLatencyPercentiles; }
        bool getShowServicesElapsed() const { return showServicesElapsed; }
        bool getShowServicesLatency() const { return showServicesLatency; }
        bool getShowServicesLatHisto() const { return showServicesLatHisto; }
        bool getShowServicesLatPercentiles() const { return showServicesLatPercentiles; }
        bool getShowServicesMinMax() const { return showServicesMinMax; }
        bool getShowThroughputBase10() const { return showThroughputBase10; }
        std::string getSpdkConfJSON() const { return spdkConfJSON; }
        std::string getSvcPasswordFile() const { return svcPasswordFile; }
        std::string getSvcPasswordHash() const { return svcPasswordHash; }
        size_t getSvcReadyWaitSec() const { return svcReadyWaitSec; }
        bool getSvcShowPing() const { return svcShowPing; }
        size_t getSvcUpdateIntervalMS() const { return svcUpdateIntervalMS; }
        time_t getStartTime() const { return startTime; }
        int getStdoutDupFD() const { return stdoutDupFD; }
        std::string getTreeScanPath() const { return treeScanPath; }
        bool getUseAlternativeHTTPService() const { return useAlternativeHTTPService; }
        bool getUseBriefLiveStats() const { return useBriefLiveStats; }
        bool getUseBriefLiveStatsNewLine() const { return useBriefLiveStatsNewLine; }
        bool getUseGpuFileApi() const { return useGpuFileApi; }
        bool getUseGpuFileDriverOpen() const { return useGpuFileDriverOpen; }
        bool getUseGpuHostBufReg() const { return useGpuHostBufReg; }
        bool getUseCustomTreeRandomize() const { return useCustomTreeRandomize; }
        bool getUseCustomTreeRoundRobin() const { return useCustomTreeRoundRobin; }
        bool getUseDirectIO() const { return useDirectIO; }
        bool getUseExtendedLiveCSV() const { return useExtendedLiveCSV; }
        bool getUseExtendedLiveJSON() const { return useExtendedLiveJSON; }
        bool getUseGpuFileBufReg() const { return useGpuFileBufReg; }
        bool getUseIoUring() const { return useIoUring; }
        bool getUseMmap() const { return useMmap; }
        bool getUseNoFDSharing() const { return useNoFDSharing; }
        bool getUseOpsLogLocking() const { return useOpsLogLocking; }
        bool getUseRandomUnaligned() const { return useRandomUnaligned; }
        bool getUseRandomOffsets() const { return useRandomOffsets; }
        bool getUseStridedAccess() const { return useStridedAccess; }
        size_t getTimeLimitSecs() const { return timeLimitSecs; }
        std::string getTreeFilePath() const { return treeFilePath; }
        uint64_t getTreeRoundUpSize() const { return treeRoundUpSize; }
        bool hasUserSetRWMixPercent() const { return useRWMixPercent; }
        bool hasUserSetRWMixReadThreads() const { return useRWMixReadThreads; }


        // setters for config options in alphabetic order...

        void setIgnoreDelErrors(bool ignoreDelErrors) { this->ignoreDelErrors = ignoreDelErrors; }
        void setTimeLimitSecs(size_t timeLimitSecs) { this->timeLimitSecs = timeLimitSecs; }
        void setServicePort(unsigned short port) { servicePort = port; } // actual for "--port 0"
};


#endif /* PROGARGS_H_ */
