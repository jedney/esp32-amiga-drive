# esp32-amiga-drive - ESP-IDF 6.1.0 project with Arduino-ESP32 3.3.12 as a component.
cmake_minimum_required(VERSION 3.16)

# Firmware version: version.txt (ESP-IDF reads it as PROJECT_VER).
# Local components: the Greaseweazle protocol, MFM/flux track engine, disk sets, event log,
# built-in media reader, and the arduino_tinyusb glue (tusb_config.h + Kconfig) that the Arduino
# USB classes need.
set(EXTRA_COMPONENT_DIRS
    ${CMAKE_CURRENT_LIST_DIR}/lib/AmigaMfm
    ${CMAKE_CURRENT_LIST_DIR}/lib/DiskSet
    ${CMAKE_CURRENT_LIST_DIR}/lib/GwProtocol
    ${CMAKE_CURRENT_LIST_DIR}/lib/EventLog
    ${CMAKE_CURRENT_LIST_DIR}/lib/BuiltinMedia
    ${CMAKE_CURRENT_LIST_DIR}/components/arduino_tinyusb)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

# Native USB port = TinyUSB device (one CDC: the Greaseweazle-compatible controller); console stays
# on the UART port.
idf_build_set_property(COMPILE_OPTIONS "-DARDUINO_USB_MODE=0;-DARDUINO_USB_CDC_ON_BOOT=0;-DBOARD_HAS_PSRAM" APPEND)

project(esp32-amiga-drive)

# Arduino-ESP32 3.3.12 predates IDF 6.1's esp_vfs_fat_register(conf, &fs) signature, and its USB
# library always compiles USBMSCFS.cpp. managed_components/ is downloaded, not kept in git, so the
# downloaded copy is patched here. Idempotent; a no-op once an Arduino-ESP32 release fixes it.
idf_component_get_property(arduino_dir espressif__arduino-esp32 COMPONENT_DIR)
set(msc_fs "${arduino_dir}/libraries/USB/src/USBMSCFS.cpp")
if(EXISTS "${msc_fs}")
    file(READ "${msc_fs}" msc_src)
    set(msc_old [=[  esp_err_t err = esp_vfs_fat_register(mountpoint, drv, max_files, &fs);
]=])
    set(msc_new [=[#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 1, 0)
  // esp32-amiga-drive patch: IDF 6.1 takes a config struct (Arduino-ESP32 3.3.12 predates it)
  const esp_vfs_fat_conf_t vfs_conf = {mountpoint, drv, (size_t)max_files};
  esp_err_t err = esp_vfs_fat_register(&vfs_conf, &fs);
#else
  esp_err_t err = esp_vfs_fat_register(mountpoint, drv, max_files, &fs);
#endif
]=])
    string(FIND "${msc_src}" "esp32-amiga-drive patch" msc_patched)
    string(FIND "${msc_src}" "${msc_old}" msc_found)
    if(msc_patched EQUAL -1 AND NOT msc_found EQUAL -1)
        string(REPLACE "${msc_old}" "${msc_new}" msc_src "${msc_src}")
        file(WRITE "${msc_fs}" "${msc_src}")
        message(STATUS "Patched Arduino-ESP32 USBMSCFS.cpp for ESP-IDF 6.1")
    endif()
endif()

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

# The registry TinyUSB stack includes tusb_config.h, which is supplied by components/arduino_tinyusb.
if(CONFIG_TINYUSB_ENABLED)
    idf_component_get_property(tusb_lib espressif__tinyusb COMPONENT_LIB)
    target_include_directories(${tusb_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/components/arduino_tinyusb/include")
    # Every SET_LINE_CODING must reach main/gw_device.cpp (a change to 10000 baud is Greaseweazle's
    # "clear comms" signal). Arduino's USBCDC owns tud_cdc_line_coding_cb and only forwards it to a
    # USBCDC object, which this project doesn't use, so TinyUSB's own call is renamed instead.
    target_compile_definitions(${tusb_lib} PRIVATE tud_cdc_line_coding_cb=gwdev_tud_cdc_line_coding_cb)
    # Arduino's USB library always compiles its USB host classes, so the stack needs its host
    # side too (espressif/tinyusb only builds the device sources).
    idf_component_get_property(tusb_dir espressif__tinyusb COMPONENT_DIR)
    target_sources(${tusb_lib} PRIVATE
        "${tusb_dir}/src/host/usbh.c"
        "${tusb_dir}/src/host/hub.c"
        "${tusb_dir}/src/class/cdc/cdc_host.c"
        "${tusb_dir}/src/class/hid/hid_host.c"
        "${tusb_dir}/src/class/msc/msc_host.c"
        "${tusb_dir}/src/class/midi/midi_host.c"
        "${tusb_dir}/src/portable/synopsys/dwc2/hcd_dwc2.c")
endif()
