# esp32-amiga-drive - ESP-IDF 6.1 project (plain ESP-IDF, no Arduino).
cmake_minimum_required(VERSION 3.16)

# Firmware version: version.txt (ESP-IDF reads it as PROJECT_VER).
# Local components: the Greaseweazle protocol, its USB device stack, the MFM/flux track engine,
# disk sets, event log, built-in media reader, settings registry, log ring, IP allowlist and web
# helpers (the captive DNS reply), image checksums, the library (disks and collections) and the
# storage volumes' path scheme (internal and SD card), the software catalogue's reader, and the
# RFID reader's driver (RC522) and tag tracker, the label prompt builder, the touch logo's logic and the backups' tar reader and writer.
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/lib/AmigaMfm
    ${CMAKE_CURRENT_LIST_DIR}/lib/DiskSet
    ${CMAKE_CURRENT_LIST_DIR}/lib/JsonAlloc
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
    ${CMAKE_CURRENT_LIST_DIR}/lib/StoragePaths
    ${CMAKE_CURRENT_LIST_DIR}/lib/AmigaDb
    ${CMAKE_CURRENT_LIST_DIR}/lib/Rc522
    ${CMAKE_CURRENT_LIST_DIR}/lib/RfidTracker
    ${CMAKE_CURRENT_LIST_DIR}/lib/LabelPrompt
    ${CMAKE_CURRENT_LIST_DIR}/lib/TouchKey
    ${CMAKE_CURRENT_LIST_DIR}/lib/Tar
    ${CMAKE_CURRENT_LIST_DIR}/lib/DriveSynth)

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

# The software catalogue (docs/DESIGN.md, "Catalogue"): catalogue/amiga_min.json converted by
# tools/build_amigadb.py into build/amigadb.bin for the 'amigadb' partition, flashed with
# `idf.py -p COMx amigadb-flash`. Built by every `idf.py build` (only when the JSON or the script
# changed), so the host tests (test_amigadb) find it. Not part of `idf.py flash`: 4.6 MB that
# never changes. The converter fails, and writes nothing, if the counts aren't the known ones or
# the file doesn't fit the partition. Python 3.13 and the IDF's 3.15 (Unicode 15.1 and 17.0) give
# byte-identical files, so the IDF's Python runs it.
idf_build_get_property(idf_python PYTHON)
partition_table_get_partition_info(amigadb_size "--partition-name amigadb" "size")
set(amigadb_image "${CMAKE_BINARY_DIR}/amigadb.bin")
add_custom_command(
    OUTPUT "${amigadb_image}"
    COMMAND ${idf_python} "${CMAKE_CURRENT_LIST_DIR}/tools/build_amigadb.py"
            --in "${CMAKE_CURRENT_LIST_DIR}/catalogue/amiga_min.json" --out "${amigadb_image}"
            --summary --max-size ${amigadb_size}
    DEPENDS "${CMAKE_CURRENT_LIST_DIR}/catalogue/amiga_min.json" "${CMAKE_CURRENT_LIST_DIR}/tools/build_amigadb.py"
    COMMENT "Building the software catalogue (amigadb.bin)"
    VERBATIM)
add_custom_target(amigadb_image ALL DEPENDS "${amigadb_image}")
esp_partition_register_target(amigadb "${amigadb_image}" ALWAYS_PLAINTEXT DEPENDS amigadb_image)
