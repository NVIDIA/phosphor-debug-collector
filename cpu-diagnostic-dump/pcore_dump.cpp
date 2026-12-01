/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION &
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

#include "pcore_dump.hpp"

#include "cpu_termini_em.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/exception.hpp>

#include <filesystem>
#include <fstream>
#include <variant>
#include <vector>

namespace phosphor::dump::pcore
{

namespace
{

constexpr auto mapperService = "xyz.openbmc_project.ObjectMapper";
constexpr auto mapperPath = "/xyz/openbmc_project/object_mapper";
constexpr auto mapperInterface = "xyz.openbmc_project.ObjectMapper";
constexpr auto propertiesInterface = "org.freedesktop.DBus.Properties";

/** @brief Read a uint64 property from the effecter object. */
std::optional<uint64_t> readBound(sdbusplus::bus_t& bus,
                                  const std::string& path, const char* property)
{
    try
    {
        auto method = bus.new_method_call(pldmService, path.c_str(),
                                          propertiesInterface, "Get");
        method.append(pcoreDumpInterface, property);

        std::variant<uint64_t> value;
        bus.call(method).read(value);
        return std::get<uint64_t>(value);
    }
    catch (const std::exception& e)
    {
        lg2::error(
            "PCoreDump: cannot read {PROPERTY} from {PATH}, error: {ERROR}",
            "PROPERTY", property, "PATH", path, "ERROR", e);
        return std::nullopt;
    }
}

} // namespace

std::optional<TerminusTarget> terminusForDevice(const std::string& deviceType)
{
    auto termini = cpu_termini::readCpuTermini();
    auto it = termini.find(deviceType);
    if (it == termini.end())
    {
        lg2::error(
            "PCoreDump: Entity Manager published no CPU device for {DEVICE}",
            "DEVICE", deviceType);
        return std::nullopt;
    }
    if (it->second.sharedTerminus)
    {
        lg2::error("PCoreDump: {DEVICE} shares terminus {TERMINUS} with "
                   "another CPU; its effecter cannot be told apart",
                   "DEVICE", deviceType, "TERMINUS", it->second.terminus);
        return std::nullopt;
    }
    // The collector only accepts CPUs with an EID; reject the rest here.
    if (!it->second.eid)
    {
        lg2::error("PCoreDump: {DEVICE} has no EID in Entity Manager", "DEVICE",
                   deviceType);
        return std::nullopt;
    }
    return TerminusTarget{.name = it->second.terminus,
                          .eid = static_cast<int>(*it->second.eid)};
}

std::optional<EffecterTarget> resolveEffecter(sdbusplus::bus_t& bus,
                                              const std::string& deviceType)
{
    auto terminus = terminusForDevice(deviceType);
    if (!terminus)
    {
        lg2::error("PCoreDump: {DEVICE} is not a configured CPU terminus",
                   "DEVICE", deviceType);
        return std::nullopt;
    }

    std::vector<std::string> paths;
    try
    {
        auto method = bus.new_method_call(mapperService, mapperPath,
                                          mapperInterface, "GetSubTreePaths");
        method.append(controlRoot, 0,
                      std::vector<std::string>{pcoreDumpInterface});
        bus.call(method).read(paths);
    }
    catch (const std::exception& e)
    {
        lg2::error("PCoreDump: ObjectMapper lookup failed, error: {ERROR}",
                   "ERROR", e);
        return std::nullopt;
    }

    // The object name is the terminus-prefixed PDR auxiliary name, which is
    // what ties an object to one CPU package.
    //
    // Matching stops at that name deliberately. pldmd builds these paths flat
    // as /xyz/openbmc_project/control/<effecterName>, so there is no parent
    // component to carry an EID, and the fallback name for an effecter with no
    // PDR auxiliary name embeds the TID rather than the EID. A platform that
    // ever fronted both packages behind a single terminus name could therefore
    // not be separated here at all; the mechanism for that is the per-CPU
    // cpu/pcore_dump_control association pldmd already publishes on each
    // effecter, not the object path.
    const std::string prefix = terminus->name + "_";
    for (const auto& path : paths)
    {
        if (!std::filesystem::path(path).filename().string().starts_with(
                prefix))
        {
            continue;
        }

        auto minId = readBound(bus, path, "MinPCoreId");
        auto maxId = readBound(bus, path, "MaxPCoreId");
        if (!minId || !maxId)
        {
            return std::nullopt;
        }

        if (*minId > *maxId)
        {
            lg2::error(
                "PCoreDump: {PATH} advertises an empty selector range {MIN}..{MAX}",
                "PATH", path, "MIN", *minId, "MAX", *maxId);
            return std::nullopt;
        }

        lg2::info(
            "PCoreDump: {DEVICE} resolved to {PATH}, selectors {MIN}..{MAX}",
            "DEVICE", deviceType, "PATH", path, "MIN", *minId, "MAX", *maxId);
        return EffecterTarget{.terminus = terminus->name,
                              .eid = terminus->eid,
                              .path = path,
                              .minId = *minId,
                              .maxId = *maxId};
    }

    lg2::error(
        "PCoreDump: no {INTERFACE} object found for terminus {TERMINUS} (EID {EID})",
        "INTERFACE", pcoreDumpInterface, "TERMINUS", terminus->name, "EID",
        terminus->eid);
    return std::nullopt;
}

} // namespace phosphor::dump::pcore
