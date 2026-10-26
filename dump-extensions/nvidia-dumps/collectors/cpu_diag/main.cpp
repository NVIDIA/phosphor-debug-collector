/*
 * SPDX-FileCopyrightText: Copyright (c) 2025 NVIDIA CORPORATION &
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

// nv-collector-cpu-diag - runs the CPU diagnostic tool built for this platform
// (CPU_DIAG_BIN from config.h). dreport is used only when the build configured
// no tool (CPU_DIAG_BIN empty); a configured but missing tool is a fault.
// An optional --device-type <CPU_0|CPU_1> is forwarded as -d only when given;
// each CPU tool checks its own arguments.

#include "config.h"

#include "collectors/common/collector_helpers.hpp"
#include "collectors/common/collector_main.hpp"

#include <phosphor-logging/lg2.hpp>

#include <cstdlib>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

namespace
{
constexpr auto CPU_DIAG_TEMP = "/tmp/cpu_diagnostic_dump";
constexpr auto DREPORT_BIN = "/usr/bin/dreport";
} // namespace

int main(int argc, char** argv)
{
    using namespace phosphor::dump::collectors;
    auto cli = parseCli(argc, argv);
    if (cli.outDir.empty() || cli.entryId.empty())
    {
        lg2::error("nv-collector-cpu-diag: missing --out-dir/--entry-id");
        return EXIT_FAILURE;
    }
    if (!ensureOutDir(cli.outDir))
    {
        return EXIT_FAILURE;
    }

    std::string deviceType;
    if (auto it = cli.extra.find("device-type"); it != cli.extra.end())
    {
        deviceType = it->second;
    }
    else if (auto it = cli.extra.find("DeviceType"); it != cli.extra.end())
    {
        deviceType = it->second;
    }

    // The wrapped tools produce the obmcdump archive themselves, so this
    // collector does not stage/tar.
    // CPU_DIAG_BIN is "" when no tool was built. Kept as a C string: clang-tidy
    // rewrites an empty-string initializer of std::string / std::string_view,
    // which is what a build without a tool would otherwise look like.
    const char* const cpuDiagBin = CPU_DIAG_BIN;
    const bool haveCpuDiagBin = cpuDiagBin[0] != '\0';
    if (haveCpuDiagBin)
    {
        // The build decided which tool must exist; a missing one is a
        // packaging fault, not a reason to fall back to a system dump.
        std::error_code ec;
        if (!std::filesystem::exists(cpuDiagBin, ec))
        {
            lg2::error(
                "nv-collector-cpu-diag: configured CPU diag tool {BIN} not found on image",
                "BIN", cpuDiagBin);
            return EXIT_FAILURE;
        }
    }

    // Single-quote args: deviceType is a (Redfish-validated) user-facing value.
    // -d / DeviceType is passed only when one was given.
    std::string cmd;
    if (haveCpuDiagBin)
    {
        cmd = std::format("{} -p '{}' -i '{}' -t {}", cpuDiagBin, cli.outDir,
                          cli.entryId, CPU_DIAG_TEMP);
        if (!deviceType.empty())
        {
            cmd += std::format(" -d '{}'", deviceType);
        }
    }
    else
    {
        cmd = std::format("{} -d '{}' -i '{}' -q -v -t system", DREPORT_BIN,
                          cli.outDir, cli.entryId);
        if (!deviceType.empty())
        {
            cmd += std::format(" -a DeviceType='{}'", deviceType);
        }
    }
    int rc = runExternal(cmd);

    return (rc == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
