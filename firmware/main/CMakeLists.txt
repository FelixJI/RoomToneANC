if(ROOMTONE_BOARD STREQUAL "cardputer_adv")
    set(backend cardputer_adv)
    set(extras "../diagnostics/diagnostics.cpp")
elseif(ROOMTONE_BOARD STREQUAL "atoms3r_v1b_a166")
    set(backend a166)
endif()
if(ROOMTONE_VARIANT STREQUAL "standalone")
    list(APPEND extras "../update/idf.cpp")
endif()
if(NOT DEFINED ROOMTONE_LOCAL_IO)
    set(ROOMTONE_LOCAL_IO 0)
elseif(NOT ROOMTONE_LOCAL_IO MATCHES "^[01]$")
    message(FATAL_ERROR "ROOMTONE_LOCAL_IO must be 0 or 1")
endif()
idf_component_register(SRCS "main.cpp" "${backend}.cpp" "../runtime/runtime.cpp" ${extras}
                        "../web/service.cpp" "../web/https.cpp"
                        "../../dsp/control/control.cpp" "../../dsp/tracker/tracker.cpp"
                        INCLUDE_DIRS "../audio" "../board" "../ui"
                        EMBED_TXTFILES "../web/index.html" "../web/app.js"
                        PRIV_REQUIRES fatfs sdmmc esp_driver_sdspi esp_wifi esp_netif esp_event esp_driver_usb_serial_jtag esp_timer esp_driver_i2c esp_driver_i2s esp_https_server esp_app_format esp_hw_support app_update bootloader_support esp_partition spi_flash esp_driver_spi esp_driver_gpio)
if(ROOMTONE_INTEGRATED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ROOMTONE_INTEGRATED=1 ROOMTONE_LOCAL_IO=${ROOMTONE_LOCAL_IO})
endif()
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=roomtone_web")
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
# Retain only the selected entry, without scheduling microphone I/O at boot.
target_compile_definitions(${COMPONENT_LIB} PRIVATE ROOMTONE_${backend}=1)
if(ROOMTONE_VARIANT STREQUAL "launcher")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ROOMTONE_LAUNCHER=1)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=roomtone_launcher_finish")
else()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ROOMTONE_STANDALONE=1)
endif()
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=${backend}_run_muted"
    "-Wl,--undefined=roomtone_protect" "-Wl,--undefined=roomtone_process" "-Wl,--undefined=roomtone_audio")
if(ROOMTONE_BOARD STREQUAL "cardputer_adv")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=roomtone_diagnostics"
        "-Wl,--undefined=roomtone_screen" "-Wl,--undefined=roomtone_summary")
endif()
