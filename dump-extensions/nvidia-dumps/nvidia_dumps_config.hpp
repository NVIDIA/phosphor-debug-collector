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
#pragma once

constexpr auto SELFTEST_BIN_PATH = "/usr/bin/selftest_dump.sh";
constexpr auto SELFTEST_DAT_CFG_PATH = "/usr/share/oobaml/dat.json";
constexpr auto FPGA_DUMP_BIN_PATH = "/usr/bin/fpga_dump.sh";
constexpr auto EROT_DUMP_BIN_PATH = "/usr/bin/erot_dump.sh";
constexpr auto RETIMER_LTSSM_DUMP_BIN_PATH = "/usr/bin/retimerLtssmDump.sh";
constexpr auto RETIMER_REGISTER_DUMP_BIN_PATH =
    "/usr/bin/retimerRegisterDump.sh";
constexpr auto FWATTRS_DUMP_BIN_PATH = "/usr/bin/fw_atts_dump.sh";
constexpr auto HWCHECKOUT_DUMP_BIN_PATH = "/usr/bin/hw_checkout_dump.sh";
constexpr auto NSM_DUMP_BIN_PATH = "/usr/bin/nsm-dump-tool";
constexpr auto NSM_DUMP_TEMP_PATH = "/var/emmc/user-logs";
constexpr auto STEL_DUMP_BIN_PATH = "/usr/bin/stel-dump-tool";
constexpr auto SMA_DUMP_BIN_PATH = "/usr/bin/sma_dump.sh";
constexpr auto CPLD_DUMP_BIN_PATH = "/usr/bin/cpld_dump.sh";
constexpr auto LPU_HEALTH_DUMP_BIN_PATH = "/usr/bin/lpu_health_dump.sh";
constexpr auto LPU_DUMP_BIN_PATH = "/usr/bin/lpu_dump.sh";
constexpr auto CPU_DIAGNOSTIC_DUMP_BIN_PATH = "/usr/bin/cpu-diagnostic-dump";
constexpr auto CPU_DIAGNOSTIC_DUMP_TEMP_PATH = "/tmp/cpu_diagnostic_dump";

// PCoreDump runs cpu-diagnostic-dump in PCore mode (-m). That tool is a
// standalone binary rather than an nv-collector-* wrapper, so dispatch forks it
// directly instead of going through nv-collector-cpu-diag.
constexpr auto PCORE_DUMP_BIN_PATH = "/usr/bin/cpu-diagnostic-dump";
