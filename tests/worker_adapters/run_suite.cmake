# SPDX-License-Identifier: GPL-3.0-only
include("${CMAKE_CURRENT_LIST_DIR}/verify_subjects.cmake")
if(NOT DEFINED WORKER_ADAPTER_EXECUTABLE)
    message(FATAL_ERROR "A native adapter test executable is required")
endif()
execute_process(COMMAND "${WORKER_ADAPTER_EXECUTABLE}" RESULT_VARIABLE result)
if(NOT result STREQUAL "0")
    message(FATAL_ERROR "Actual adapter regression failed: ${result}")
endif()
