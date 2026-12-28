idf_component_register(SRCS "mic.cpp"
    INCLUDE_DIRS "../../../../firmware/board" "../../../../firmware/audio"
                 "../../../../firmware/main" "../../atom/main"
    PRIV_REQUIRES esp_driver_gpio esp_driver_spi esp_driver_i2c esp_driver_i2s esp_timer)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
if(ATOM_HUM OR ATOM_HUM_FLASH)
    if(ATOM_HUM_FLASH)
        idf_component_optional_requires(PRIVATE nvs_flash esp_partition)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ATOM_HUM_FLASH=1)
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ATOM_HUM=1)
    target_compile_options(${COMPONENT_LIB} PRIVATE -O2)
elseif(ATOM_INIT_DIAG)
    target_sources(${COMPONENT_LIB} PRIVATE diag.cpp)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ATOM_INIT_DIAG=1)
    foreach(fn i2c_new_master_bus i2c_master_bus_add_device i2c_master_transmit
               i2c_master_transmit_receive i2s_new_channel i2s_channel_init_std_mode
               i2s_channel_register_event_callback i2s_channel_enable)
        target_link_options(${COMPONENT_LIB} INTERFACE "LINKER:--wrap=${fn}")
    endforeach()
endif()
