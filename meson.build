# SPDX-License-Identifier: Apache-2.0

project(
    'phosphor-debug-collector',
    'cpp',
    meson_version: '>=1.1.1',
    default_options: [
        'cpp_std=c++23',
        'warning_level=3',
        'werror=true',
        'buildtype=debugoptimized',
    ],
    version: '1.0',
    license: 'Apache-2.0',
)

cpp = meson.get_compiler('cpp')

# list of unit files, the path as input and service name
# as output
# eg: unit_file += {'input:'<path>, 'output':<service name>}
unit_files = []

# Checking dependency external library

libsystemd = dependency('libsystemd', version: '>=221')

sdbusplus_dep = dependency('sdbusplus')
sdbusplusplus_prog = find_program('sdbus++')
sdbuspp_gen_meson_prog = find_program('sdbus++-gen-meson')
sdeventplus_dep = dependency('sdeventplus')

phosphor_dbus_interfaces_dep = dependency('phosphor-dbus-interfaces')
phosphor_logging_dep = dependency('phosphor-logging')

# nlohmann-json dependency
nlohmann_json_dep = dependency('nlohmann_json', include_type: 'system')

# Get Cereal dependency.
cereal_dep = dependency('cereal', required: false)
has_cereal = cpp.has_header_symbol(
    'cereal/cereal.hpp',
    'cereal::specialize',
    dependencies: cereal_dep,
    required: false,
)
if not has_cereal
    cereal_opts = import('cmake').subproject_options()
    cereal_opts.add_cmake_defines(
        {'BUILD_TESTS': 'OFF', 'SKIP_PERFORMANCE_COMPARISON': 'ON'},
    )
    cereal_proj = import('cmake').subproject(
        'cereal',
        options: cereal_opts,
        required: false,
    )
    assert(cereal_proj.found(), 'cereal is required')
    cereal_dep = cereal_proj.dependency('cereal')
endif

# Disable FORTIFY_SOURCE when compiling with no optimization
if (get_option('optimization') == '0')
    add_project_arguments('-U_FORTIFY_SOURCE', language: ['cpp', 'c'])
    message('Disabling FORTIFY_SOURCE as optimization is set to 0')
endif

# Configuration header file(config.h) generation

conf_data = configuration_data()

conf_data.set_quoted(
    'DUMP_BUSNAME',
    get_option('DUMP_BUSNAME'),
    description: 'The Dbus busname to own',
)
conf_data.set_quoted(
    'DUMP_OBJPATH',
    get_option('DUMP_OBJPATH'),
    description: 'The Dump manager Dbus root',
)
conf_data.set_quoted(
    'BMC_DUMP_OBJPATH',
    get_option('BMC_DUMP_OBJPATH'),
    description: 'The BMC Dump manager Dbus path',
)
conf_data.set_quoted(
    'CORE_FILE_DIR',
    get_option('CORE_FILE_DIR'),
    description: 'Directory where core dumps are placed',
)
conf_data.set_quoted(
    'BMC_DUMP_OBJ_ENTRY',
    get_option('BMC_DUMP_OBJ_ENTRY'),
    description: 'The BMC dump entry DBus object path',
)
conf_data.set_quoted(
    'BMC_DUMP_PATH',
    get_option('BMC_DUMP_PATH'),
    description: 'Directory where bmc dumps are placed',
)
conf_data.set_quoted(
    'SYSTEMD_PSTORE_PATH',
    get_option('SYSTEMD_PSTORE_PATH'),
    description: 'Path to the systemd pstore directory',
)
conf_data.set_quoted(
    'KDUMP_DUMP_PATH',
    get_option('KDUMP_DUMP_PATH'),
    description: 'Directory where kdump vmcore-dmesg captures are written by the capture /init',
)
conf_data.set(
    'BMC_DUMP_MAX_SIZE',
    get_option('BMC_DUMP_MAX_SIZE'),
    description: 'Maximum size of one bmc dump in kilo bytes',
)
conf_data.set(
    'BMC_DUMP_MIN_SPACE_REQD',
    get_option('BMC_DUMP_MIN_SPACE_REQD'),
    description: 'Minimum space required for one bmc dump in kilo bytes',
)
conf_data.set(
    'BMC_DUMP_TOTAL_SIZE',
    get_option('BMC_DUMP_TOTAL_SIZE'),
    description: 'Total size of the dump in kilo bytes',
)
conf_data.set(
    'BMC_DUMP_MAX_LIMIT',
    get_option('BMC_DUMP_MAX_LIMIT'),
    description: 'Total dumps to be retained on bmc',
)
conf_data.set(
    'BMC_CORE_DUMP_MAX_LIMIT',
    get_option('BMC_CORE_DUMP_MAX_LIMIT'),
    description: 'Total core dumps to be retained on bmc',
)
conf_data.set(
    'KDUMP_MAX_ENTRIES_PER_BOOT',
    get_option('KDUMP_MAX_ENTRIES_PER_BOOT'),
    description: 'Defensive cap on kdump artifacts processed per boot',
)
conf_data.set_quoted(
    'SYSTEM_DUMP_PATH',
    get_option('SYSTEM_DUMP_PATH'),
    description: 'Directory where system dumps are placed',
)
conf_data.set_quoted(
    'SYSTEM_DUMP_OBJPATH',
    get_option('SYSTEM_DUMP_OBJPATH'),
    description: 'The system dump manager D-Bus path',
)
conf_data.set_quoted(
    'SYSTEM_DUMP_OBJ_ENTRY',
    get_option('SYSTEM_DUMP_OBJ_ENTRY'),
    description: 'The system dump entry D-Bus object path',
)
conf_data.set_quoted(
    'SYSTEM_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE',
    get_option('SYSTEM_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE'),
    description: 'OEM diagnostic data allowable type for system dump',
)
conf_data.set(
    'SYSTEM_DUMP_MAX_SIZE',
    get_option('SYSTEM_DUMP_MAX_SIZE'),
    description: 'Maximum size of one system dump in kilo bytes',
)
conf_data.set(
    'SYSTEM_DUMP_MIN_SPACE_REQD',
    get_option('SYSTEM_DUMP_MIN_SPACE_REQD'),
    description: 'Minimum space required for one system dump in kilo bytes',
)
conf_data.set(
    'SYSTEM_DUMP_TOTAL_SIZE',
    get_option('SYSTEM_DUMP_TOTAL_SIZE'),
    description: 'Total size of the dump in kilo bytes',
)
conf_data.set(
    'SYSTEM_DUMP_MAX_LIMIT',
    get_option('SYSTEM_DUMP_MAX_LIMIT'),
    description: 'Total system dumps to be retained on bmc',
)
conf_data.set(
    'SYSTEM_DUMP_AUTO_WRAP',
    get_option('system-dump-auto-wrap').enabled(),
    description: 'Delete the oldest system dumps when the size quota is reached',
)
conf_data.set_quoted(
    'RESOURCE_DUMP_OBJPATH',
    get_option('RESOURCE_DUMP_OBJPATH'),
    description: 'The resource dump manager D-Bus path',
)
conf_data.set_quoted(
    'RESOURCE_DUMP_OBJ_ENTRY',
    get_option('RESOURCE_DUMP_OBJ_ENTRY'),
    description: 'The resource dump entry D-Bus object path',
)
conf_data.set_quoted(
    'RETIMER_DEBUG_MODE_OBJPATH',
    get_option('RETIMER_DEBUG_MODE_OBJPATH'),
    description: 'The retimer Debug Mode state D-Bus object path',
)
conf_data.set(
    'RETIMER_DEBUG_MODE',
    get_option('retimer-debug-mode').enabled(),
    description: 'Enable the retimer DebugMode interface and retimer dumps',
)
conf_data.set_quoted(
    'OBJ_LOGGING',
    '/xyz/openbmc_project/logging',
    description: 'The log manager DBus object path',
)
conf_data.set_quoted(
    'ELOG_ID_PERSIST_PATH',
    get_option('ELOG_ID_PERSIST_PATH'),
    description: 'Path of file for storing elog id\'s, which have associated dumps',
)
conf_data.set(
    'CLASS_VERSION',
    get_option('CLASS_VERSION'),
    description: 'Class version to register with Cereal',
)
conf_data.set(
    'ERROR_MAP_YAML',
    get_option('ERROR_MAP_YAML'),
    description: 'YAML filepath containing error object paths',
)
conf_data.set(
    'JFFS_CORE_FILE_WORKAROUND',
    get_option('jffs-workaround').allowed(),
    description: 'Turn on jffs workaround for core file',
)
conf_data.set(
    'JFFS_SPACE_CALC_INACCURACY_OFFSET_WORKAROUND_PERCENT',
    get_option('JFFS_SPACE_CALC_INACCURACY_OFFSET_WORKAROUND_PERCENT'),
    description: 'Turn on jffs workaround for inaccurate space calculation',
)
conf_data.set(
    'FAULTLOG_DUMP_EXTENSION',
    get_option('faultlog-dump-extension').enabled(),
    description: 'FaultLog dump extension',
)
conf_data.set_quoted(
    'FAULTLOG_DUMP_OBJ_ENTRY',
    get_option('FAULTLOG_DUMP_OBJ_ENTRY'),
    description: 'The Fault Log dump entry DBus object path',
)
conf_data.set_quoted(
    'FAULTLOG_DUMP_OBJPATH',
    get_option('FAULTLOG_DUMP_OBJPATH'),
    description: 'The Fault Log Dump manager Dbus path',
)
conf_data.set_quoted(
    'FAULTLOG_DUMP_PATH',
    get_option('FAULTLOG_DUMP_PATH'),
    description: 'Directory where fault logs are placed',
)
conf_data.set(
    'BMC_DUMP_ROTATE_CONFIG',
    get_option('dump-rotate-config').allowed(),
    description: 'Turn on rotate config for bmc dump',
)
conf_data.set(
    'FDR_DUMP_EXTENSION',
    get_option('fdr-dump-extension').enabled(),
    description: 'FDR dump extension',
)
# Add FDR dump configuration values to main config.h
conf_data.set_quoted(
    'FDR_DUMP_BIN_PATH',
    get_option('FDR_DUMP_BIN_PATH'),
    description: 'The path of FDR dump script',
)
conf_data.set_quoted(
    'FDR_DUMP_OBJPATH',
    get_option('FDR_DUMP_OBJPATH'),
    description: 'The FDR dump manager D-Bus object path',
)
conf_data.set_quoted(
    'FDR_DUMP_OBJ_ENTRY',
    get_option('FDR_DUMP_OBJ_ENTRY'),
    description: 'The FDR dump entry D-Bus object path',
)
conf_data.set(
    'FDR_DUMP_MAX_LIMIT',
    get_option('FDR_DUMP_MAX_LIMIT'),
    description: 'Total FDR dumps to be retained on bmc',
)
conf_data.set_quoted(
    'FDR_DUMP_PATH',
    get_option('FDR_DUMP_PATH'),
    description: 'Directory where FDR dumps are placed',
)
conf_data.set(
    'VHMC_HOST',
    get_option('vhmc-host').enabled(),
    description: 'vHMC host support (ContainerRuntimeMetrics OEM BMC dump)',
)
conf_data.set_quoted(
    'BMC_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE',
    get_option('BMC_DUMP_OEM_DIAGNOSTIC_ALLOWABLE_TYPE'),
    description: 'OEM diagnostic data allowable values for BMC (Manager) dump',
)
conf_data.set(
    'FDR_DUMP_MAX_SIZE',
    get_option('FDR_DUMP_MAX_SIZE'),
    description: 'Maximum size of one FDR dump in kilo bytes',
)
conf_data.set(
    'FDR_DUMP_MIN_SPACE_REQD',
    get_option('FDR_DUMP_MIN_SPACE_REQD'),
    description: 'Minimum space required for one FDR dump in kilo bytes',
)
conf_data.set(
    'FDR_DUMP_TOTAL_SIZE',
    get_option('FDR_DUMP_TOTAL_SIZE'),
    description: 'Total size of the dump in kilo bytes',
)
conf_data.set(
    'FDR_DUMP_ROTATION',
    get_option('fdr-dump-rotation').enabled(),
    description: 'Rotate dump when total size of dumps exceed the quota',
)

# Add nsm-dump-tool configuration values to main config.h
conf_data.set10(
    'NSM_DISAMBIGUATE_NET_ADAPTER_LEAVES',
    get_option('nsm-disambiguate-net-adapter-leaves').enabled(),
    description: 'Disambiguate duplicate NSM NetworkAdapter leaves using the parent chassis',
)
conf_data.set(
    'NSM_DUMP_OBJECT_WAIT_TIMEOUT_SEC',
    get_option('NSM_DUMP_OBJECT_WAIT_TIMEOUT_SEC'),
    description: 'Seconds nsm-dump-tool waits for a device DebugInfo object',
)
conf_data.set(
    'NSM_DUMP_OBJECT_WAIT_INTERVAL_SEC',
    get_option('NSM_DUMP_OBJECT_WAIT_INTERVAL_SEC'),
    description: 'Seconds between DebugInfo object re-checks while waiting',
)

# Add ROT dump configuration values to main config.h
conf_data.set_quoted(
    'ROT_DUMP_MCTP_EID_CSV_PATH',
    get_option('ROT_DUMP_MCTP_EID_CSV_PATH'),
    description: 'Path to the MCTP EID CSV file used by the ROT dump collector',
)

# Add Fault Log dump configuration values to main config.h
conf_data.set_quoted(
    'CPER_DUMP_BIN_PATH',
    get_option('CPER_DUMP_BIN_PATH'),
    description: 'The path of cper dump script',
)
conf_data.set(
    'FAULTLOG_DUMP_MAX_LIMIT',
    get_option('FAULTLOG_DUMP_MAX_LIMIT'),
    description: 'Total fault log dumps to be retained on bmc',
)
conf_data.set(
    'FAULTLOG_DUMP_MAX_SIZE',
    get_option('FAULTLOG_DUMP_MAX_SIZE'),
    description: 'Maximum size of one fault log dump in kilo bytes',
)
conf_data.set(
    'FAULTLOG_DUMP_MIN_SPACE_REQD',
    get_option('FAULTLOG_DUMP_MIN_SPACE_REQD'),
    description: 'Minimum space required for one fault log dump in kilo bytes',
)
conf_data.set(
    'FAULTLOG_DUMP_TOTAL_SIZE',
    get_option('FAULTLOG_DUMP_TOTAL_SIZE'),
    description: 'Total size of the dump in kilo bytes',
)

# Add PCore dump configuration values to main config.h
conf_data.set(
    'PCORE_DUMP',
    get_option('pcore-dump').enabled(),
    description: 'PCoreDump diagnostic type for raw per-PCore CPU dumps',
)
# PCoreDump runs /usr/bin/cpu-diagnostic-dump in PCore mode; without it the
# binary would not be installed.
if get_option('pcore-dump').enabled() and not get_option(
    'cpu-diagnostic-dump',
).enabled()
    error('pcore-dump requires cpu-diagnostic-dump')
endif
# CPU diagnostic tools: feature option -> source folder (= installed binary).
# Adding a CPU = a new folder, a feature option, and one line here.
cpu_diag_tools = {
    'cpu-diagnostic-dump': 'cpu-diagnostic-dump',
    'grace-cpu-diagnostic-dump': 'grace-cpu-diagnostic-dump',
}
cpu_diag_bin = ''
foreach opt, tool : cpu_diag_tools
    if get_option(opt).enabled()
        if cpu_diag_bin != ''
            error('Only one CPU diagnostic tool can be enabled at a time')
        endif
        cpu_diag_bin = get_option('prefix') / get_option('bindir') / tool
    endif
endforeach
conf_data.set_quoted(
    'CPU_DIAG_BIN',
    cpu_diag_bin,
    description: 'Installed path of the enabled CPU diagnostic tool, or empty',
)
conf_data.set(
    'PCORE_DUMP_COLLECTION_TIMEOUT',
    get_option('PCORE_DUMP_COLLECTION_TIMEOUT'),
    description: 'Seconds to wait for each staged PCore payload',
)

if cpp.has_header('poll.h')
    add_project_arguments('-DPLDM_HAS_POLL=1', language: 'cpp')
endif

configure_file(configuration: conf_data, output: 'config.h')

# Dreport configuration file (dreport.conf) generation

dreport_conf = configuration_data()
dreport_conf.set('DUMP_COMPRESSION', get_option('dump-compression-algorithm'))
dreport_conf.set('DUMP_STAGING_DIR', get_option('dump-staging-dir'))

configure_file(
    input: 'tools/dreport.d/dreport.conf.in',
    output: 'dreport.conf',
    configuration: dreport_conf,
    install: true,
    install_dir: get_option('datadir') / 'dreport.d',
)

dump_types_yaml_files = []

# Dump types YAML file
dump_types_yaml_files += {
    'input': 'example_dump_types.yaml',
    'output': 'dump_types.yaml',
}

# Copy and combine YAML files
concatenate_command = 'cat '
combined_yaml_file = 'combined_dump_types.yaml'

foreach yaml_file : dump_types_yaml_files
    configure_file(
        input: yaml_file.get('input'),
        output: yaml_file.get('output'),
        copy: true,
    )
    concatenate_command += meson.project_build_root() + '/' + yaml_file.get(
        'output',
    ) + ' '
endforeach

concatenate_command += '> ' + meson.project_build_root() + '/' + combined_yaml_file
run_command('sh', '-c', concatenate_command, check: true)

python = find_program('python3')
map_gen_file_loc = meson.project_source_root()
map_gen_file_loc += '/map_gen.py'

dump_types_hpp = custom_target(
    'dump_types.hpp',
    command: [
        python,
        map_gen_file_loc,
        '-i',
        meson.project_build_root() + '/' + combined_yaml_file,
        '-j',
        get_option('ERROR_MAP_YAML'),
        '-t',
        'dump_types.hpp.mako',
        '-o',
        'dump_types.hpp',
    ],
    depend_files: [
        'dump_types.hpp.mako',
        'map_gen.py',
        meson.project_build_root() + '/' + combined_yaml_file,
        get_option('ERROR_MAP_YAML'),
    ],
    output: 'dump_types.hpp',
)

dump_types_cpp = custom_target(
    'dump_types.cpp',
    command: [
        python,
        map_gen_file_loc,
        '-i',
        meson.project_build_root() + '/' + combined_yaml_file,
        '-j',
        get_option('ERROR_MAP_YAML'),
        '-t',
        'dump_types.cpp.mako',
        '-o',
        'dump_types.cpp',
    ],
    depend_files: [
        'dump_types.cpp.mako',
        'map_gen.py',
        meson.project_build_root() + '/' + combined_yaml_file,
        get_option('ERROR_MAP_YAML'),
    ],
    output: 'dump_types.cpp',
)

phosphor_dump_manager_sources = [
    'dump_entry.cpp',
    'dump_manager.cpp',
    'dump_manager_bmc.cpp',
    'dump_manager_main.cpp',
    'dump_serialize.cpp',
    'elog_watch.cpp',
    dump_types_hpp,
    dump_types_cpp,
    'watch.cpp',
    'bmc_dump_entry.cpp',
    'dump_utils.cpp',
    'dump_offload.cpp',
    'dump_manager_faultlog.cpp',
    'faultlog_dump_entry.cpp',
]

phosphor_dump_manager_dependency = [
    phosphor_dbus_interfaces_dep,
    sdbusplus_dep,
    sdeventplus_dep,
    phosphor_logging_dep,
    cereal_dep,
    nlohmann_json_dep,
]

phosphor_dump_manager_install = true

phosphor_dump_manager_incdir = []

# To get host transport based interface to take respective host
# dump actions. It will contain required sources and dependency
# list for phosphor_dump_manager.
subdir('host-transport-extensions')

#pick any architecture specific dumps
subdir('dump-extensions')

# The BMC<->HMC I2C mailbox tools. 'auto' leaves them out of OpenPower builds.
openpower_dumps = get_option('openpower-dumps-extension').allowed()
i2c_dump_tools = get_option('i2c-dump-tools').disable_auto_if(openpower_dumps)
hmc_mailbox = get_option('hmc-mailbox').disable_auto_if(openpower_dumps)
if i2c_dump_tools.allowed() or hmc_mailbox.allowed()
    subdir('i2c-dump-tools')
endif

subdir('service_files')

phosphor_dump_monitor_sources = [
    dump_types_hpp,
    'core_manager.cpp',
    'core_manager_main.cpp',
    'watch.cpp',
]

phosphor_dump_monitor_dependency = [
    phosphor_dbus_interfaces_dep,
    phosphor_logging_dep,
    sdeventplus_dep,
]

phosphor_dump_monitor_install = true

phosphor_dump_monitor_incdir = []

phosphor_ramoops_monitor_sources = [
    dump_types_hpp,
    'ramoops_manager.cpp',
    'ramoops_manager_main.cpp',
    'watch.cpp',
]

phosphor_ramoops_monitor_dependency = [
    phosphor_dbus_interfaces_dep,
    phosphor_logging_dep,
    sdeventplus_dep,
]

phosphor_ramoops_monitor_install = true

phosphor_ramoops_monitor_incdir = []

phosphor_kdump_monitor_sources = [
    dump_types_hpp,
    'kdump_manager.cpp',
    'kdump_manager_main.cpp',
]

phosphor_kdump_monitor_dependency = [
    phosphor_dbus_interfaces_dep,
    phosphor_logging_dep,
    sdeventplus_dep,
]

phosphor_kdump_monitor_install = true

phosphor_kdump_monitor_incdir = []

executables = [
    [
        'phosphor-dump-manager',
        phosphor_dump_manager_sources,
        phosphor_dump_manager_dependency,
        phosphor_dump_manager_install,
        phosphor_dump_manager_incdir,
    ],
    [
        'phosphor-dump-monitor',
        phosphor_dump_monitor_sources,
        phosphor_dump_monitor_dependency,
        phosphor_dump_monitor_install,
        phosphor_dump_monitor_incdir,
    ],
    [
        'phosphor-ramoops-monitor',
        phosphor_ramoops_monitor_sources,
        phosphor_ramoops_monitor_dependency,
        phosphor_ramoops_monitor_install,
        phosphor_ramoops_monitor_incdir,
    ],
    [
        'phosphor-kdump-monitor',
        phosphor_kdump_monitor_sources,
        phosphor_kdump_monitor_dependency,
        phosphor_kdump_monitor_install,
        phosphor_kdump_monitor_incdir,
    ],
]

foreach executable : executables
    binary = executable(
        executable[0],
        executable[1],
        dependencies: executable[2],
        install: executable[3],
        include_directories: executable[4],
        install_dir: get_option('libexecdir') / 'phosphor-debug-collector',
    )
endforeach

subdir('create-dump-dbus')

# Build nsm-dump-tool when the feature is enabled, or when tests are enabled so
# that CI always compiles it and catches breakages even though it is not
# installed by default. Installation is still gated on the feature option (see
# nsm-dump-tool/meson.build).
if get_option('nsm-dump-tool').allowed() or get_option('tests').allowed()
    subdir('nsm-dump-tool')
endif

foreach opt, tool : cpu_diag_tools
    if get_option(opt).enabled()
        subdir(tool)
    endif
endforeach

unit_subs = configuration_data()
unit_subs.set('bindir', join_paths(get_option('prefix'), get_option('bindir')))
systemd_system_unit_dir = dependency('systemd').get_variable(
    'systemd_system_unit_dir',
    pkgconfig_define: ['prefix', get_option('prefix')],
)
foreach u : unit_files
    configure_file(
        configuration: unit_subs,
        input: u.get('input'),
        install: true,
        install_dir: systemd_system_unit_dir,
        output: u.get('output'),
    )
endforeach

if get_option('tests').allowed()
    subdir('test')
endif
