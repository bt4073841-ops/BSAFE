# Linux (and eventually cross-compile) target for bsafe-recovery CLI.
# Design: docs/developer/bsafe/RECOVERY_LINUX_PORT.md
#
# M1 ships a self-contained `list` (manifest scan) so CI can build without MSVC.
# Shared bsafe_engine linkage and index-backed "in repo" sizes come in a later milestone.

cmake_minimum_required(VERSION 3.16)
project(bsafe_recovery_linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(bsafe-recovery
  src/main.cpp
  src/parse_args.cpp
  src/cmd_list_local.cpp
  src/repo_preview_local.cpp
  src/manifest_meta.cpp
  src/disk_bsm_filter.cpp
)

target_include_directories(bsafe-recovery PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(NOT DEFINED BSAFE_VERSION_STR)
  set(BSAFE_VERSION_STR "0.0.0-dev")
endif()
target_compile_definitions(bsafe-recovery PRIVATE BSAFE_VERSION_STR="${BSAFE_VERSION_STR}")

if(MSVC)
  target_compile_options(bsafe-recovery PRIVATE /W3 /permissive-)
else()
  target_compile_options(bsafe-recovery PRIVATE -Wall -Wextra -Wpedantic)
endif()

install(TARGETS bsafe-recovery RUNTIME DESTINATION bin)

enable_testing()
add_test(
  NAME bsafe-recovery-list-smoke
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
)
add_test(
  NAME bsafe-recovery-repo-preview-smoke
  COMMAND bsafe-recovery repo-preview --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
)
set_tests_properties(bsafe-recovery-repo-preview-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "\"ok\":true"
)

add_test(
  NAME bsafe-recovery-list-telemetry-smoke
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo" --telemetry
)
set_tests_properties(bsafe-recovery-list-telemetry-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "RESULT\tOK"
)
