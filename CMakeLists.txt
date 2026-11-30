idf_component_register(SRCS "src/CronSchedule.cpp" "src/CronScheduler.cpp" "src/CronStartup.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES freertos esp_common
                       PRIV_REQUIRES esp_timer esp_system log
                       WHOLE_ARCHIVE TRUE)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
