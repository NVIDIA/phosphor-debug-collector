// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#pragma once

#include "cpu_termini.hpp"
#include "em_objects.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace phosphor::dump::cpu_termini
{

/** @brief CPU -> terminus map from the Entity Manager NvDevice and
 *         DevicePrefix records; empty when there are none. */
inline std::map<std::string, CpuTerminus> readCpuTermini()
{
    constexpr auto nvDeviceInterface =
        "xyz.openbmc_project.Configuration.NvDevice";
    constexpr auto devicePrefixInterface =
        "xyz.openbmc_project.Configuration.DevicePrefix";

    auto number = [](const em::EmObject& obj,
                     const char* key) -> std::optional<uint64_t> {
        auto it = obj.properties.find(key);
        if (it != obj.properties.end())
        {
            if (const auto* v = std::get_if<uint64_t>(&it->second))
            {
                return *v;
            }
        }
        return std::nullopt;
    };

    // Like pldmd, the first readable DevicePrefix record is the platform's.
    std::optional<std::string> prefix;
    std::vector<CpuDevice> devices;
    for (const auto& obj :
         em::enumerateEmObjects({nvDeviceInterface, devicePrefixInterface}))
    {
        if (obj.interfaceMatched == devicePrefixInterface)
        {
            if (!prefix)
            {
                prefix = em::emString(obj, "Prefix");
            }
            continue;
        }
        auto instance = number(obj, "Instance");
        addDevice(
            devices,
            {
                .name = em::emString(obj, "Name"),
                .kind = em::emString(obj, "Kind"),
                .parentChassis = em::emString(obj, "ParentChassis"),
                .instance = instance ? instance : number(obj, "InstanceNumber"),
                .eid = number(obj, "EID"),
            });
    }
    return resolve(devices, prefix.value_or(""));
}

} // namespace phosphor::dump::cpu_termini
