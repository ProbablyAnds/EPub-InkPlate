cmake_minimum_required(VERSION 3.16)
# Provide a local checkout of MicroLink ebfd26ac770422f84492756efc298a11363d0f30.
if(NOT DEFINED MICROLINK_ROOT)
  message(FATAL_ERROR "Set MICROLINK_ROOT to the pinned MicroLink checkout")
endif()
set(EXTRA_COMPONENT_DIRS "${MICROLINK_ROOT}/components/microlink")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(reader_native_probe)
