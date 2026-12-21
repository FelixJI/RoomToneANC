if(ROOMTONE_BOARD STREQUAL "cardputer_adv")
    set(backend cardputer_adv)
elseif(ROOMTONE_BOARD STREQUAL "atoms3r_v1b_a166")
    set(backend a166)
endif()
idf_component_register(SRCS "main.cpp" "${backend}.cpp" "../runtime/runtime.cpp"
                        "../../dsp/control/control.cpp" "../../dsp/tracker/tracker.cpp"
                        INCLUDE_DIRS "../audio" "../board"
                        PRIV_REQUIRES esp_driver_i2c esp_driver_i2s)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
# Retain only the selected entry, without scheduling microphone I/O at boot.
target_compile_definitions(${COMPONENT_LIB} PRIVATE ROOMTONE_${backend}=1)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=${backend}_run_muted"
    "-Wl,--undefined=roomtone_protect" "-Wl,--undefined=roomtone_process" "-Wl,--undefined=roomtone_audio")
