# SPDX-License-Identifier: GPL-3.0-only
# Include with add_subdirectory(tests/worker_adapters) after project libraries.
if(NOT BUILD_TESTING)
    return()
endif()
foreach(required IN ITEMS credential_session upload_flow sd_sessions)
    if(NOT TARGET ${required})
        message(FATAL_ERROR "Worker adapter tests require the project ${required} target")
    endif()
endforeach()
find_package(Threads REQUIRED)
get_target_property(_worker_adapter_root credential_session SOURCE_DIR)
set(_worker_adapter_subjects "${CMAKE_CURRENT_BINARY_DIR}/subjects")
include("${CMAKE_CURRENT_LIST_DIR}/subjects.cmake")
set(_worker_adapter_manifest "{\n  \"schema\": 1,\n  \"files\": [")
set(_worker_adapter_separator "")
foreach(relative IN LISTS WORKER_ADAPTER_SUBJECT_FILES)
    set(source "${_worker_adapter_root}/${relative}")
    set(subject "${_worker_adapter_subjects}/${relative}")
    get_filename_component(directory "${subject}" DIRECTORY)
    file(MAKE_DIRECTORY "${directory}")
    # Never include production actor CPP directly: its quoted sibling includes
    # would otherwise find real hardware headers before the fake SDK.
    configure_file("${source}" "${subject}" COPYONLY)
    file(SHA256 "${source}" source_hash)
    file(SHA256 "${subject}" subject_hash)
    if(NOT source_hash STREQUAL subject_hash)
        message(FATAL_ERROR "COPYONLY changed production subject bytes: ${relative}")
    endif()
    string(APPEND _worker_adapter_manifest
        "${_worker_adapter_separator}\n    {\"file\":\"${relative}\",\"source_sha256\":\"${source_hash}\",\"copy_sha256\":\"${subject_hash}\"}")
    set(_worker_adapter_separator ",")
endforeach()
string(APPEND _worker_adapter_manifest "\n  ]\n}\n")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/subject-hashes.json" "${_worker_adapter_manifest}")
add_custom_target(worker_adapters_subject_identity
    COMMAND "${CMAKE_COMMAND}"
        "-DWORKER_ADAPTER_SOURCE_ROOT=${_worker_adapter_root}"
        "-DWORKER_ADAPTER_SUBJECTS=${_worker_adapter_subjects}"
        -P "${CMAKE_CURRENT_LIST_DIR}/verify_subjects.cmake"
    VERBATIM)
add_library(worker_adapters_context INTERFACE)
target_compile_features(worker_adapters_context INTERFACE cxx_std_17)
target_compile_options(worker_adapters_context INTERFACE
    -Wall -Wextra -Wpedantic -Werror -UNDEBUG)
target_include_directories(worker_adapters_context BEFORE INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/fakes"
    "${_worker_adapter_subjects}"
    "${_worker_adapter_subjects}/core"
    "${_worker_adapter_root}/core"
    "${_worker_adapter_root}/apps/wardrive/include")
if(TWATCH_ENABLE_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(worker_adapters_context INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(worker_adapters_context INTERFACE -fsanitize=address,undefined)
endif()
target_link_libraries(worker_adapters_context INTERFACE Threads::Threads)
add_library(worker_adapters_vault_subject STATIC
    "${_worker_adapter_subjects}/adapters/arduino/vault_actor.cpp")
target_link_libraries(worker_adapters_vault_subject PUBLIC worker_adapters_context credential_session)
add_library(worker_adapters_sd_subject STATIC
    "${_worker_adapter_subjects}/adapters/arduino/sd_session_worker.cpp")
target_link_libraries(worker_adapters_sd_subject PUBLIC worker_adapters_context sd_sessions)
add_library(worker_adapters_upload_subject STATIC
    "${_worker_adapter_subjects}/adapters/arduino/complete_upload_actor.cpp")
target_link_libraries(worker_adapters_upload_subject PUBLIC
    worker_adapters_context worker_adapters_sd_subject upload_flow)
foreach(subject IN ITEMS worker_adapters_vault_subject worker_adapters_sd_subject worker_adapters_upload_subject)
    add_dependencies(${subject} worker_adapters_subject_identity)
endforeach()
function(worker_adapter_suite name source)
    set(target "worker_adapters_${name}_tests")
    add_executable(${target} "${source}")
    target_link_libraries(${target} PRIVATE worker_adapters_context ${ARGN})
    add_dependencies(${target} worker_adapters_subject_identity)
    add_test(NAME "worker_adapters_${name}"
        COMMAND "${CMAKE_COMMAND}"
            "-DWORKER_ADAPTER_SOURCE_ROOT=${_worker_adapter_root}"
            "-DWORKER_ADAPTER_SUBJECTS=${_worker_adapter_subjects}"
            "-DWORKER_ADAPTER_EXECUTABLE=$<TARGET_FILE:${target}>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/run_suite.cmake")
    set_tests_properties("worker_adapters_${name}" PROPERTIES
        LABELS "worker_adapters" TIMEOUT 30)
    set_property(GLOBAL APPEND PROPERTY WORKER_ADAPTER_TEST_TARGETS "${target}")
endfunction()
worker_adapter_suite(pool slot_pool_tests.cpp)
worker_adapter_suite(lifecycle lifecycle_tests.cpp)
worker_adapter_suite(vault adapter_memory_tests.cpp worker_adapters_vault_subject)
worker_adapter_suite(sd_drain sd_worker_lifecycle_tests.cpp worker_adapters_sd_subject)
worker_adapter_suite(sd_field sd_field_work_tests.cpp worker_adapters_sd_subject)
worker_adapter_suite(sd_observer sd_record_observer_tests.cpp worker_adapters_sd_subject)
worker_adapter_suite(sd_close_ack sd_observer_close_tests.cpp worker_adapters_sd_subject)
worker_adapter_suite(upload upload_worker_lifecycle_tests.cpp worker_adapters_upload_subject)
get_property(_worker_adapter_tests GLOBAL PROPERTY WORKER_ADAPTER_TEST_TARGETS)
add_custom_target(worker_adapters_tests DEPENDS ${_worker_adapter_tests})
