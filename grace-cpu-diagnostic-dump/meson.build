incdir = include_directories('..')
sources = ['main.cpp']

executable(
    'grace-cpu-diagnostic-dump',
    sources,
    dependencies: [sdbusplus_dep, phosphor_logging_dep, nlohmann_json_dep],
    include_directories: incdir,
    install: true,
)
