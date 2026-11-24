# Glue for Arduino-ESP32's USB classes (USB.h, USBMSC.h, USBHID*.h).
# Arduino expects an "arduino_tinyusb" component (normally vendored by esp32-arduino-lib-builder
# with a hathach/tinyusb checkout). Here the TinyUSB stack comes from the registry component
# espressif/tinyusb 0.21.0; this component only supplies tusb_config.h and the Kconfig options.
if(CONFIG_TINYUSB_ENABLED)
    idf_component_register(INCLUDE_DIRS "include"
                           REQUIRES espressif__tinyusb esp_rom freertos soc)
    # Arduino's core includes tusb.h but does not list espressif__tinyusb in its REQUIRES,
    # so hand the stack's include directory to it through this component.
    idf_component_get_property(tusb_dir espressif__tinyusb COMPONENT_DIR)
    target_include_directories(${COMPONENT_LIB} INTERFACE "${tusb_dir}/src")
    # (The stack itself also includes tusb_config.h; that is wired up in the top-level CMakeLists.txt,
    # because the espressif__tinyusb target does not exist yet while this file is processed.)
    target_compile_definitions(${COMPONENT_LIB} INTERFACE
        CFG_TUSB_MCU=OPT_MCU_ESP32S3 CFG_TUSB_DEBUG=${CONFIG_TINYUSB_DEBUG_LEVEL})
else()
    idf_component_register()
endif()
