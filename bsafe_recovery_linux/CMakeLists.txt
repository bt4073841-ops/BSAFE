# Linux (and eventually cross-compile) target for bsafe-recovery CLI.
# Design: docs/developer/bsafe/RECOVERY_LINUX_PORT.md
cmake_minimum_required(VERSION 3.16)
project(bsafe_recovery_linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(bsafe-recovery
  src/main.cpp
)

target_compile_definitions(bsafe-recovery PRIVATE BSAFE_RECOVERY_LINUX_STUB=1)

install(TARGETS bsafe-recovery RUNTIME DESTINATION bin)
