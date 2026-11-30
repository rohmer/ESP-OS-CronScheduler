idf_component_register(SRCS "cron_runtime_smoke.cpp"
    PRIV_REQUIRES cron_scheduler espos_trace freertos esp_timer esp_system)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
