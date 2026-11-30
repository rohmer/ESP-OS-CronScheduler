cmake_minimum_required(VERSION 3.22)
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../../components/cron_scheduler"
                         "${CMAKE_CURRENT_LIST_DIR}/../../third_party/freertos")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espos_cron_example)
