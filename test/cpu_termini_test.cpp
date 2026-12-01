// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES.
// All rights reserved.

#include "cpu-diagnostic-dump/cpu_termini.hpp"

#include <format>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using phosphor::dump::cpu_termini::addDevice;
using phosphor::dump::cpu_termini::CpuDevice;
using phosphor::dump::cpu_termini::resolve;

static CpuDevice cpu(std::string name, std::string parent, uint64_t instance,
                     uint64_t eid)
{
    return CpuDevice{.name = std::move(name),
                     .kind = "cpu",
                     .parentChassis = std::move(parent),
                     .instance = instance,
                     .eid = eid};
}

// pldmd stages a CPU's events under <terminus>/CPU_<cpuIndex>.
static std::string stagingDir(
    const phosphor::dump::cpu_termini::CpuTerminus& cpu)
{
    return std::format("{}/CPU_{}", cpu.terminus, cpu.cpuIndex);
}

// VR-NVL HMC: one CPU per module, so CPU_1 stages under CPU_0.
TEST(CpuTermini, VrNvlHmcEachCpuIsIndexZeroOnItsOwnModule)
{
    CpuDevice gpu = cpu("HGX_GPU_0", "board/HGX_ProcessorModule_0", 0, 30);
    gpu.kind = "gpu";
    auto map =
        resolve({cpu("HGX_CPU_0", "board/HGX_ProcessorModule_0", 0, 14),
                 cpu("HGX_CPU_1", "board/HGX_ProcessorModule_1", 1, 24), gpu},
                "HGX_");
    ASSERT_EQ(map.size(), 2U);
    EXPECT_EQ(stagingDir(map.at("CPU_0")), "ProcessorModule_0/CPU_0");
    EXPECT_EQ(map.at("CPU_0").eid, 14U);
    EXPECT_EQ(stagingDir(map.at("CPU_1")), "ProcessorModule_1/CPU_0");
    EXPECT_EQ(map.at("CPU_1").eid, 24U);
}

// VR-C2: both CPUs on ProcessorModule_0, told apart by position; the values
// match its pldm_static_configuration.json (EID 16/17, CpuIndex 0/1).
TEST(CpuTermini, VrC2CpusShareModuleZeroAndAreOrderedByInstance)
{
    auto map = resolve({cpu("CPU_1", "board/ProcessorModule_0", 1, 17),
                        cpu("CPU_0", "board/ProcessorModule_0", 0, 16)},
                       "");
    ASSERT_EQ(map.size(), 2U);
    EXPECT_EQ(stagingDir(map.at("CPU_0")), "ProcessorModule_0/CPU_0");
    EXPECT_EQ(map.at("CPU_0").eid, 16U);
    EXPECT_EQ(stagingDir(map.at("CPU_1")), "ProcessorModule_0/CPU_1");
    EXPECT_EQ(map.at("CPU_1").eid, 17U);
}

// VR-C2 with a platform prefix on the module name resolves the same way.
TEST(CpuTermini, VrC2WithPrefixStripsItFromTheTerminus)
{
    auto map = resolve({cpu("HGX_CPU_0", "board/HGX_ProcessorModule_0", 0, 16),
                        cpu("HGX_CPU_1", "board/HGX_ProcessorModule_0", 1, 17)},
                       "HGX_");
    ASSERT_EQ(map.size(), 2U);
    EXPECT_EQ(stagingDir(map.at("CPU_0")), "ProcessorModule_0/CPU_0");
    EXPECT_EQ(stagingDir(map.at("CPU_1")), "ProcessorModule_0/CPU_1");
}

TEST(CpuTermini, NonCpuDevicesAreIgnoredAndDoNotShiftTheIndex)
{
    CpuDevice gpu = cpu("HGX_GPU_0", "HGX_ProcessorModule_0", 0, 30);
    gpu.kind = "gpu";
    auto map = resolve({gpu, cpu("HGX_CPU_0", "HGX_ProcessorModule_0", 1, 14)},
                       "HGX_");
    ASSERT_EQ(map.size(), 1U);
    EXPECT_EQ(map.at("CPU_1").cpuIndex, 0U);
}

TEST(CpuTermini, ParentWithoutThePrefixGivesNoTerminus)
{
    EXPECT_TRUE(
        resolve({cpu("HGX_CPU_0", "board/ProcessorModule_0", 0, 14)}, "HGX_")
            .empty());
    EXPECT_TRUE(
        resolve({cpu("HGX_CPU_0", "board/HGX_", 0, 14)}, "HGX_").empty());
    EXPECT_TRUE(resolve({cpu("HGX_CPU_0", "", 0, 14)}, "").empty());
}

TEST(CpuTermini, CpuWithoutInstanceIsSkipped)
{
    CpuDevice dev = cpu("HGX_CPU_0", "HGX_ProcessorModule_0", 0, 14);
    dev.instance.reset();
    EXPECT_TRUE(resolve({dev}, "HGX_").empty());

    // pldmd still counts it as Instance 0 when it orders the module's CPUs.
    auto map = resolve({dev, cpu("HGX_CPU_1", "HGX_ProcessorModule_0", 1, 24)},
                       "HGX_");
    ASSERT_EQ(map.size(), 1U);
    EXPECT_EQ(map.at("CPU_1").cpuIndex, 1U);
}

// pldmd merges the records of one Name before counting, so a second CPU_0
// record must not push CPU_1 to index 2.
TEST(CpuTermini, RecordsOfOneNameMergeBeforeTheIndexIsCounted)
{
    std::vector<CpuDevice> devices;
    CpuDevice extra = cpu("CPU_0", "", 0, 0);
    extra.kind.clear();
    extra.instance.reset();
    extra.eid.reset();
    CpuDevice partial = cpu("CPU_1", "board/ProcessorModule_0", 1, 0);
    partial.eid.reset();
    addDevice(devices, cpu("CPU_0", "board/ProcessorModule_0", 0, 16));
    addDevice(devices, extra);
    addDevice(devices, cpu("CPU_0", "board/ProcessorModule_0", 0, 99));
    addDevice(devices, partial);
    addDevice(devices, cpu("CPU_1", "board/ProcessorModule_9", 7, 17));
    addDevice(devices, cpu("", "board/ProcessorModule_0", 2, 18));
    ASSERT_EQ(devices.size(), 2U);

    auto map = resolve(devices, "");
    ASSERT_EQ(map.size(), 2U);
    EXPECT_EQ(stagingDir(map.at("CPU_0")), "ProcessorModule_0/CPU_0");
    EXPECT_EQ(map.at("CPU_0").eid, 16U);
    EXPECT_EQ(stagingDir(map.at("CPU_1")), "ProcessorModule_0/CPU_1");
    EXPECT_EQ(map.at("CPU_1").eid, 17U);
}

// PCore effecters are found by terminus name, so VR-C2's CPUs share one.
TEST(CpuTermini, SharedTerminusIsReportedForVrC2NotVrNvlHmc)
{
    auto c2 = resolve({cpu("CPU_0", "board/ProcessorModule_0", 0, 16),
                       cpu("CPU_1", "board/ProcessorModule_0", 1, 17)},
                      "");
    EXPECT_TRUE(c2.at("CPU_0").sharedTerminus);
    EXPECT_TRUE(c2.at("CPU_1").sharedTerminus);

    auto hmc = resolve({cpu("HGX_CPU_0", "board/HGX_ProcessorModule_0", 0, 14),
                        cpu("HGX_CPU_1", "board/HGX_ProcessorModule_1", 1, 24)},
                       "HGX_");
    EXPECT_FALSE(hmc.at("CPU_0").sharedTerminus);
    EXPECT_FALSE(hmc.at("CPU_1").sharedTerminus);
}

// A CPU left out of the map for lacking an Instance still shares the terminus.
TEST(CpuTermini, CpuWithoutInstanceStillSharesTheTerminus)
{
    CpuDevice noInstance = cpu("CPU_0", "board/ProcessorModule_0", 0, 16);
    noInstance.instance.reset();
    auto map = resolve(
        {noInstance, cpu("CPU_1", "board/ProcessorModule_0", 1, 17)}, "");
    ASSERT_EQ(map.size(), 1U);
    EXPECT_TRUE(map.at("CPU_1").sharedTerminus);
}
