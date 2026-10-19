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

#include "oem_dump_utils.hpp"

#include "xyz/openbmc_project/Common/error.hpp"
#include "xyz/openbmc_project/Dump/Create/common.hpp"

#include <phosphor-logging/elog-errors.hpp>
#include <phosphor-logging/elog.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace phosphor
{
namespace dump
{

using MapperGetSubTreeResponse =
    std::map<std::string, std::map<std::string, std::vector<std::string>>>;

std::vector<std::string> splitString(const std::string& str, char delimiter)
{
    std::vector<std::string> tokens;
    std::string token;
    std::istringstream tokenStream(str);

    while (std::getline(tokenStream, token, delimiter))
    {
        // Remove leading and trailing whitespace
        token.erase(0, token.find_first_not_of(' '));
        token.erase(token.find_last_not_of(' ') + 1);
        if (!token.empty())
        {
            tokens.push_back(token);
        }
    }
    return tokens;
}

std::optional<std::string> variantAsString(
    const phosphor::dump::DumpCreateParams::mapped_type& v)
{
    if (const auto* p = std::get_if<std::string>(&v))
    {
        return *p;
    }
    if (const auto* p = std::get_if<uint64_t>(&v))
    {
        return std::to_string(*p);
    }
    return std::nullopt;
}

std::string lookupCreateParam(const phosphor::dump::DumpCreateParams& params,
                              std::string_view key)
{
    auto it = params.find(std::string(key));
    if (it == params.end())
    {
        return {};
    }
    auto s = variantAsString(it->second);
    if (s && !s->empty())
    {
        return *s;
    }
    return {};
}

void OEMTypeAllowableValuesIf::populateDebugInfoDumpTypes(
    sdbusplus::server::com::nvidia::dump::AllowableValues& iface)
{
    auto& conn = AsioConnection::getAsioConnection();
    if (!conn)
    {
        lg2::error("Failed to get D-Bus connection");
        return;
    }

    conn->async_method_call(
        [conn, &iface](const boost::system::error_code& ec,
                       const MapperGetSubTreeResponse& mapperResponse) {
            if (ec)
            {
                lg2::error(
                    "Failed to get subtree from '{IFACE}' interface: ERROR={ERROR}",
                    "IFACE", DEBUG_INFO_INTERFACE, "ERROR", ec.message());
                return;
            }

            for (const auto& [path, serviceMap] : mapperResponse)
            {
                if (serviceMap.empty())
                {
                    continue;
                }

                for (const auto& [service, interfaces] : serviceMap)
                {
                    conn->async_method_call(
                        [service, path,
                         &iface](const boost::system::error_code& ec2,
                                 const std::variant<std::string>& value) {
                            if (ec2)
                            {
                                lg2::error(
                                    "Failed to get 'SupportedDumpType' property in '{IFACE}' interface: "
                                    "PATH={PATH}; SERVICE={SERVICE}; ERROR={ERROR}",
                                    "IFACE", DEBUG_INFO_INTERFACE, "PATH",
                                    path.c_str(), "SERVICE", service.c_str(),
                                    "ERROR", ec2.message());
                                return;
                            }

                            if (std::holds_alternative<std::string>(value))
                            {
                                std::string dumpType =
                                    std::get<std::string>(value);
                                auto dumpDebugInfoName =
                                    nsm::deviceSelectorFromPath(path);

                                if (auto it =
                                        debugInfoDumpTypeMapping.find(dumpType);
                                    it != debugInfoDumpTypeMapping.end())
                                {
                                    try
                                    {
                                        // Get the DiagnosticType name from the
                                        // mapping's value (it->second)
                                        std::string diagTypeStr =
                                            "DiagnosticType=" + it->second +
                                            ";DeviceType=" + dumpDebugInfoName;

                                        std::map<DumpType,
                                                 std::vector<std::string>>
                                            oemAllowableValuesMap =
                                                iface
                                                    .oemDataTypeAllowableValues();
                                        auto& systemValues =
                                            oemAllowableValuesMap
                                                [DumpType::System];
                                        if (std::ranges::find(systemValues,
                                                              diagTypeStr) ==
                                            systemValues.end())
                                        {
                                            systemValues.emplace_back(
                                                diagTypeStr);
                                            std::sort(systemValues.begin(),
                                                      systemValues.end());
                                            iface.oemDataTypeAllowableValues(
                                                oemAllowableValuesMap);
                                        }
                                    }
                                    catch (const sdbusplus::exception_t& e)
                                    {
                                        lg2::error(
                                            "Failed to set OEM allowable values for System {TYPE} Dump: "
                                            "ERROR={ERROR}",
                                            "TYPE", it->second, "ERROR",
                                            e.what());
                                    }
                                }
                            }
                            else
                            {
                                lg2::error(
                                    "Invalid type for 'SupportedDumpType' property in '{IFACE}' interface: "
                                    "PATH={PATH}; SERVICE={SERVICE}",
                                    "IFACE", DEBUG_INFO_INTERFACE, "PATH",
                                    path.c_str(), "SERVICE", service.c_str());
                            }
                        },
                        service.c_str(), path.c_str(),
                        "org.freedesktop.DBus.Properties", "Get",
                        DEBUG_INFO_INTERFACE, "SupportedDumpType");
                }
            }
        },
        "xyz.openbmc_project.ObjectMapper",
        "/xyz/openbmc_project/object_mapper",
        "xyz.openbmc_project.ObjectMapper", "GetSubTree",
        "/xyz/openbmc_project/inventory", 0,
        std::array<const char*, 1>{DEBUG_INFO_INTERFACE});
}

void OEMTypeAllowableValuesIf::populateSystemOEMDataTypeAllowableValues(
    sdbusplus::server::com::nvidia::dump::AllowableValues& iface)
{
    // Get the OEM DiagnosticType from meson option
    std::vector<std::string> typeStrings =
        splitString(SYSTEM_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE, ',');

    bool hasDebugInfoDumpType = false;
    for (const auto& typeStr : typeStrings)
    {
        if (typeStr.empty())
        {
            continue;
        }

        if (!std::ranges::any_of(debugInfoDumpTypeMapping,
                                 [&typeStr](const auto& pair) {
                                     return pair.second == typeStr;
                                 }))
        {
            try
            {
                std::string diagTypeStr = "DiagnosticType=" + typeStr;

                auto oemAllowableValuesMap = iface.oemDataTypeAllowableValues();
                auto& systemValues = oemAllowableValuesMap[DumpType::System];
                if (std::ranges::find(systemValues, diagTypeStr) ==
                    systemValues.end())
                {
                    systemValues.emplace_back(diagTypeStr);
                    std::sort(systemValues.begin(), systemValues.end());
                    iface.oemDataTypeAllowableValues(oemAllowableValuesMap);
                }
            }
            catch (const sdbusplus::exception_t& e)
            {
                lg2::error(
                    "Failed to set OEM allowable values for System {TYPE} Dump: "
                    "ERROR={ERROR}",
                    "TYPE", typeStr, "ERROR", e.what());
            }
        }
        else
        {
            hasDebugInfoDumpType = true;
        }
    }

    if (hasDebugInfoDumpType == true)
    {
        populateDebugInfoDumpTypes(iface);
    }
}

#ifdef VHMC_HOST
const std::vector<std::string>& bmcOemAllowableValues()
{
    static const std::vector<std::string> values =
        splitString(BMC_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE, ',');
    return values;
}

std::string bmcOemDiagnosticType(const DumpCreateParams& params)
{
    if (!params.contains("DiagnosticType"))
    {
        return {};
    }
    std::string diagnosticType = lookupCreateParam(params, "DiagnosticType");
    if (diagnosticType.empty())
    {
        // An OEM request that names no type; never a standard dump, which
        // would also act on any DumpType or FilePath in the same request.
        lg2::error("BMC dump DiagnosticType is present but empty");
        phosphor::logging::elog<
            sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument>(
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME(
                "OEMDiagnosticDataType"),
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE(
                "DiagnosticType="));
    }
    return diagnosticType;
}

void checkBmcOemDumpParamKeys(const DumpCreateParams& params)
{
    using Create = sdbusplus::common::xyz::openbmc_project::dump::Create;
    const std::string originatorId = Create::convertCreateParametersToString(
        Create::CreateParameters::OriginatorId);
    const std::string originatorType = Create::convertCreateParametersToString(
        Create::CreateParameters::OriginatorType);
    for (const auto& param : params)
    {
        const std::string& key = param.first;
        if (key == "DiagnosticType" || key == "Duration" ||
            key == "SamplingRate" || key == originatorId ||
            key == originatorType)
        {
            continue;
        }
        lg2::error("Unexpected parameter in a BMC OEM dump request: {KEY}",
                   "KEY", key);
        phosphor::logging::elog<
            sdbusplus::xyz::openbmc_project::Common::Error::InvalidArgument>(
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_NAME(
                "OEMDiagnosticDataType"),
            xyz::openbmc_project::Common::InvalidArgument::ARGUMENT_VALUE(
                key.c_str()));
    }
}

void OEMTypeAllowableValuesIf::populateManagerOEMDataTypeAllowableValues(
    sdbusplus::server::com::nvidia::dump::AllowableValues& iface)
{
    try
    {
        std::map<DumpType, std::vector<std::string>> oemAllowableValuesMap =
            iface.oemDataTypeAllowableValues();
        oemAllowableValuesMap[DumpType::Manager] = bmcOemAllowableValues();
        iface.oemDataTypeAllowableValues(oemAllowableValuesMap);
    }
    catch (const sdbusplus::exception_t& e)
    {
        lg2::error("Failed to set OEM allowable values for Manager Dump: "
                   "ERROR={ERROR}",
                   "ERROR", e.what());
    }
}
#endif

#ifdef FDR_DUMP_EXTENSION
void OEMTypeAllowableValuesIf::populateFDROEMDataTypeAllowableValues(
    sdbusplus::server::com::nvidia::dump::AllowableValues& iface)
{
    std::vector<std::string> oemAllowableValues;

    // Append DataFilter values from the Meson build option
    // FDR_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE (comma-separated), set
    // per-platform in the bbappend. Same pattern as System dump types.
    std::vector<std::string> fdrTypes =
        splitString(FDR_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE, ',');
    for (const auto& type : fdrTypes)
    {
        if (!type.empty())
        {
            oemAllowableValues.emplace_back(type);
        }
    }

    try
    {
        std::map<DumpType, std::vector<std::string>> oemAllowableValuesMap =
            iface.oemDataTypeAllowableValues();
        oemAllowableValuesMap[DumpType::FDR] = oemAllowableValues;
        iface.oemDataTypeAllowableValues(oemAllowableValuesMap);
    }
    catch (const sdbusplus::exception_t& e)
    {
        lg2::error("Failed to set OEM allowable values for FDR Dump: "
                   "ERROR={ERROR}",
                   "ERROR", e.what());
    }
}
#endif

} // namespace dump
} // namespace phosphor
