# Profile build only, never a release: CPU time per task (console `mem cpu [seconds]`). It reads a
# timer on every task switch. Use its own build folder and sdkconfig, so the normal ones don't change:
#   idf.py -B build_profile -D SDKCONFIG=build_profile/sdkconfig "-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.profile" build
CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y
