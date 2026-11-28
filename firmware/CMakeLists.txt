# esp32-amiga-drive - ESP-IDF 6.1 project (plain ESP-IDF, no Arduino).
cmake_minimum_required(VERSION 3.16)

# Firmware version: version.txt (ESP-IDF reads it as PROJECT_VER).
# Local components: the Greaseweazle protocol, its USB device stack, the MFM/flux track engine,
# disk sets, event log, built-in media reader, settings registry, log ring, IP allowlist and web
# helpers (the captive DNS reply), image checksums, the library (disks and collections) and the
# storage volumes' path scheme (internal and SD card).
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/lib/AmigaMfm
    ${CMAKE_CURRENT_LIST_DIR}/lib/DiskSet
    ${CMAKE_CURRENT_LIST_DIR}/lib/GwProtocol
    ${CMAKE_CURRENT_LIST_DIR}/lib/GwUsb
    ${CMAKE_CURRENT_LIST_DIR}/lib/EventLog
    ${CMAKE_CURRENT_LIST_DIR}/lib/BuiltinMedia
    ${CMAKE_CURRENT_LIST_DIR}/lib/Settings
    ${CMAKE_CURRENT_LIST_DIR}/lib/LogRing
    ${CMAKE_CURRENT_LIST_DIR}/lib/IpAllowlist
    ${CMAKE_CURRENT_LIST_DIR}/lib/WebUtil
    ${CMAKE_CURRENT_LIST_DIR}/lib/AdfFormat
    ${CMAKE_CURRENT_LIST_DIR}/lib/Library
    ${CMAKE_CURRENT_LIST_DIR}/lib/StoragePaths)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

project(esp32-amiga-drive)

# LittleFS image of data/ for the 'spiffs' partition, flashed with `idf.py -p COMx spiffs-flash`.
# Deliberately not part of `idf.py flash`: it replaces everything stored on the drive (disks
# saved from the Amiga, images copied in over USB).
# joltwallet/littlefs has littlefs_create_partition_image(), but it runs littlefs-python under the
# IDF's own Python, and on Windows that is 3.15, for which littlefs-python has no wheel (it would
# need MSVC). So the same tool, at the version the component pins, runs in a venv made from
# Python 3.13 (`py install 3.13`). Override with -DLITTLEFS_PYTHON=<python> (a CMake list).
if(NOT LITTLEFS_PYTHON)
    if(CMAKE_HOST_WIN32)
        set(LITTLEFS_PYTHON py -V:3.13)
    else()
        set(LITTLEFS_PYTHON python3)
    endif()
endif()
idf_component_get_property(lfs_dir joltwallet__littlefs COMPONENT_DIR)
partition_table_get_partition_info(lfs_size "--partition-name spiffs" "size")
set(lfs_venv "${CMAKE_BINARY_DIR}/littlefs_venv")
if(CMAKE_HOST_WIN32)
    set(lfs_python "${lfs_venv}/Scripts/python.exe")
else()
    set(lfs_python "${lfs_venv}/bin/python")
endif()
set(lfs_image "${CMAKE_BINARY_DIR}/spiffs_data.bin")
add_custom_command(
    OUTPUT "${lfs_venv}/installed.stamp"
    COMMAND ${LITTLEFS_PYTHON} -m venv "${lfs_venv}"
    COMMAND "${lfs_python}" -m pip install -q -r "${lfs_dir}/image-building-requirements.txt"
    COMMAND ${CMAKE_COMMAND} -E touch "${lfs_venv}/installed.stamp"
    DEPENDS "${lfs_dir}/image-building-requirements.txt"
    COMMENT "Creating the littlefs-python venv"
    VERBATIM)
# Always rebuilt when flashed: CMake can't watch the contents of data/.
add_custom_target(littlefs_image
    COMMAND "${lfs_python}" -m littlefs create "${CMAKE_CURRENT_LIST_DIR}/data" "${lfs_image}"
            --fs-size=${lfs_size} --name-max=${CONFIG_LITTLEFS_OBJ_NAME_LEN} --block-size=4096
    DEPENDS "${lfs_venv}/installed.stamp"
    COMMENT "Building the LittleFS image of data/"
    VERBATIM)
esp_partition_register_target(spiffs "${lfs_image}" ALWAYS_PLAINTEXT DEPENDS littlefs_image)
