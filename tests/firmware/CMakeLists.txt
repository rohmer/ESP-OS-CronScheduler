cmake_minimum_required(VERSION 3.22)
get_filename_component(ESPOS_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(EXTRA_COMPONENT_DIRS
    "${ESPOS_ROOT}/components/cron_scheduler"
    "${ESPOS_ROOT}/components/espos_trace"
    "${ESPOS_ROOT}/third_party/freertos")
set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(espos_cron_runtime_smoke)
