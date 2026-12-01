/*
 * SPDX-FileCopyrightText: Copyright (c) 2021-2024 NVIDIA CORPORATION &
 * AFFILIATES. All rights reserved. SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "dump_manager_system.hpp"
#include "oem_dump_utils.hpp"

#include "dump_utils.hpp"
#ifdef PCORE_DUMP
#include "pcore_dump.hpp"
#endif
#include "xyz/openbmc_project/Common/error.hpp"
#include "xyz/openbmc_project/Dump/Create/error.hpp"

#include <fmt/core.h>
#include <sys/inotify.h>
#include <unistd.h>

#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>
#include <sdeventplus/exception.hpp>
#include <sdeventplus/source/base.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <iostream>
#include <regex>
#include <unordered_map>
namespace phosphor
{
namespace dump
{
namespace system
{

using namespace sdbusplus::xyz::openbmc_project::Common::Error;
using namespace phosphor::logging;

enum class DiagnosticType
{
    SelfTest,
    FPGA,
    EROT,
    ROT,
    SMA,
    LPU,
    NVSwitch,
    NVLinkManagementNIC,
    GPU_SXM,
    NetIR,
    STEL,
    GPUDeviceDiagnostics,
    RetLTSSM,
    RetRegister,
    FirmwareAttributes,
    HardwareCheckout,
    CPLD,
    CPUDiagnosticDump,
    LPUHealth,
    PCoreDump,
    Unknown
};

const std::unordered_map<std::string, DiagnosticType> diagnosticTypeMap = {
    {"SelfTest", DiagnosticType::SelfTest},
    {"FPGA", DiagnosticType::FPGA},
    {"EROT", DiagnosticType::EROT},
    {"ROT", DiagnosticType::ROT},
    {"SMA", DiagnosticType::SMA},
    {"LPU", DiagnosticType::LPU},
    {"Net_NVSwitch", DiagnosticType::NVSwitch},
    {"Net_NVLinkManagementNIC", DiagnosticType::NVLinkManagementNIC},
    {"Net_GPU_SXM", DiagnosticType::GPU_SXM},
    {"NetIR", DiagnosticType::NetIR},
    {"STEL", DiagnosticType::STEL},
    {"GPUDeviceDiagnostics", DiagnosticType::GPUDeviceDiagnostics},
    {"RetLTSSM", DiagnosticType::RetLTSSM},
    {"RetRegister", DiagnosticType::RetRegister},
    {"FirmwareAttributes", DiagnosticType::FirmwareAttributes},
    {"HardwareCheckout", DiagnosticType::HardwareCheckout},
    {"CPLD", DiagnosticType::CPLD},
    {"CPUDiagnosticsData", DiagnosticType::CPUDiagnosticDump},
    {"LPUHealth", DiagnosticType::LPUHealth},
#ifdef PCORE_DUMP
    // Deliberately absent from SYSTEM_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE:
    // PCoreDump is reached through its own Processor action, not through
    // LogService.CollectDiagnosticData.
    {phosphor::dump::pcore::pcoreDiagnosticType, DiagnosticType::PCoreDump},
#endif
};

DiagnosticType getDiagnosticType(const std::string& typeStr)
{
    auto it = diagnosticTypeMap.find(typeStr);
    return it != diagnosticTypeMap.end() ? it->second : DiagnosticType::Unknown;
}

namespace
{

/** Single-line summary of CreateDump params for journal logging. */
std::string formatCreateDumpParamsSummary(
    const phosphor::dump::DumpCreateParams& params)
{
    std::string dbg;
    for (const auto& [k, v] : params)
    {
        dbg += k + "=" + variantAsString(v).value_or("?") + ";";
    }
    return dbg;
}

/** Comma-separated list of dumpInProgress keys for journal logging. */
std::string joinDumpInProgressKeys(const std::set<std::string>& keys)
{
    std::string out;
    for (const auto& k : keys)
    {
        if (!out.empty())
        {
            out += ',';
        }
        out += k;
    }
    return out;
}

/** Monotonic suffix for synthetic progress keys when params are empty. */
std::atomic<uint64_t> g_anonymousProgressSeq{1};

/** Size of the regular files under dir in KB; unreadable files count as 0. */
uintmax_t dirSizeKb(const fs::path& dir)
{
    uintmax_t bytes = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end;
         it.increment(ec))
    {
        std::error_code sizeEc;
        if (!it->is_directory(sizeEc))
        {
            auto fileSize = it->file_size(sizeEc);
            if (!sizeEc)
            {
                bytes += fileSize;
            }
        }
    }
    return bytes / 1024;
}

} // namespace

/** True if any in-progress key matches family or "family:..." scoped prefix. */
bool diagnosticFamilyInProgress(const std::set<std::string>& inProg,
                                const std::string& family)
{
    const std::string prefix = family + ":";
    for (const auto& k : inProg)
    {
        if (k == family)
        {
            return true;
        }
        if (k.size() > prefix.size() && k.starts_with(prefix))
        {
            return true;
        }
    }
    return false;
}

/** Key for dumpInProgress: scoped by DeviceType / DeviceID when applicable so
 *  parallel dumps (e.g. NetIR on GPU_0 vs GPU_1) do not collide. */
std::string buildDumpProgressKey(const phosphor::dump::DumpCreateParams& params)
{
    auto diagnosticTypeStr = lookupCreateParam(params, "DiagnosticType");

    auto scope = lookupCreateParam(params, "DeviceType");
    if (scope.empty())
    {
        scope = lookupCreateParam(params, "DeviceID");
    }

    if (!scope.empty())
    {
        return diagnosticTypeStr + ":" + scope;
    }
    return diagnosticTypeStr;
}

// TODO: Merge system dump with bmc dump to avoid code duplication.

#ifdef PCORE_DUMP
void Manager::validatePCoreDumpRequest(phosphor::dump::DumpCreateParams& params,
                                       const std::string& deviceType)
{
    namespace pcore = phosphor::dump::pcore;
    using INV_ARG =
        xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME;
    using INV_VAL =
        xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE;

    // The CPU is named by the Redfish URI, so it always reaches PDC as
    // DeviceType. There is no defaulting: an unnamed CPU is a bad request.
    if (deviceType.empty())
    {
        log<level::ERR>(
            "PCoreDump: DeviceType is required and must name a CPU package");
        elog<InvalidArgument>(INV_ARG("DeviceType"), INV_VAL(""));
    }

    auto target = pcore::resolveEffecter(bus, deviceType);
    if (!target)
    {
        log<level::ERR>(
            fmt::format(
                "PCoreDump: {} does not resolve to a terminus exposing a PCore "
                "dump effecter",
                deviceType)
                .c_str());
        elog<InvalidArgument>(INV_ARG("DeviceType"),
                              INV_VAL(deviceType.c_str()));
        return;
    }

    // An absent or empty PCoreIds is valid and requests every PCore.
    const auto requested = lookupCreateParam(params, pcore::pcoreIdsKey);
    const auto selectors =
        pcore::parseSelectors(requested, target->minId, target->maxId);
    if (!selectors)
    {
        log<level::ERR>(
            fmt::format(
                "PCoreDump: selector '{}' in PCoreIds='{}' is not a decimal "
                "value within {}..{}",
                *selectors.badToken, requested, target->minId, target->maxId)
                .c_str());
        elog<InvalidArgument>(INV_ARG(pcore::pcoreIdsKey),
                              INV_VAL(selectors.badToken->c_str()));
        return;
    }

    // Hand the collector the de-duplicated list so the request the operator
    // made and the selectors that get triggered cannot drift apart.
    auto normalized = pcore::formatSelectors(selectors.ids);
    log<level::INFO>(
        fmt::format("PCoreDump: {} on {} via {}, requested PCoreIds='{}'",
                    normalized, deviceType, target->path, requested)
            .c_str());
    params[pcore::pcoreIdsKey] = std::move(normalized);
}
#endif // PCORE_DUMP

void Manager::limitDumpEntries()
{
    // Delete dumps only when system dump max limit is configured
#if SYSTEM_DUMP_MAX_LIMIT == 0
    // Do nothing - system dump max limit is not configured
    return;
#else  // #if SYSTEM_DUMP_MAX_LIMIT == 0
    // Delete dumps on reaching allowed entries
    auto totalDumps = entries.size();
    if (totalDumps < SYSTEM_DUMP_MAX_LIMIT)
    {
        // Do nothing - Its within allowed entries
        return;
    }
    // Get the oldest dumps
    size_t excessDumps = totalDumps - (SYSTEM_DUMP_MAX_LIMIT - 1);
    // Delete the oldest dumps
    auto d = entries.begin();
    while (d != entries.end() && excessDumps != 0U)
    {
        auto& entry = d->second;
        d++;
        entry->delete_();
        --excessDumps;
    }

    return;
#endif // #if SYSTEM_DUMP_MAX_LIMIT == 0
}

sdbusplus::message::object_path Manager::createDump(
    phosphor::dump::DumpCreateParams params)
{
    // Limit dumps to max allowed entries
    limitDumpEntries();

    auto diagnosticTypeStr = lookupCreateParam(params, "DiagnosticType");
    auto diagnosticType = getDiagnosticType(diagnosticTypeStr);
    std::string progressKey = buildDumpProgressKey(params);
    if (progressKey.empty())
    {
        if (params.empty())
        {
            const auto n = g_anonymousProgressSeq.fetch_add(1);
            progressKey = fmt::format("_anon_{}", n);
            log<level::INFO>(
                fmt::format(
                    "CreateDump: built synthetic progressKey {} for empty "
                    "AdditionalData",
                    progressKey)
                    .c_str());
        }
        else
        {
            log<level::ERR>(
                "CreateDump: AdditionalData has keys but string values are "
                "empty — common cause is incorrect busctl dict syntax. Use the "
                "variant payload type directly per field, e.g. "
                "'a{sv}' 2 DiagnosticType s NetIR DeviceType s GPU_0 "
                "(do not use 'DiagnosticType v s NetIR'; the extra 'v' breaks "
                "decoding and yields empty strings). See systemd busctl(1) "
                "a{sv} examples.");
            using InvalidArgument =
                sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument;
            using INV_ARG =
                xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME;
            using INV_VAL =
                xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE;
            elog<InvalidArgument>(
                INV_ARG("AdditionalData"),
                INV_VAL(
                    "Empty strings in dict; fix busctl encoding (journal has "
                    "details)"));
        }
    }
    const std::string dtRaw = lookupCreateParam(params, "DeviceType");
    const std::string didRaw = lookupCreateParam(params, "DeviceID");
    std::string diagScope = dtRaw;
    if (diagScope.empty())
    {
        diagScope = didRaw;
    }

    log<level::INFO>(
        fmt::format(
            "CreateDump: diagnosticTypeStr={}, progressKey={}, "
            "raw_DeviceType={}, raw_DeviceID={}, deviceScope={}, "
            "dumpInProgress_before=[{}] size={}, duplicate_progressKey_blocked={}, "
            "params=[{}]",
            diagnosticTypeStr, progressKey, dtRaw, didRaw, diagScope,
            joinDumpInProgressKeys(Manager::dumpInProgress),
            Manager::dumpInProgress.size(),
            Manager::dumpInProgress.contains(progressKey) ? "yes" : "no",
            formatCreateDumpParamsSummary(params))
            .c_str());

#ifdef PCORE_DUMP
    // Validate before the busy gate: a malformed request should read back as
    // the parameter error it is, not as "another collection is running".
    if (diagnosticType == DiagnosticType::PCoreDump)
    {
        validatePCoreDumpRequest(params, dtRaw);
    }
#endif

    if (diagnosticType == DiagnosticType::NetIR &&
        progressKey.find(':') == std::string::npos)
    {
        log<level::WARNING>(
            fmt::format(
                "NetIR progress key has no device suffix (parallel dumps disabled "
                "until DeviceType/DeviceID reach the service); params: {}",
                formatCreateDumpParamsSummary(params))
                .c_str());
    }

    // Check whether there is same dump already running
    // Also ensure RetLTSSM and RetRegister will not run at the same time
    if ((Manager::dumpInProgress.contains(progressKey)) ||
        (Manager::dumpInProgress.contains("RetLTSSM") &&
         diagnosticType == DiagnosticType::RetRegister) ||
        (Manager::dumpInProgress.contains("RetRegister") &&
         diagnosticType == DiagnosticType::RetLTSSM))
    {
        elog<Unavailable>();
    }

    // Ensure NetIR and GPUDeviceDiagnostics will not run at the same time
    if ((diagnosticFamilyInProgress(Manager::dumpInProgress, "NetIR") &&
         diagnosticType == DiagnosticType::GPUDeviceDiagnostics) ||
        (diagnosticFamilyInProgress(Manager::dumpInProgress,
                                    "GPUDeviceDiagnostics") &&
         diagnosticType == DiagnosticType::NetIR))
    {
        elog<Unavailable>();
    }

    // Ensure Net_GPU_SXM and GPUDeviceDiagnostics will not run at the same time
    if ((diagnosticFamilyInProgress(Manager::dumpInProgress, "Net_GPU_SXM") &&
         diagnosticType == DiagnosticType::GPUDeviceDiagnostics) ||
        (diagnosticFamilyInProgress(Manager::dumpInProgress,
                                    "GPUDeviceDiagnostics") &&
         diagnosticType == DiagnosticType::GPU_SXM))
    {
        elog<Unavailable>();
    }

    // Ensure HardwareCheckout and FirmwareAttributes do not run together
    if ((diagnosticFamilyInProgress(Manager::dumpInProgress,
                                    "HardwareCheckout") &&
         diagnosticType == DiagnosticType::FirmwareAttributes) ||
        (diagnosticFamilyInProgress(Manager::dumpInProgress,
                                    "FirmwareAttributes") &&
         diagnosticType == DiagnosticType::HardwareCheckout))
    {
        elog<Unavailable>();
    }

    auto id = captureDump(params, progressKey);

    // Entry Object path.
    auto objPath = fs::path(baseEntryPath) / std::to_string(id);

    try
    {
        // Get the originator id and type from params
        std::string originatorId;
        originatorTypes originatorType;

        phosphor::dump::extractOriginatorProperties(params, originatorId,
                                                    originatorType);
        std::time_t timeStamp = std::time(nullptr);
        entries.insert(std::make_pair(
            id, std::make_unique<system::Entry>(
                    bus, objPath.c_str(), id, timeStamp, 0, std::string(),
                    phosphor::dump::OperationStatus::InProgress, originatorId,
                    originatorType, *this, diagnosticTypeStr, progressKey)));
    }
    catch (const std::invalid_argument& e)
    {
        log<level::ERR>(e.what());
        log<level::ERR>("Error in creating system dump entry",
                        entry("OBJECTPATH=%s", objPath.c_str()),
                        entry("ID=%d", id));
        elog<InternalFailure>();
    }

    return objPath.string();
}

// captureDump helper functions
// NOLINTBEGIN
// Helper function to build and execute dump command
uint32_t executeDumpCommand(
    const std::string& binPath, const std::string& dumpId,
    const std::string& dumpPath,
    const std::vector<std::pair<std::string, std::string>>& options,
    const std::string& errorMsg)
{
    std::vector<char*> arg_v;

    // Add binary path
    arg_v.push_back(const_cast<char*>(binPath.c_str()));

    // Add path and id options which are common to dumps
    arg_v.push_back(const_cast<char*>("-p"));
    arg_v.push_back(const_cast<char*>(dumpPath.c_str()));
    arg_v.push_back(const_cast<char*>("-i"));
    arg_v.push_back(const_cast<char*>(dumpId.c_str()));

    // Add additional options
    for (const auto& opt : options)
    {
        arg_v.push_back(const_cast<char*>(opt.first.c_str()));
        if (!opt.second.empty())
        {
            arg_v.push_back(const_cast<char*>(opt.second.c_str()));
        }
    }

    arg_v.push_back(nullptr);
    execv(arg_v[0], &arg_v[0]);

    // If we get here, execution failed
    auto error = errno;
    log<level::ERR>(errorMsg.c_str(), entry("ERRNO=%d", error));
    _exit(EXIT_FAILURE);
}

uint32_t executeDreport(const std::string& dumpType, const std::string& dumpId,
                        const std::string& dumpPath, const size_t size,
                        const std::array<std::string, 3>& addArgs)
{
    std::vector<std::pair<std::string, std::string>> options = {
        {"-d", dumpPath},
        {"-s", std::to_string(size)},
        {"-q", ""},
        {"-v", ""},
        {"-t", dumpType}};

    // Add additional arguments
    for (const auto& arg : addArgs)
    {
        if (!arg.empty())
        {
            options.push_back({"-a", arg});
        }
    }

    return executeDumpCommand(
        "/usr/bin/dreport", dumpId, dumpPath, options,
        "System dump: Error occurred during dreport function execution");
}

uint32_t selfTest(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        SELFTEST_BIN_PATH, dumpId, dumpPath, {{"-v", ""}},
        "System dump: Error occurred during self test execution");
}

uint32_t fpgaRegDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        FPGA_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during FPGA register dump execution");
}

uint32_t lpuHealthDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        LPU_HEALTH_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during LPU health dump execution");
}

uint32_t smaRegDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        SMA_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during SMA register dump execution");
}

uint32_t lpuLogDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        LPU_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during LPU log dump execution");
}

uint32_t nsmDump(const std::string& dumpId, const std::string& dumpPath,
                 const std::string& tempPath, const std::string& targetDevice,
                 const std::string& dumpType)
{
    return executeDumpCommand(
        NSM_DUMP_BIN_PATH, dumpId, dumpPath,
        {{"-t", tempPath}, {"-d", targetDevice}, {"-o", dumpType}},
        "System dump: Error occurred during nsmDump function execution");
}

uint32_t erotDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        EROT_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during EROT dump execution");
}

uint32_t retimerLtssmDump(const std::string& dumpId,
                          const std::string& dumpPath,
                          const std::string& vendorId)
{
    // Construct additional options for Retimer Ltssm Dump
    std::vector<std::pair<std::string, std::string>> options;
    if (!vendorId.empty())
    {
        options.push_back({"-v", vendorId});
    }

    return executeDumpCommand(
        RETIMER_LTSSM_DUMP_BIN_PATH, dumpId, dumpPath, options,
        "System dump: Error occurred during retimerLtssmDump function execution");
}

uint32_t retimerRegisterDump(
    const std::string& dumpId, const std::string& dumpPath,
    const std::string& retimer_address, const std::string& vendorId)
{
    // Construct additional options for Retimer Register Dump
    std::vector<std::pair<std::string, std::string>> options;
    if (!retimer_address.empty())
    {
        options.push_back({"-a", retimer_address});
    }
    if (!vendorId.empty())
    {
        options.push_back({"-v", vendorId});
    }

    return executeDumpCommand(
        RETIMER_REGISTER_DUMP_BIN_PATH, dumpId, dumpPath, options,
        "System dump: Error occurred during retimerRegisterDump function execution");
}

uint32_t fwAttrsDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        FWATTRS_DUMP_BIN_PATH, dumpId, dumpPath, {{"-v", ""}},
        "System dump: Error occurred during firmware attributes dump execution");
}

uint32_t hwCheckoutDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        HWCHECKOUT_DUMP_BIN_PATH, dumpId, dumpPath, {{"-v", ""}},
        "System dump: Error occurred during hardware checkout dump execution");
}

uint32_t cpldRegDump(const std::string& dumpId, const std::string& dumpPath)
{
    return executeDumpCommand(
        CPLD_DUMP_BIN_PATH, dumpId, dumpPath, {},
        "System dump: Error occurred during CPLD register dump execution");
}

uint32_t cpuDiagnosticDump(const std::string& dumpId,
                           const std::string& dumpPath,
                           const std::string& tempPath,
                           const std::string& deviceType)
{
    return executeDumpCommand(
        CPU_DIAGNOSTIC_DUMP_BIN_PATH, dumpId, dumpPath,
        {{"-t", tempPath}, {"-d", deviceType}},
        "System dump: Error occurred during CPU diagnostic dump execution");
}

#ifdef PCORE_DUMP
uint32_t pcoreDump(const std::string& dumpId, const std::string& dumpPath,
                   const std::string& tempPath, const std::string& deviceType,
                   const std::string& selectors)
{
    // -T is the authoritative per-selector timeout. pldmd holds no timer of
    // its own, so this is the single collection SLA for the request.
    return executeDumpCommand(
        PCORE_DUMP_BIN_PATH, dumpId, dumpPath,
        {{"-t", tempPath},
         {"-d", deviceType},
         {"-m", ""},
         {"-c", selectors},
         {"-T", std::to_string(PCORE_DUMP_COLLECTION_TIMEOUT)}},
        "System dump: Error occurred during PCore dump execution");
}
#endif // PCORE_DUMP

// NOLINTEND
uint32_t Manager::captureDump(phosphor::dump::DumpCreateParams params,
                              const std::string& progressKey)
{
    // check if minimum required space is available on destination partition
    std::error_code ec{};
    fs::path partitionPath(dumpDir);

#if (JFFS_SPACE_CALC_INACCURACY_OFFSET_WORKAROUND_PERCENT > 0)
    /* jffs2 space available problem is worked around by substracting 2%
       of capacity from currently available space, eg. 200M - 4M = 196M
       it solves problem of failed dump when user request it close to space
       limit so instead if silently failing the task user receives appropriate
       message. Test it yourself - fill up the partition until 'no space left'
       message appears, check `df -T` for available space, if there seems to be
       at least 1% space available then you just reproduced the issue*/
    uintmax_t offset = (fs::space(partitionPath, ec).capacity *
                        JFFS_SPACE_CALC_INACCURACY_OFFSET_WORKAROUND_PERCENT) /
                       100;
    uintmax_t spaceAvailable = fs::space(partitionPath, ec).available;
    uintmax_t sizeLeftKb = 0;
    if (spaceAvailable >= offset)
    {
        sizeLeftKb = (spaceAvailable - offset) / 1024;
    }
#else
    uintmax_t sizeLeftKb = fs::space(partitionPath, ec).available / 1024;
#endif
    uintmax_t reqSizeKb = SYSTEM_DUMP_MIN_SPACE_REQD;

    if (ec.value() != 0)
    {
        log<level::ERR>("Failed to check available space");
        elog<InternalFailure>();
    }

    if (sizeLeftKb < reqSizeKb)
    {
        log<level::ERR>(
            "Not enough space available to create system dump",
            entry("REQ_KB=%d", static_cast<unsigned int>(reqSizeKb)),
            entry("LEFT_KB=%d", static_cast<unsigned int>(sizeLeftKb)));
        using QuotaExceeded =
            sdbusplus::xyz::openbmc_project::Dump::Create::Error::QuotaExceeded;
        using Reason =
            xyz::openbmc_project::Dump::Create::QuotaExceeded::REASON;
        elog<QuotaExceeded>(Reason("Not enough space: Delete old dumps"));
    }

    // Get Dump size.
    auto size = getAllowedSize();

    auto diagnosticTypeStr = lookupCreateParam(params, "DiagnosticType");
    std::string deviceType = lookupCreateParam(params, "DeviceType");
    std::string deviceID = lookupCreateParam(params, "DeviceID");
    params.erase("DiagnosticType");
    params.erase("DeviceID");
    params.erase("DeviceType");

#ifdef PCORE_DUMP
    // Consumed as an explicit collector argument below, so it must not reach
    // the residual-argument loop (D1, D11).
    std::string pcoreSelectors =
        lookupCreateParam(params, phosphor::dump::pcore::pcoreIdsKey);
    params.erase(phosphor::dump::pcore::pcoreIdsKey);
#endif

    // The Originator keys are consumed by extractOriginatorProperties when the
    // entry is built. Leaving them here makes the residual-argument loop log
    // them as unknown arguments on every single dump (D11).
    {
        using CreateParametersXYZ = sdbusplus::xyz::openbmc_project::Dump::
            server::Create::CreateParameters;
        using CreateIfaceXYZ =
            sdbusplus::xyz::openbmc_project::Dump::server::Create;
        params.erase(CreateIfaceXYZ::convertCreateParametersToString(
            CreateParametersXYZ::OriginatorId));
        params.erase(CreateIfaceXYZ::convertCreateParametersToString(
            CreateParametersXYZ::OriginatorType));
    }

    auto diagnosticType = getDiagnosticType(diagnosticTypeStr);

    if (!diagnosticTypeStr.empty() && diagnosticType == DiagnosticType::Unknown)
    {
        log<level::ERR>("Unrecognized DiagnosticType option",
                        entry("DIAG_TYPE=%s", diagnosticTypeStr.c_str()));
        using INV_ARG =
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME;
        using INV_VAL =
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE;
        elog<InvalidArgument>(INV_ARG("DiagnosticType"),
                              INV_VAL(diagnosticTypeStr.c_str()));
    }

#ifdef FAULTLOG_DUMP_EXTENSION
    if (diagnosticType == DiagnosticType::SelfTest)
    {
        log<level::ERR>("Unsupported DiagnosticType option",
                        entry("DIAG_TYPE=%s", diagnosticTypeStr.c_str()));
        using INV_ARG =
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME;
        using INV_VAL =
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE;
        elog<InvalidArgument>(INV_ARG("DiagnosticType"),
                              INV_VAL(diagnosticTypeStr.c_str()));
    }
#endif

    log<level::INFO>(
        fmt::format("Capturing system dump: diagnosticType={}, progressKey={}, "
                    "deviceType_resolved={}, deviceID_resolved={}",
                    diagnosticTypeStr, progressKey, deviceType, deviceID)
            .c_str());

#ifdef RETIMER_DEBUG_MODE
    if (diagnosticType == DiagnosticType::RetLTSSM)
    {
        retimerState.debugMode(true);
    }
#endif

    Manager::dumpInProgress.insert(progressKey);
    log<level::INFO>(
        fmt::format(
            "Capturing system dump: dumpInProgress inserted key={}, keys_now=[{}] size={}",
            progressKey, joinDumpInProgressKeys(Manager::dumpInProgress),
            Manager::dumpInProgress.size())
            .c_str());

    pid_t pid = fork();

    if (pid == 0)
    {
        fs::path dumpPath(dumpDir);
        auto id = std::to_string(lastEntryId + 1);
        dumpPath /= id;

        // Construct additional arguments from params
        std::array<std::string, 3> addArgs;
        // Fix additional arguments order 'bf_ip', 'bf_username', 'bf_password'
        for (const auto& param : params)
        {
            // A uint64_t variant here used to abort the forked child with
            // bad_variant_access before it ever reached execv (D1).
            auto value = variantAsString(param.second);
            if (!value)
            {
                log<level::ERR>(
                    "System dump: Unsupported additional argument type",
                    entry("KEY=%s", param.first.c_str()));
                continue;
            }
            auto kvPair = param.first + "=" + *value;
            if (param.first == "bf_ip")
            {
                addArgs[0] = kvPair;
            }
            else if (param.first == "bf_username")
            {
                addArgs[1] = kvPair;
            }
            else if (param.first == "bf_password")
            {
                addArgs[2] = kvPair;
            }
            else
            {
                log<level::ERR>("System dump: Unknown additional arguments");
            }
        }

        switch (diagnosticType)
        {
            case DiagnosticType::Unknown:
                executeDreport("system", id, dumpPath, size, addArgs);
                break;
            case DiagnosticType::SelfTest:
                selfTest(id, dumpPath);
                break;
            case DiagnosticType::FPGA:
                fpgaRegDump(id, dumpPath);
                break;
            case DiagnosticType::SMA:
                smaRegDump(id, dumpPath);
                break;
            case DiagnosticType::LPU:
                lpuLogDump(id, dumpPath);
                break;
            case DiagnosticType::EROT:
            case DiagnosticType::ROT:
                erotDump(id, dumpPath);
                break;
            case DiagnosticType::NVSwitch:
            case DiagnosticType::NVLinkManagementNIC:
            case DiagnosticType::GPU_SXM:
                if (deviceID.empty())
                {
                    log<level::ERR>("System dump: missing DeviceID parameter");
                    elog<InternalFailure>();
                }
                else
                {
                    diagnosticTypeStr =
                        diagnosticTypeStr.erase(0, 4) + "_" + deviceID;
                    nsmDump(id, dumpPath, NSM_DUMP_TEMP_PATH, diagnosticTypeStr,
                            "Network");
                }
                break;
            case DiagnosticType::NetIR:
                if (deviceType.empty())
                {
                    log<level::ERR>(
                        "System dump: missing DeviceType parameter");
                    elog<InternalFailure>();
                }
                else
                {
                    nsmDump(id, dumpPath, NSM_DUMP_TEMP_PATH, deviceType,
                            "Network");
                }
                break;
            case DiagnosticType::STEL:
                executeDumpCommand(
                    STEL_DUMP_BIN_PATH, id, dumpPath, {},
                    "System dump: failed to execute the STEL export tool");
                break;
            case DiagnosticType::GPUDeviceDiagnostics:
                if (deviceType.empty())
                {
                    log<level::ERR>(
                        "System dump: missing DeviceType parameter");
                    elog<InternalFailure>();
                }
                else
                {
                    nsmDump(id, dumpPath, NSM_DUMP_TEMP_PATH, deviceType,
                            "Diagnostics");
                }
                break;
#ifdef RETIMER_DEBUG_MODE
            case DiagnosticType::RetLTSSM:
                retimerLtssmDump(id, dumpPath, retimerState.getVendorId());
                break;
            case DiagnosticType::RetRegister:
            {
                std::string retimer_address =
                    std::get<std::string>(params["Address"]);
                retimerRegisterDump(id, dumpPath, retimer_address,
                                    retimerState.getVendorId());
                break;
            }
#endif
            case DiagnosticType::FirmwareAttributes:
                fwAttrsDump(id, dumpPath);
                break;
            case DiagnosticType::HardwareCheckout:
                hwCheckoutDump(id, dumpPath);
                break;
            case DiagnosticType::CPLD:
                cpldRegDump(id, dumpPath);
                break;
            case DiagnosticType::LPUHealth:
                lpuHealthDump(id, dumpPath);
                break;
            case DiagnosticType::CPUDiagnosticDump:
                if (deviceType.empty())
                {
                    log<level::ERR>(
                        "System dump: missing DeviceType parameter for CPUDiagnosticsData");
                    elog<InternalFailure>();
                }
                else
                {
                    cpuDiagnosticDump(id, dumpPath,
                                      CPU_DIAGNOSTIC_DUMP_TEMP_PATH,
                                      deviceType);
                }
                break;
#ifdef PCORE_DUMP
            case DiagnosticType::PCoreDump:
                // createDump resolved the CPU and normalised the selector
                // list, so both are known good by the time the child runs.
                pcoreDump(id, dumpPath, CPU_DIAGNOSTIC_DUMP_TEMP_PATH,
                          deviceType, pcoreSelectors);
                break;
#endif
            default:
                log<level::ERR>("System dump: Invalid DiagnosticType");
                elog<InternalFailure>();
        }
    }
    else if (pid > 0)
    {
        auto entryId = lastEntryId + 1;
        Child::Callback callback = [this, pid, entryId, diagnosticTypeStr,
                                    progressKey](Child&, const siginfo_t* si) {
            if (si->si_status != 0)
            {
                std::string msg =
                    "Dump process failed: (signo)" +
                    std::to_string(si->si_signo) + "; (code)" +
                    std::to_string(si->si_code) + "; (errno)" +
                    std::to_string(si->si_errno) + "; (pid)" +
                    std::to_string(si->si_pid) + "; (status)" +
                    std::to_string(si->si_status);
                log<level::ERR>(msg.c_str());
                this->createDumpFailed(static_cast<int>(entryId));

#ifdef RETIMER_DEBUG_MODE
                // Disable retimer debug mode if RetLTSSM dump failed
                if (diagnosticTypeStr == "RetLTSSM")
                {
                    retimerState.debugMode(false);
                }
#endif
            }

            this->childPtrMap.erase(pid);
            // Remove dumpType from dumpInProgress when dump ends
            Manager::dumpInProgress.erase(progressKey);
            log<level::INFO>(
                fmt::format(
                    "Erasing system dump: dumpInProgress removed key={}, "
                    "keys_now=[{}] size={}",
                    progressKey,
                    joinDumpInProgressKeys(Manager::dumpInProgress),
                    Manager::dumpInProgress.size())
                    .c_str());
        };

        try
        {
            childPtrMap.emplace(pid,
                                std::make_unique<Child>(eventLoop.get(), pid,
                                                        WEXITED | WSTOPPED,
                                                        std::move(callback)));
        }
        catch (const sdeventplus::SdEventError& ex)
        {
            // Failed to add to event loop
            log<level::ERR>(
                fmt::format(
                    "Error occurred during the sdeventplus::source::Child "
                    "creation ex({})",
                    ex.what())
                    .c_str());
            // Remove dumpType from dumpInProgress
            Manager::dumpInProgress.erase(progressKey);
            log<level::INFO>(
                fmt::format(
                    "Erasing system dump: when failed to add to event loop, dumpInProgress removed key={}, "
                    "keys_now=[{}]",
                    progressKey,
                    joinDumpInProgressKeys(Manager::dumpInProgress))
                    .c_str());
            elog<InternalFailure>();
        }
    }
    else
    {
        auto error = errno;
        log<level::ERR>("System dump: Error occurred during fork",
                        entry("ERRNO=%d", error));
        Manager::dumpInProgress.erase(progressKey);
        log<level::INFO>(
            fmt::format(
                "Erasing system dump: when error occurred during fork, dumpInProgress removed key={}, "
                "keys_now=[{}]",
                progressKey, joinDumpInProgressKeys(Manager::dumpInProgress))
                .c_str());
        elog<InternalFailure>();
    }

    return ++lastEntryId;
}

void Manager::createEntry(const fs::path& file)
{
    // Dump File Name format obmcdump_ID_EPOCHTIME.EXT
    static constexpr auto ID_POS = 1;
    static constexpr auto EPOCHTIME_POS = 2;
    std::regex file_regex("obmcdump_([0-9]+)_([0-9]+)\\.([a-zA-Z0-9]+)");

    std::smatch match;
    std::string name = file.filename();

    if (!((std::regex_search(name, match, file_regex)) && (match.size() > 0)))
    {
        log<level::ERR>("System dump: Invalid Dump file name",
                        entry("FILENAME=%s", file.filename().c_str()));
        return;
    }

    auto idString = match[ID_POS];
    uint64_t timestamp = stoull(match[EPOCHTIME_POS]) * 1000 * 1000;

    auto id = stoul(idString);

    // A collector can unlink an archive it has just failed to finish writing,
    // so the file behind an already-queued IN_CLOSE_WRITE may be gone by the
    // time it is handled. The throwing file_size overload would unwind out of
    // Watch::callback, which sd_event invokes from a C frame, and terminate
    // the daemon.
    std::error_code sizeEc;
    const auto fileSize = fs::file_size(file, sizeEc);
    if (sizeEc)
    {
        log<level::ERR>(
            "System dump: archive vanished before it could be recorded",
            entry("FILENAME=%s", file.c_str()),
            entry("ERROR=%s", sizeEc.message().c_str()));
        return;
    }

    // If there is an existing entry update it and return.
    auto dumpEntry = entries.find(id);
    if (dumpEntry != entries.end())
    {
        auto entryPtr = dynamic_cast<phosphor::dump::system::Entry*>(
            dumpEntry->second.get());
        if (entryPtr != nullptr)
        {
            entryPtr->update(timestamp, fileSize, file);
#ifdef RETIMER_DEBUG_MODE
            auto dumpType = entryPtr->getDumpType();
            if (dumpType == "RetLTSSM")
            {
                retimerState.debugMode(false);
            }
#endif
            const auto& key = entryPtr->getDumpInProgressKey();
            Manager::dumpInProgress.erase(key);
            log<level::INFO>(
                fmt::format(
                    "Erasing system dump: dumpInProgress removed key={}, "
                    "keys_now=[{}]",
                    key, joinDumpInProgressKeys(Manager::dumpInProgress))
                    .c_str());

            return;
        }
    }

    // Entry Object path.
    auto objPath = fs::path(baseEntryPath) / std::to_string(id);

    try
    {
        // Get the originator id and type from params
        std::string originatorId;
        originatorTypes originatorType;

        entries.insert(std::make_pair(
            id, std::make_unique<system::Entry>(
                    bus, objPath.c_str(), id, timestamp, fileSize, file,
                    phosphor::dump::OperationStatus::Completed, originatorId,
                    originatorType, *this)));
    }
    catch (const std::invalid_argument& e)
    {
        log<level::ERR>(e.what());
        log<level::ERR>("Error in creating system dump entry",
                        entry("OBJECTPATH=%s", objPath.c_str()),
                        entry("ID=%d", id), entry("TIMESTAMP=%ull", timestamp),
                        entry("SIZE=%d", fileSize),
                        entry("FILENAME=%s", file.c_str()));
    }
}

void Manager::clearDumpInProgress(const std::string& key)
{
    if (Manager::dumpInProgress.erase(key) == 0)
    {
        return;
    }

    log<level::INFO>(
        fmt::format("Erasing system dump: dumpInProgress removed key={}, "
                    "keys_now=[{}] size={}",
                    key, joinDumpInProgressKeys(Manager::dumpInProgress),
                    Manager::dumpInProgress.size())
            .c_str());
}

void Manager::watchCallback(const UserMap& fileInfo)
{
    for (const auto& [path, event] : fileInfo)
    {
        // Dot-prefixed names are collector staging files, never dumps. A
        // collector that wants its archive to appear atomically has to write
        // it somewhere before it is complete, and this directory is the only
        // place it can do that on the dump filesystem. Such a file must be
        // ignored outright rather than merely skipped by name matching:
        // createEntry uses regex_search, so the obmcdump_<id>_<epoch>
        // substring inside a staging name would create an entry pointing at a
        // partial archive, and removeWatch below would drop this directory's
        // watch before the completed archive ever arrived.
        if (path.filename().string().starts_with('.'))
        {
            continue;
        }

        // For any new dump file create dump entry object and inotify watch.
        // A collector that publishes its archive atomically renames it into
        // place, which reports IN_MOVED_TO and never IN_CLOSE_WRITE (D2).
        if (event == IN_CLOSE_WRITE || event == IN_MOVED_TO)
        {
            if (!std::filesystem::is_directory(path))
            {
                // Don't require filename to be passed, as the path
                // of dump directory is stored in the childWatchMap
                removeWatch(path.parent_path());
                // dump file is written now create D-Bus entry
                createEntry(path);
            }
            else
            {
                removeWatch(path);
            }
        }
        // Start inotify watch on newly created directory.
        else if (event == IN_CREATE && fs::is_directory(path))
        {
            auto watchObj = std::make_unique<Watch>(
                eventLoop, IN_NONBLOCK, IN_CLOSE_WRITE | IN_MOVED_TO, EPOLLIN,
                path,
                std::bind(std::mem_fn(&Manager::watchCallback), this,
                          std::placeholders::_1));

            childWatchMap.emplace(path, std::move(watchObj));
        }
    }
}

void Manager::removeWatch(const fs::path& path)
{
    // Delete Watch entry from map.
    childWatchMap.erase(path);
}

void Manager::restore()
{
    // Leftover nsm-dump-tool staging from reboot or dump-manager restart.
    for (const char* sub : {"NetIR_dump", "Diagnostics_dump"})
    {
        const fs::path root = fs::path(NSM_DUMP_TEMP_PATH) / sub;
        std::error_code ec;
        fs::remove_all(root, ec);
        if (ec)
        {
            log<level::ERR>(fmt::format("Failed to remove staging {}: {}",
                                        root.string(), ec.message())
                                .c_str());
        }
    }

    fs::path dir(dumpDir);
    if (!fs::exists(dir) || fs::is_empty(dir))
    {
        return;
    }

    // Dump file path: <DUMP_PATH>/<id>/<filename>
    for (const auto& p : fs::directory_iterator(dir))
    {
        auto idStr = p.path().filename().string();

        // Consider only directory's with dump id as name.
        // Note: As per design one file per directory.
        if (fs::is_directory(p.path()) &&
            std::all_of(idStr.begin(), idStr.end(), ::isdigit))
        {
            lastEntryId =
                std::max(lastEntryId, static_cast<uint32_t>(std::stoul(idStr)));
            // Skip dot-prefixed staging files: a power cut between tar and the
            // publishing rename leaves one behind, and this takes whichever
            // entry the iterator yields first.
            auto fileIt = std::find_if(
                fs::directory_iterator(p.path()), fs::directory_iterator{},
                [](const auto& f) {
                    return !f.path().filename().string().starts_with('.');
                });
            // Create dump entry d-bus object.
            if (fileIt != fs::directory_iterator{})
            {
                createEntry(fileIt->path());
            }
        }
    }
}

size_t Manager::getAllowedSize()
{
    using namespace sdbusplus::xyz::openbmc_project::Dump::Create::Error;
    using Reason = xyz::openbmc_project::Dump::Create::QuotaExceeded::REASON;

    auto usedKb = dirSizeKb(dumpDir);

#ifdef SYSTEM_DUMP_AUTO_WRAP
    static_assert(SYSTEM_DUMP_TOTAL_SIZE >= SYSTEM_DUMP_MIN_SPACE_REQD);
    constexpr uintmax_t budgetKb =
        SYSTEM_DUMP_TOTAL_SIZE - SYSTEM_DUMP_MIN_SPACE_REQD;

    if (usedKb > budgetKb)
    {
        // Entries are keyed by increasing id, so begin() is the oldest dump.
        for (auto it = entries.begin();
             usedKb > budgetKb && it != entries.end();)
        {
            auto& entry = *it->second;
            // delete_() erases the entry from the map, so step past it first.
            ++it;
            // Its collector is still writing and it holds the dumpInProgress
            // gate.
            if (entry.status() == OperationStatus::InProgress)
            {
                continue;
            }
            auto id = entry.getDumpId();
            entry.delete_();
            // A failed entry has no file, so delete_() leaves its directory.
            std::error_code ec;
            fs::remove_all(fs::path(dumpDir) / std::to_string(id), ec);

            auto nowKb = dirSizeKb(dumpDir);
            log<level::INFO>(
                fmt::format("System dump quota: deleted dump {} to free {} KB, "
                            "{} KB used of {} KB budget",
                            id, usedKb > nowKb ? usedKb - nowKb : 0, nowKb,
                            budgetKb)
                    .c_str());
            usedKb = nowKb;
        }

        if (usedKb > budgetKb)
        {
            log<level::ERR>(
                fmt::format(
                    "System dump quota: {} KB used of {} KB budget with no "
                    "finished dump left to delete; the rest is in-progress "
                    "dumps or files not owned by any entry",
                    usedKb, budgetKb)
                    .c_str());
        }
    }
#endif // SYSTEM_DUMP_AUTO_WRAP

    auto size = static_cast<size_t>(usedKb);
    size = (size > SYSTEM_DUMP_TOTAL_SIZE ? 0 : SYSTEM_DUMP_TOTAL_SIZE - size);

    if (size < SYSTEM_DUMP_MIN_SPACE_REQD)
    {
        // Reached to maximum limit
        elog<QuotaExceeded>(Reason("Not enough space: Delete old dumps"));
    }

    return std::min(size, static_cast<size_t>(SYSTEM_DUMP_MAX_SIZE));
}

} // namespace system
} // namespace dump
} // namespace phosphor
