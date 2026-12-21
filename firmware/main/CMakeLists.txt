idf_component_register(SRCS "main.cpp" "a166.cpp" INCLUDE_DIRS "../audio" "../board"
                        PRIV_REQUIRES esp_driver_i2c esp_driver_i2s)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
# Keep the offline bench entry linked without scheduling any microphone I/O at boot.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--undefined=a166_run_muted")
