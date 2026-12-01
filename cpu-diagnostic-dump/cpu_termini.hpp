// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#pragma once

// CPU -> PLDM terminus mapping from Entity Manager NvDevice records, derived
// the way pldmd does it so the staging path and effecter names match.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace phosphor::dump::cpu_termini
{

/** @brief The fields of one NvDevice record that the mapping uses. */
struct CpuDevice
{
    std::string name;
    std::string kind;
    std::string parentChassis;
    std::optional<uint64_t> instance;
    std::optional<uint64_t> eid;
};

/** @brief Where a CPU's PLDM events and effecters live. */
struct CpuTerminus
{
    std::string terminus;
    size_t cpuIndex = 0;
    std::optional<uint64_t> eid;
    // Another CPU, with or without an Instance, is on the same terminus.
    // PCore effecters are found by terminus name and cannot tell them apart.
    bool sharedTerminus = false;
};

/** @brief Add the record @p dev to @p devices. Like pldmd, a record without
 *         a Name is dropped and a later record of a known Name only fills
 *         the fields the first one lacks. */
inline void addDevice(std::vector<CpuDevice>& devices, CpuDevice dev)
{
    if (dev.name.empty())
    {
        return;
    }
    auto known = std::ranges::find(devices, dev.name, &CpuDevice::name);
    if (known == devices.end())
    {
        devices.push_back(std::move(dev));
        return;
    }
    if (known->kind.empty())
    {
        known->kind = std::move(dev.kind);
    }
    if (known->parentChassis.empty())
    {
        known->parentChassis = std::move(dev.parentChassis);
    }
    known->instance = known->instance ? known->instance : dev.instance;
    known->eid = known->eid ? known->eid : dev.eid;
}

/** @brief Leaf of a ParentChassis, which may carry a type ("board/X"). */
inline std::string_view parentLeaf(std::string_view parentChassis)
{
    return parentChassis.substr(parentChassis.rfind('/') + 1);
}

/** @brief Terminus name: the ParentChassis leaf minus the platform prefix;
 *         nullopt when the leaf lacks the prefix or is only the prefix. */
inline std::optional<std::string> terminusName(const CpuDevice& dev,
                                               std::string_view prefix)
{
    const std::string_view leaf = parentLeaf(dev.parentChassis);
    if (!leaf.starts_with(prefix) || leaf.size() == prefix.size())
    {
        return std::nullopt;
    }
    return std::string(leaf.substr(prefix.size()));
}

/** @brief Position of @p dev among the CPUs on its module, ordered by
 *         Instance then Name. */
inline size_t cpuPosition(const CpuDevice& dev,
                          const std::vector<CpuDevice>& devices)
{
    auto key = [](const CpuDevice& d) {
        return std::pair{d.instance.value_or(0), std::string_view(d.name)};
    };
    const std::string_view leaf = parentLeaf(dev.parentChassis);
    return static_cast<size_t>(
        std::ranges::count_if(devices, [&](const CpuDevice& other) {
            return other.kind == "cpu" &&
                   parentLeaf(other.parentChassis) == leaf &&
                   key(other) < key(dev);
        }));
}

/** @brief Map "CPU_<Instance>" to its terminus for every CPU in @p devices
 *         that has an Instance and a terminus name. */
inline std::map<std::string, CpuTerminus> resolve(
    const std::vector<CpuDevice>& devices, std::string_view prefix)
{
    std::map<std::string, CpuTerminus> map;
    for (const auto& dev : devices)
    {
        if (dev.kind != "cpu" || !dev.instance)
        {
            continue;
        }
        auto name = terminusName(dev, prefix);
        if (!name)
        {
            continue;
        }
        const auto cpusOnTerminus =
            std::ranges::count_if(devices, [&](const CpuDevice& other) {
                return other.kind == "cpu" &&
                       terminusName(other, prefix) == name;
            });
        map[std::format("CPU_{}", *dev.instance)] = CpuTerminus{
            .terminus = std::move(*name),
            .cpuIndex = cpuPosition(dev, devices),
            .eid = dev.eid,
            .sharedTerminus = cpusOnTerminus > 1,
        };
    }
    return map;
}

} // namespace phosphor::dump::cpu_termini
