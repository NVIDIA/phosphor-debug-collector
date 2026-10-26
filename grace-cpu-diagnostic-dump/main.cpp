// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES
/*
 * Tool to collect the CPUDiagnosticsData report on Grace (BlueField) CPUs.
 *
 * Built when the grace-cpu-diagnostic-dump meson option is enabled, instead of
 * (not alongside) the Vera SatMC tool in cpu-diagnostic-dump/. It takes the
 * same command line as that tool, except that -d is optional.
 *
 * The content matches what bf4-develop_br produces with
 * "system_dreport -t cpudiagnostics", whose plugins run in priority order:
 * - E1 dpuconsole:   DPU console logs, active and rotated (dpu_console.tar)
 * - E2 erotlogs:     ERoT log downloaded over MCTP VDM (erot_dump_16.bin)
 * - E3 biospostcode: BIOS post codes of the last boot (biospostcode.log)
 * - E4 cperlogs:     CPU-sourced CPER entries from cper-logger (cper_logs.json)
 * plus the dreport.log and summary.log that system_dreport writes.
 */

#include "../dump-extensions/nvidia-dumps/tar_compress_lock.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

#include <nlohmann/json.hpp>
#include <phosphor-logging/log.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/exception.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#define VERSION "1.0"

using ordered_json = nlohmann::ordered_json;
using namespace phosphor::logging;
namespace fs = std::filesystem;

constexpr int EXIT_CODE_TAR_WARNING = 1;

// Per-request working directory under the -t temp path.
constexpr auto TEMP_SUBDIR = "CPUDiagnosticDump";

// system_dreport report files
constexpr auto DREPORT_LOG = "dreport.log";
constexpr auto SUMMARY_LOG = "summary.log";
constexpr auto DUMP_TYPE = "cpudiagnostics";

// dpuconsole
constexpr auto DPU_LOGS_PATH = "/run/log/dpulogs";
constexpr auto DPU_CONSOLE_FILE = "/run/log/dpulogs/dpu_console";
constexpr auto DPU_CONSOLE_DIR = "dpu_console";
constexpr auto DPU_CONSOLE_TAR = "dpu_console.tar";
constexpr auto DPU_CONSOLE_DESC = "DPU Console Logs";

// erotlogs
constexpr auto MCTP_VDM_UTIL_BIN = "/usr/bin/mctp-vdm-util";
constexpr auto GLACIER_LOG_FILE = "/var/mctp-vdm-output.bin";
constexpr int EROT_EID = 16;
constexpr int EROT_TIMEOUT_SECONDS = 40;
// mctp-vdm-util always writes GLACIER_LOG_FILE, so concurrent collections
// share it. Hold this lock from the first remove to the last cleanup. Wait for
// at most two full downloads: the holder is bounded by EROT_TIMEOUT_SECONDS.
constexpr auto EROT_LOG_LOCK_PATH = "/run/phosphor-grace-erot-log.lock";
constexpr auto EROT_LOG_LOCK_WAIT =
    std::chrono::seconds(2 * EROT_TIMEOUT_SECONDS);
constexpr auto EROT_LOG_LOCK_RETRY = std::chrono::milliseconds(50);
constexpr auto EROT_DESC = "ERoT Dump";
// coreutils timeout exits 124; busybox exits 128+SIGTERM.
constexpr int EXIT_CODE_TIMEOUT = 124;
constexpr int EXIT_CODE_SIGNALED = 128;

// biospostcode
constexpr auto POSTCODE_SERVICE = "xyz.openbmc_project.State.Boot.PostCode0";
constexpr auto POSTCODE_OBJECT = "/xyz/openbmc_project/State/Boot/PostCode0";
constexpr auto POSTCODE_INTERFACE = "xyz.openbmc_project.State.Boot.PostCode";
constexpr auto POSTCODE_FILE = "biospostcode.log";
constexpr auto POSTCODE_DESC = "Bios Post code";

// cperlogs
constexpr auto CPER_SERVICE = "xyz.openbmc_project.CPERLogger";
constexpr auto CPER_INTERFACE = "xyz.openbmc_project.CPER.Entry";
constexpr auto OBJECT_MANAGER_INTERFACE = "org.freedesktop.DBus.ObjectManager";
constexpr auto CPER_FILE = "cper_logs.json";
constexpr auto CPER_DESC = "CPU CPER logs";

// SectionType GUIDs (libcper include/libcper/Cper.h, Cper.c).
constexpr auto GUID_MEM = "a5bc1114-6f64-4ede-b863-3e83ed7c83b1";  // Memory
constexpr auto GUID_MEM2 = "61ec04fc-48e6-d813-25c9-8daa44750b12"; // Memory 2
constexpr auto GUID_ARM = "e19e3d16-bc11-11e4-9caa-c2051d5d46b0";  // ARM
constexpr auto GUID_PCIE = "d995e954-bbc1-430f-ad91-b44dcb3c6f35"; // PCIe AER
constexpr auto GUID_NVIDIA = "6d5244f2-2712-11ec-bea7-cb3fdb95c786";
constexpr auto CPU_PCI_VENDOR = "0x10de";
constexpr auto NIC_SIGNATURE_PREFIX = "NIC-";

// Exit codes. The dump manager fails the entry on any nonzero status; the
// values match cpu-diagnostic-dump/ so the journal reads the same on both.
enum ExitCode : int
{
    exitSuccess = 0,
    exitUsage = 1,
    exitArchiveFailed = 5,
    exitCollectionFailed = 6,
    exitFailure = 7, // general runtime failure, e.g. cannot create a directory
};

using DbusVariant =
    std::variant<std::string, bool, uint8_t, int16_t, uint16_t, int32_t,
                 uint32_t, int64_t, uint64_t, double, std::vector<std::string>,
                 sdbusplus::object_path>;
using ManagedObjects =
    std::map<sdbusplus::object_path,
             std::map<std::string, std::map<std::string, DbusVariant>>>;

// Tool state
std::string dumpPath;
std::string dumpID;
std::string tempPath;
std::string targetDevice;
std::string stagingDir;

/** @brief Timestamp in the `date -u` format system_dreport logs with. */
static std::string getDateStamp()
{
    const auto now = std::time(nullptr);
    std::tm tm{};
    gmtime_r(&now, &tm);
    std::array<char, 64> buf{};
    std::strftime(buf.data(), buf.size(), "%a %b %e %H:%M:%S UTC %Y", &tm);
    return buf.data();
}

/** @brief Appends a line to a log file.
 *
 *  A failed open, write, flush or close is reported on stderr only: going
 *  through logError() would call back into this function.
 */
static void appendLine(const std::string& path, const std::string& line)
{
    std::ofstream file(path, std::ios::app);
    file << line << '\n';
    file.flush();
    file.close();
    if (!file)
    {
        std::cerr << std::format("Failed to append to {}\n", path);
    }
}

// system_dreport always runs verbose and never quiet for system dumps, so
// every level reaches both dreport.log and the dump manager's journal.
static void logInfo(const std::string& msg)
{
    const auto line = std::format("{} INFO: {}", getDateStamp(), msg);
    appendLine(stagingDir + "/" + DREPORT_LOG, line);
    std::cout << line << std::endl;
}

static void logWarning(const std::string& msg)
{
    const auto line = std::format("{} WARNING: {}", getDateStamp(), msg);
    appendLine(stagingDir + "/" + DREPORT_LOG, line);
    std::cerr << line << std::endl;
}

static void logError(const std::string& msg)
{
    const auto line = std::format("{} ERROR: {}", getDateStamp(), msg);
    appendLine(stagingDir + "/" + DREPORT_LOG, line);
    std::cerr << line << std::endl;
}

static void logSummary(const std::string& msg)
{
    const auto line = std::format("{} {}", getDateStamp(), msg);
    appendLine(stagingDir + "/" + SUMMARY_LOG, line);
    std::cout << line << std::endl;
}

/** @brief Runs a command without a shell and waits for it.
 *
 *  @param[in] command - argv, searched on PATH.
 *  @param[out] output - When set, receives the command's stdout and stderr.
 *
 *  @return The exit status, 128+signal when killed by a signal, or 127 when
 *          the command could not be started.
 */
static int runCommand(std::vector<std::string> command,
                      std::string* output = nullptr)
{
    constexpr int notStarted = 127;

    int pipeFd[2] = {-1, -1};
    if (output != nullptr && pipe2(pipeFd, O_CLOEXEC) != 0)
    {
        return notStarted;
    }

    std::vector<char*> argv;
    argv.reserve(command.size() + 1);
    for (auto& argument : command)
    {
        argv.push_back(argument.data());
    }
    argv.push_back(nullptr);

    const pid_t child = fork();
    if (child < 0)
    {
        if (output != nullptr)
        {
            close(pipeFd[0]);
            close(pipeFd[1]);
        }
        return notStarted;
    }
    if (child == 0)
    {
        if (output != nullptr)
        {
            dup2(pipeFd[1], STDOUT_FILENO);
            dup2(pipeFd[1], STDERR_FILENO);
        }
        execvp(argv.front(), argv.data());
        std::fprintf(stderr, "Failed to execute %s: %s\n", argv.front(),
                     std::strerror(errno));
        _exit(notStarted);
    }

    if (output != nullptr)
    {
        close(pipeFd[1]);
        std::array<char, 4096> buf{};
        ssize_t n = 0;
        while ((n = read(pipeFd[0], buf.data(), buf.size())) != 0)
        {
            if (n < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                break;
            }
            output->append(buf.data(), static_cast<size_t>(n));
        }
        close(pipeFd[0]);
    }

    int status = 0;
    pid_t waitResult = 0;
    do
    {
        waitResult = waitpid(child, &status, 0);
    } while (waitResult < 0 && errno == EINTR);

    if (waitResult != child)
    {
        return notStarted;
    }
    if (WIFSIGNALED(status))
    {
        return EXIT_CODE_SIGNALED + WTERMSIG(status);
    }
    return WEXITSTATUS(status);
}

/** @brief Archive base name: obmcdump_<id>_<epoch seconds>.
 *
 *  Same form as cpu-diagnostic-dump/, which the dump manager parses for the
 *  entry's id and timestamp.
 */
static std::string generateTempFolderName(const std::string& id, int64_t epoch)
{
    return std::format("obmcdump_{}_{}", id, epoch);
}

/** @brief Removes a directory tree when the enclosing scope exits. */
class TempDirGuard
{
  public:
    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;
    TempDirGuard(TempDirGuard&&) = delete;
    TempDirGuard& operator=(TempDirGuard&&) = delete;

    explicit TempDirGuard(std::string dir) : path(std::move(dir)) {}

    ~TempDirGuard()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }

  private:
    std::string path;
};

/** @brief E1 dpuconsole: active and rotated DPU console logs. */
static void collectDpuConsole()
{
    std::error_code ec;
    if (!fs::is_directory(DPU_LOGS_PATH, ec) || ec)
    {
        logInfo(std::format("{} is not available, skipping", DPU_LOGS_PATH));
        return;
    }

    const auto consoleDir = stagingDir + "/" + DPU_CONSOLE_DIR;
    fs::create_directories(consoleDir, ec);
    bool copiedAny = false;

    // error_code overload: a transient FS error (EACCES/EIO) must not throw
    // and abort the whole dump; treat it as "not available" and carry on.
    if (fs::exists(DPU_CONSOLE_FILE, ec))
    {
        fs::copy_file(DPU_CONSOLE_FILE, consoleDir + "/dpu_console_active",
                      fs::copy_options::overwrite_existing, ec);
        copiedAny = !ec;
    }
    else
    {
        logInfo(std::format("{} {}, skipping active log", DPU_CONSOLE_FILE,
                            ec ? "is not accessible (" + ec.message() + ")"
                               : "does not exist"));
    }

    // Rotated console logs (dpu_console-YYYYMMDD.epoch.gz)
    std::vector<fs::path> rotated;
    // The range-for's operator++ uses the throwing overload, so an error
    // midway through the listing would throw; keep what was found so far and
    // let one bad entry not fail the whole dump.
    try
    {
        for (const auto& entry : fs::directory_iterator(DPU_LOGS_PATH, ec))
        {
            const auto name = entry.path().filename().string();
            if (name.starts_with("dpu_console-") && name.ends_with(".gz"))
            {
                rotated.push_back(entry.path());
            }
        }
    }
    catch (const fs::filesystem_error& e)
    {
        logInfo(std::format("Listing {} failed part-way ({}), using {} "
                            "rotated log(s) found so far",
                            DPU_LOGS_PATH, e.what(), rotated.size()));
    }
    std::ranges::sort(rotated);
    if (rotated.empty())
    {
        logInfo(std::format("No rotated dpu_console logs found in {}",
                            DPU_LOGS_PATH));
    }
    for (const auto& file : rotated)
    {
        fs::copy_file(file, consoleDir + "/" + file.filename().string(),
                      fs::copy_options::overwrite_existing, ec);
        copiedAny = copiedAny || !ec;
    }

    if (!copiedAny)
    {
        fs::remove_all(consoleDir, ec);
        logInfo(std::format("No DPU console logs found in {}", DPU_LOGS_PATH));
        return;
    }

    const auto tarPath = stagingDir + "/" + DPU_CONSOLE_TAR;
    const int rc =
        runCommand({"tar", "-cf", tarPath, "-C", stagingDir, DPU_CONSOLE_DIR});
    fs::remove_all(consoleDir, ec);
    if (rc != 0 && rc != EXIT_CODE_TAR_WARNING)
    {
        fs::remove(tarPath, ec);
        logError(std::format("Failed to collect {} (tar rc={})",
                             DPU_CONSOLE_DESC, rc));
        return;
    }
    logInfo(std::format("Collected {}", DPU_CONSOLE_DESC));
}

/** @brief Cross-process exclusive lock (flock) released on destruction.
 *
 *  The descriptor is O_CLOEXEC, so child commands never inherit the lock.
 */
class ScopedFileLock
{
  public:
    ScopedFileLock(const char* path, std::chrono::milliseconds wait)
    {
        fd = open(path, O_CREAT | O_CLOEXEC | O_RDWR, 0644);
        if (fd < 0)
        {
            return;
        }
        const auto deadline = std::chrono::steady_clock::now() + wait;
        while (flock(fd, LOCK_EX | LOCK_NB) != 0)
        {
            if ((errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) ||
                std::chrono::steady_clock::now() >= deadline)
            {
                close(fd);
                fd = -1;
                return;
            }
            std::this_thread::sleep_for(EROT_LOG_LOCK_RETRY);
        }
    }
    ~ScopedFileLock()
    {
        if (fd >= 0)
        {
            close(fd); // also drops the flock
        }
    }
    ScopedFileLock(const ScopedFileLock&) = delete;
    ScopedFileLock& operator=(const ScopedFileLock&) = delete;

    bool locked() const
    {
        return fd >= 0;
    }

  private:
    int fd = -1;
};

/** @brief E2 erotlogs: ERoT log downloaded over MCTP VDM. */
static void collectErotLog()
{
    // Fail closed: without the lock another invocation could remove or consume
    // the shared output file before this one has copied it.
    ScopedFileLock lock(EROT_LOG_LOCK_PATH, EROT_LOG_LOCK_WAIT);
    if (!lock.locked())
    {
        logWarning(std::format(
            "erotlogs: could not take {} within {}s, skipping EID {}",
            EROT_LOG_LOCK_PATH, EROT_LOG_LOCK_WAIT.count(), EROT_EID));
        return;
    }

    std::error_code ec;
    fs::remove(GLACIER_LOG_FILE, ec);

    const int rc = runCommand(
        {"timeout", std::to_string(EROT_TIMEOUT_SECONDS), MCTP_VDM_UTIL_BIN,
         "-c", "download_log", "-t", std::to_string(EROT_EID)});

    const auto size = fs::file_size(GLACIER_LOG_FILE, ec);
    if (rc == 0 && !ec && size > 0)
    {
        // mctp-vdm-util always writes to the same file, and /var and the
        // staging directory may be on different filesystems: copy, then drop
        // the source so the next request starts clean.
        const auto dest =
            std::format("{}/erot_dump_{}.bin", stagingDir, EROT_EID);
        fs::copy_file(GLACIER_LOG_FILE, dest,
                      fs::copy_options::overwrite_existing, ec);
        const auto copyEc = ec;
        fs::remove(GLACIER_LOG_FILE, ec);
        if (copyEc)
        {
            logError(std::format("Failed to copy {} (EID {}) {}: {}", EROT_DESC,
                                 EROT_EID, GLACIER_LOG_FILE, copyEc.message()));
            return;
        }
        logInfo(
            std::format("Copied {} (EID {}) {}", EROT_DESC, EROT_EID, dest));
    }
    else if (rc == EXIT_CODE_TIMEOUT || rc >= EXIT_CODE_SIGNALED)
    {
        logWarning(std::format(
            "erotlogs: ERoT log download timed out ({}s) for EID {}",
            EROT_TIMEOUT_SECONDS, EROT_EID));
    }
    else
    {
        logWarning(
            std::format("erotlogs: ERoT log download failed for EID {} (rc={})",
                        EROT_EID, rc));
    }
}

/** @brief E3 biospostcode: post codes of the last boot cycle.
 *
 *  Goes through busctl so the file keeps the busctl text format the plugin
 *  produced, whichever GetPostCodes return signature the image carries.
 */
static void collectBiosPostCodes()
{
    std::string output;
    const int rc =
        runCommand({"busctl", "call", POSTCODE_SERVICE, POSTCODE_OBJECT,
                    POSTCODE_INTERFACE, "GetPostCodes", "q", "1"},
                   &output);
    if (rc != 0)
    {
        while (!output.empty() && output.back() == '\n')
        {
            output.pop_back();
        }
        logInfo(std::format("biospostcode: D-Bus call failed (rc={}): {}", rc,
                            output));
        return;
    }

    std::ofstream file(stagingDir + "/" + POSTCODE_FILE, std::ios::app);
    file << output;
    file.flush();
    file.close();
    if (!file)
    {
        logError(std::format("Failed to collect {}", POSTCODE_DESC));
        return;
    }
    logInfo(std::format("Collected {}", POSTCODE_DESC));
}

/** @brief cperlogs trace: dreport.log, stderr and the journal. */
static void cperLog(const char* severity, const std::string& msg)
{
    const auto line =
        std::format("{} {}: cperlogs: {}", getDateStamp(), severity, msg);
    appendLine(stagingDir + "/" + DREPORT_LOG, line);
    std::cerr << line << std::endl;
    const auto text = std::format("cperlogs {}: {}", severity, msg);
    // Only the ERROR calls go to the journal at err, so `journalctl -p err`
    // finds them; every other message stays at INFO.
    if (std::string_view(severity) == "ERROR")
    {
        log<level::ERR>(text.c_str());
    }
    else
    {
        log<level::INFO>(text.c_str());
    }
}

static std::string asciiLower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

struct CperSources
{
    bool cpuOnlySection = false; // Memory / Memory 2 / ARM Processor
    bool pcieSection = false;
    bool nvidiaSection = false;
    bool cpuPciVendor = false; // some vendorID_Hex is NVIDIA's
    bool cpuSignature = false; // some signature is not a NIC- one
};

/** @brief Walks every object in a decoded CPER, at any depth.
 *
 *  Matches SectionType wherever it appears, so a single flattened section and
 *  a full record ("header"/"sectionDescriptors"/"sections") are both handled.
 */
static void scanCper(const ordered_json& node, CperSources& found)
{
    if (node.is_object())
    {
        // .SectionType? // .sectionType.data?
        const ordered_json* sectionType = nullptr;
        if (auto it = node.find("SectionType");
            it != node.end() && !it->is_null() && *it != false)
        {
            sectionType = &*it;
        }
        else if (auto st = node.find("sectionType");
                 st != node.end() && st->is_object())
        {
            if (auto data = st->find("data");
                data != st->end() && !data->is_null())
            {
                sectionType = &*data;
            }
        }
        if (sectionType != nullptr && sectionType->is_string())
        {
            const auto guid = asciiLower(sectionType->get<std::string>());
            if (guid == GUID_MEM || guid == GUID_MEM2 || guid == GUID_ARM)
            {
                found.cpuOnlySection = true;
            }
            else if (guid == GUID_PCIE)
            {
                found.pcieSection = true;
            }
            else if (guid == GUID_NVIDIA)
            {
                found.nvidiaSection = true;
            }
        }

        if (auto it = node.find("vendorID_Hex");
            it != node.end() && it->is_string() &&
            asciiLower(it->get<std::string>()) == CPU_PCI_VENDOR)
        {
            found.cpuPciVendor = true;
        }
        if (auto it = node.find("signature");
            it != node.end() && it->is_string() &&
            !it->get<std::string>().starts_with(NIC_SIGNATURE_PREFIX))
        {
            found.cpuSignature = true;
        }
    }

    if (node.is_structured())
    {
        for (const auto& child : node)
        {
            scanCper(child, found);
        }
    }
}

/** @brief Whether a decoded CPER came from the CPU (Grace) rather than the NIC.
 *
 *  Memory and ARM Processor sections are always CPU. PCIe AER is kept only
 *  when its PCI VendorID is NVIDIA's (0x10DE, not Mellanox's 0x15B3);
 *  NVIDIA-defined is kept when its Signature is not a NIC source (NIC-NET,
 *  NIC-SER).
 *
 *  The signature and vendorID_Hex checks run over the whole record, not per
 *  section. That is safe because no record mixes NIC and CPU CPER
 *  sections: a record is wholly one source or the other, so a NIC section can
 *  never be classed as CPU because of a CPU section sitting next to it.
 */
static bool isCpuCper(const ordered_json& cper)
{
    CperSources found;
    scanCper(cper, found);
    return found.cpuOnlySection || (found.pcieSection && found.cpuPciVendor) ||
           (found.nvidiaSection && found.cpuSignature);
}

/** @brief cper_logs.json envelope; key order matches the plugin's jq output. */
static std::string cperEnvelope(size_t cpu, size_t total,
                                ordered_json entries = ordered_json::array())
{
    ordered_json out;
    out["summary"] = std::format("{}: {} of {}", CPER_DESC, cpu, total);
    out["cpuCperLogs"] = cpu;
    out["totalCpers"] = total;
    out["entries"] = std::move(entries);
    return out.dump(-1, ' ', false, ordered_json::error_handler_t::replace);
}

/** @brief Builds cper_logs.json from every CPER.Entry cper-logger holds.
 *
 *  cper-logger runs an sdbusplus asio object_server with an ObjectManager at
 *  "/", so one GetManagedObjects returns every entry with its properties.
 *  D-Bus failures still produce an empty envelope, as the plugin did.
 */
static std::string buildCpuCperLogs(sdbusplus::bus_t& bus)
{
    ManagedObjects objects;
    try
    {
        auto method = bus.new_method_call(
            CPER_SERVICE, "/", OBJECT_MANAGER_INTERFACE, "GetManagedObjects");
        auto reply = bus.call(method);
        reply.read(objects);
    }
    catch (const sdbusplus::exception_t& e)
    {
        // The service is not running (or not installed) when no CPER was
        // ever logged: nothing to collect, not a failure.
        const std::string_view name = e.name();
        if (name == "org.freedesktop.DBus.Error.ServiceUnknown" ||
            name == "org.freedesktop.DBus.Error.NameHasNoOwner")
        {
            cperLog("INFO", std::format("CPER logger service ({}) is not "
                                        "running, no CPER entries collected",
                                        CPER_SERVICE));
        }
        else
        {
            cperLog("ERROR",
                    std::format("GetManagedObjects failed: {}", e.what()));
        }
        return cperEnvelope(0, 0);
    }

    size_t scanned = 0;
    size_t kept = 0;
    size_t skipped = 0;
    size_t noDiag = 0;
    auto entries = ordered_json::array();

    for (const auto& [path, interfaces] : objects)
    {
        const auto iface = interfaces.find(CPER_INTERFACE);
        if (iface == interfaces.end())
        {
            continue;
        }
        ++scanned;

        std::string info;
        if (auto prop = iface->second.find("DiagnosticInfo");
            prop != iface->second.end())
        {
            if (const auto* value = std::get_if<std::string>(&prop->second))
            {
                info = *value;
            }
        }
        if (info.empty())
        {
            ++noDiag;
            continue;
        }

        // Non-empty but unparsable DiagnosticInfo counts as skipped, not
        // empty, matching the plugin.
        auto parsed = ordered_json::parse(info, nullptr, false);
        if (parsed.is_discarded() || !isCpuCper(parsed))
        {
            ++skipped;
            continue;
        }

        ++kept;
        cperLog("INFO", std::format("CPER {} added to the dump", path.str));
        ordered_json entry;
        entry["path"] = path.str;
        entry["diagnosticInfo"] = std::move(parsed);
        entries.push_back(std::move(entry));
    }

    if (scanned == 0)
    {
        cperLog("INFO", "No CPER entries present");
        return cperEnvelope(0, 0);
    }

    cperLog("INFO",
            std::format("Done: {} {} of {} (skipped_not_cpu={} empty_diag={})",
                        CPER_DESC, kept, scanned, skipped, noDiag));
    return cperEnvelope(kept, scanned, std::move(entries));
}

/** @brief E4 cperlogs: CPU-sourced CPER entries. */
static void collectCpuCpers()
{
    std::string json;
    try
    {
        auto bus = sdbusplus::bus::new_default();
        json = buildCpuCperLogs(bus);
    }
    catch (const sdbusplus::exception_t& e)
    {
        cperLog("ERROR", std::format("D-Bus connection failed: {}", e.what()));
        json = cperEnvelope(0, 0);
    }

    std::ofstream file(stagingDir + "/" + CPER_FILE, std::ios::app);
    file << json << '\n';
    file.flush();
    file.close();
    if (!file)
    {
        logError(std::format("Failed to collect {}", CPER_DESC));
        return;
    }
    logInfo(std::format("Collected {}", CPER_DESC));
}

static void printUsage()
{
    printf("grace-cpu-diagnostic-dump version " VERSION "\n");
    printf("Usage: grace-cpu-diagnostic-dump -p <dump_path> -i <dump_id> -t "
           "<temp_path> [-d <device_type>]\n");
    printf("\nOptions:\n");
    printf("  -p <dump_path>     Final dump output directory\n");
    printf("  -i <dump_id>       Unique dump identifier\n");
    printf("  -t <temp_path>     Temporary working directory\n");
    printf("  -d <device_type>   Target device, recorded in the summary\n");
}

int main(int argc, char** argv)
{
    int opt;
    while ((opt = getopt(argc, argv, "p:i:t:d:h")) != -1)
    {
        switch (opt)
        {
            case 'p':
                dumpPath = optarg;
                break;
            case 'i':
                dumpID = optarg;
                break;
            case 't':
                tempPath = optarg;
                break;
            case 'd':
                targetDevice = optarg;
                break;
            case 'h':
            default:
                printUsage();
                return (opt == 'h') ? exitSuccess : exitUsage;
        }
    }

    if (dumpPath.empty() || dumpID.empty() || tempPath.empty())
    {
        printUsage();
        return exitUsage;
    }

    const auto startTime = std::chrono::steady_clock::now();
    // Read the clock once: the archive name and summary.log's Epochtime must
    // agree even if a second boundary passes during setup.
    const int64_t epoch =
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count();
    const auto tempFolderName = generateTempFolderName(dumpID, epoch);
    const auto tempDir = tempPath + "/" + TEMP_SUBDIR + "/";
    stagingDir = tempDir + tempFolderName;

    std::error_code dirEc;
    fs::create_directories(stagingDir, dirEc);
    if (dirEc && !fs::is_directory(stagingDir))
    {
        fprintf(stderr, "Error: cannot create staging directory '%s': %s\n",
                stagingDir.c_str(), dirEc.message().c_str());
        return exitFailure;
    }

    // Removes stagingDir however this function leaves.
    TempDirGuard tempGuard(stagingDir);

    fs::create_directories(dumpPath, dirEc);
    if (dirEc && !fs::is_directory(dumpPath))
    {
        fprintf(stderr, "Error: cannot create dump directory '%s': %s\n",
                dumpPath.c_str(), dirEc.message().c_str());
        return exitFailure;
    }

    const auto archiveName = tempFolderName + ".tar.xz";
    logSummary(std::format("Name:         {}", archiveName));
    logSummary(std::format("Epochtime:     {}", epoch));
    logSummary(std::format("ID:            {}", dumpID));
    logSummary(std::format("Type:          {}", DUMP_TYPE));

    // Collect in plugin priority order. A collector that fails in an
    // expected way (a missing service, a failed download) logs it and the
    // report is still packaged, as system_dreport does. Anything else is an
    // unexpected failure: it is logged and the dump fails rather than
    // publishing an archive that may silently lack later collectors.
    const auto collectStart = std::chrono::steady_clock::now();
    // Grace passes no device, so the line carries no device suffix.
    logSummary("CPU Diagnostics");
    try
    {
        collectDpuConsole();
        collectErotLog();
        collectBiosPostCodes();
        collectCpuCpers();
    }
    catch (const std::exception& e)
    {
        logError(
            std::format("CPU diagnostics collection failed: {}", e.what()));
        log<level::ERR>(e.what());
        return exitCollectionFailed;
    }
    const auto collectSeconds =
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - collectStart)
            .count();
    logSummary(std::format("Collection time: {}s", collectSeconds));

    // Package. tar writes under a dot-prefixed name and the archive is
    // published by renaming it into place, so the dump manager watching
    // dumpPath sees exactly one IN_MOVED_TO for a complete archive.
    const auto packageStart = std::chrono::steady_clock::now();
    const auto archivePath = dumpPath + "/" + archiveName;
    const auto stagingPath = dumpPath + "/." + archiveName + ".part";

    std::error_code ec;
    std::vector<std::string> command = {"tar", "-Jcf",  stagingPath,
                                        "-C",  tempDir, tempFolderName};
    const int tarRc = phosphor::dump::compression::runShellWithLock(
        phosphor::dump::compression::lockPath, std::move(command));
    if (tarRc != EXIT_SUCCESS && tarRc != EXIT_CODE_TAR_WARNING)
    {
        std::cout << std::format("{} Could not create the compressed tar file "
                                 "(rc={})",
                                 getDateStamp(), tarRc)
                  << std::endl;
        fs::remove(stagingPath, ec);
        return exitArchiveFailed;
    }
    fs::rename(stagingPath, archivePath, ec);
    if (ec)
    {
        std::cout << std::format("{} Failed to publish {} as {}: {}",
                                 getDateStamp(), stagingPath, archivePath,
                                 ec.message())
                  << std::endl;
        fs::remove(stagingPath, ec);
        return exitArchiveFailed;
    }

    // summary.log is sealed inside the archive at this point; the remaining
    // timings go to the journal only.
    const auto now = std::chrono::steady_clock::now();
    std::cout << std::format("{} Compression time: {}s", getDateStamp(),
                             std::chrono::duration_cast<std::chrono::seconds>(
                                 now - packageStart)
                                 .count())
              << std::endl;
    std::cout << std::format("{} Report is available in {}", getDateStamp(),
                             dumpPath)
              << std::endl;
    std::cout << std::format("{} Total time: {}s (collection: {}s)",
                             getDateStamp(),
                             std::chrono::duration_cast<std::chrono::seconds>(
                                 now - startTime)
                                 .count(),
                             collectSeconds)
              << std::endl;
    std::cout << std::format("{} Successfully completed", getDateStamp())
              << std::endl;

    return exitSuccess;
}
