# Linux (and eventually cross-compile) target for bsafe-recovery CLI.
# Design: docs/developer/bsafe/RECOVERY_LINUX_PORT.md
#
# Ships list / repo-preview / browse / get without MSVC bsafe_engine; optional OpenSSL for encrypted repos.
# Index-backed "in repo" sizes in `list` stay placeholders until engine links on POSIX.

cmake_minimum_required(VERSION 3.16)
project(bsafe_recovery_linux LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(bsafe-recovery
  src/main.cpp
  src/parse_args.cpp
  src/bdm_manifest_parse_linux.cpp
  src/cmd_list_disk_volumes_local.cpp
  src/cmd_list_local.cpp
  src/cmd_browse_local.cpp
  src/cmd_get_local.cpp
  src/cmd_restore_local.cpp
  src/disk_restore_linux.cpp
  src/cmd_verify_local.cpp
  src/pack_trailer_linux.cpp
  src/raw_image_writer_linux.cpp
  src/image_writer_linux.cpp
  src/image_writer_vhd_linux.cpp
  src/image_writer_vhdx_linux.cpp
  src/guid_random_linux.cpp
  src/restore_engine_linux.cpp
  src/sha256_linux.cpp
  src/manifest_seal_linux.cpp
  src/verify_engine_linux.cpp
  src/repo_preview_local.cpp
  src/manifest_meta.cpp
  src/manifest_resolve.cpp
  src/catalog_bscat.cpp
  src/catalog_builder_linux.cpp
  src/ms_xpress_huffman.cpp
  src/disk_bsm_filter.cpp
  src/crc32_linux.cpp
  src/index_map_linux.cpp
  src/manifest_io_linux.cpp
  src/chunk_read_linux.cpp
  src/volume_reader_linux.cpp
  src/repo_crypto_linux.cpp
  src/repo_escrow_linux.cpp
  src/recovery_decryption_key_linux.cpp
)

target_include_directories(bsafe-recovery PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")

if(NOT DEFINED BSAFE_VERSION_STR)
  set(BSAFE_VERSION_STR "0.1.0.0")
endif()
target_compile_definitions(bsafe-recovery PRIVATE BSAFE_VERSION_STR="${BSAFE_VERSION_STR}")

if(MSVC)
  target_compile_options(bsafe-recovery PRIVATE /W3 /permissive-)
else()
  target_compile_options(bsafe-recovery PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(BSAFE_LINUX_OPENSSL "Link OpenSSL for encrypted repos (get)" ON)
if(BSAFE_LINUX_OPENSSL)
  find_package(OpenSSL QUIET)
endif()
if(OpenSSL_FOUND)
  target_compile_definitions(bsafe-recovery PRIVATE BSAFE_HAVE_OPENSSL=1)
  target_link_libraries(bsafe-recovery PRIVATE OpenSSL::Crypto)
endif()

if(OpenSSL_FOUND)
  add_executable(bsafe-recovery-escrow-selftest
    test_escrow_roundtrip.cpp
    src/repo_escrow_linux.cpp
    src/repo_crypto_linux.cpp
    src/sha256_linux.cpp
  )
  target_include_directories(bsafe-recovery-escrow-selftest PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_compile_definitions(bsafe-recovery-escrow-selftest PRIVATE BSAFE_HAVE_OPENSSL=1)
  if(MSVC)
    target_compile_options(bsafe-recovery-escrow-selftest PRIVATE /W3 /permissive-)
  else()
    target_compile_options(bsafe-recovery-escrow-selftest PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  target_link_libraries(bsafe-recovery-escrow-selftest PRIVATE OpenSSL::Crypto)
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

add_test(
  NAME bsafe-recovery-list-manifest-filter
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
          --manifest demo-2026-04-05T12-00-00Z.bsm
)
set_tests_properties(bsafe-recovery-list-manifest-filter PROPERTIES
  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm"
)

add_test(
  NAME bsafe-recovery-list-latest-filter
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo" --latest
)
set_tests_properties(bsafe-recovery-list-latest-filter PROPERTIES
  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm"
)

add_test(
  NAME bsafe-recovery-list-at-filter
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo" --at 2026-04-05
)
set_tests_properties(bsafe-recovery-list-at-filter PROPERTIES
  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm"
)

add_test(
  NAME bsafe-recovery-list-disk-volumes-smoke
  COMMAND bsafe-recovery list-disk-volumes --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
          --disk-manifest listfixture.bdm
)
set_tests_properties(bsafe-recovery-list-disk-volumes-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "VOL\tdemo-2026-04-05T12-00-00Z\\.bsm"
)

add_test(
  NAME bsafe-recovery-list-manifest-missing
  COMMAND bsafe-recovery list --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo" --manifest no-such.bsm
)
set_tests_properties(bsafe-recovery-list-manifest-missing PROPERTIES WILL_FAIL TRUE)

add_test(
  NAME bsafe-recovery-browse-list-root
  COMMAND bsafe-recovery browse --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
          --manifest demo-2026-04-05T12-00-00Z.bsm --list-dir
)
set_tests_properties(bsafe-recovery-browse-list-root PROPERTIES
  PASS_REGULAR_EXPRESSION "Users"
)

add_test(
  NAME bsafe-recovery-browse-list-subdir
  COMMAND bsafe-recovery browse --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo" --latest --list-dir --path /Users
)
set_tests_properties(bsafe-recovery-browse-list-subdir PROPERTIES
  PASS_REGULAR_EXPRESSION "Readme\\.txt"
)

add_test(
  NAME bsafe-recovery-get-missing-file
  COMMAND bsafe-recovery get --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/minimal_repo"
          --manifest demo-2026-04-05T12-00-00Z.bsm --path "\\NoSuch.bin"
          --out "${CMAKE_CURRENT_BINARY_DIR}/get-out.bin"
)
set_tests_properties(bsafe-recovery-get-missing-file PROPERTIES
  PASS_REGULAR_EXPRESSION "Path not found"
)

add_test(
  NAME bsafe-recovery-get-golden
  COMMAND ${CMAKE_COMMAND}
          -DCMAKE_COMMAND=${CMAKE_COMMAND}
          -DEXE=$<TARGET_FILE:bsafe-recovery>
          -DREPO=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo
          -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo/expected_Readme_4096.bin
          -DOUT=${CMAKE_CURRENT_BINARY_DIR}/get-golden-out.bin
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/GetGoldenTest.cmake
)

add_test(
  NAME bsafe-recovery-verify-quick-get-fixture
  COMMAND bsafe-recovery verify --quick --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --manifest get-fixture.bsm
)

# Verifies that when a .bscat is absent, browse:
#   1. attempts the on-demand catalog rebuild (proves wiring of LoadOrBuildCatalog),
#   2. surfaces the multi-line ComposeMissingCatalogError when the rebuild can't
#      proceed (e.g. the fixture's volume image is not real NTFS).
# A regression here would mean either the fallback path was unwired or its
# diagnostic was lost. Uses a tmp copy of the fixture so the source tree's
# .bscat is untouched.
add_test(
  NAME bsafe-recovery-browse-rebuild-on-missing-catalog
  COMMAND ${CMAKE_COMMAND}
          -DCMAKE_COMMAND=${CMAKE_COMMAND}
          -DEXE=$<TARGET_FILE:bsafe-recovery>
          -DSRC_REPO=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo
          -DTMP_REPO=${CMAKE_CURRENT_BINARY_DIR}/missing-catalog-fixture
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/MissingCatalogRebuildTest.cmake
)
set_tests_properties(bsafe-recovery-verify-quick-get-fixture PROPERTIES
  PASS_REGULAR_EXPRESSION "verified=1"
)

if(OpenSSL_FOUND)
  add_test(
    NAME bsafe-recovery-verify-full-get-fixture
    COMMAND bsafe-recovery verify --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
            --manifest get-fixture.bsm
  )
  set_tests_properties(bsafe-recovery-verify-full-get-fixture PROPERTIES
    PASS_REGULAR_EXPRESSION "verified=1"
  )
endif()

add_test(
  NAME bsafe-recovery-restore-golden
  COMMAND ${CMAKE_COMMAND}
          -DCMAKE_COMMAND=${CMAKE_COMMAND}
          -DEXE=$<TARGET_FILE:bsafe-recovery>
          -DREPO=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo
          -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo/expected_Readme_4096.bin
          -DOUT=${CMAKE_CURRENT_BINARY_DIR}/restore-golden-out.bin
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/RestoreGoldenTest.cmake
)

# Smoke tests for the VHD / VHDX image writers ported from the Windows build.
# We do not have a public Hyper-V mounter on Linux test runners, so the tests
# only check that the file is produced, exits zero, contains the expected
# format signature and is large enough to hold the requested logical size.
add_test(
  NAME bsafe-recovery-restore-vhd-fixed-smoke
  COMMAND bsafe-recovery restore --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --latest --format vhd --out "${CMAKE_CURRENT_BINARY_DIR}/restore-out.vhd"
)
set_tests_properties(bsafe-recovery-restore-vhd-fixed-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "format=vhd"
)

add_test(
  NAME bsafe-recovery-restore-vhd-dynamic-smoke
  COMMAND bsafe-recovery restore --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --latest --format vhd-dynamic --out "${CMAKE_CURRENT_BINARY_DIR}/restore-out-dyn.vhd"
)
set_tests_properties(bsafe-recovery-restore-vhd-dynamic-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "format=vhd-dynamic"
)

add_test(
  NAME bsafe-recovery-restore-vhdx-fixed-smoke
  COMMAND bsafe-recovery restore --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --latest --format vhdx --out "${CMAKE_CURRENT_BINARY_DIR}/restore-out.vhdx"
)
set_tests_properties(bsafe-recovery-restore-vhdx-fixed-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "format=vhdx"
)

add_test(
  NAME bsafe-recovery-restore-vhdx-dynamic-smoke
  COMMAND bsafe-recovery restore --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --latest --format vhdx-dynamic --out "${CMAKE_CURRENT_BINARY_DIR}/restore-out-dyn.vhdx"
)
set_tests_properties(bsafe-recovery-restore-vhdx-dynamic-smoke PROPERTIES
  PASS_REGULAR_EXPRESSION "format=vhdx-dynamic"
)

# --format raw rejects /dev/... -looking outputs unless --i-know-... is given.
# (We pass a non-existent /dev/null-style path to make sure the validator
# rejects it before any device I/O happens.)
add_test(
  NAME bsafe-recovery-restore-vhdx-rejects-blockdev
  COMMAND bsafe-recovery restore --repo "${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo"
          --latest --format vhdx --out "/dev/null"
          --i-know-this-will-erase-the-disk
)
set_tests_properties(bsafe-recovery-restore-vhdx-rejects-blockdev PROPERTIES
  WILL_FAIL TRUE
)

# C1 regression: refuse manifests whose parent reference escapes the
# repo's manifests/ directory. See ManifestTraversalGuardTest.cmake.
add_test(
  NAME bsafe-recovery-c1-traversal-guard
  COMMAND ${CMAKE_COMMAND}
          -DEXE=$<TARGET_FILE:bsafe-recovery>
          -DSOURCE_REPO=${CMAKE_CURRENT_SOURCE_DIR}/testdata/get_fixture_repo
          -DOUT_DIR=${CMAKE_CURRENT_BINARY_DIR}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ManifestTraversalGuardTest.cmake
)

if(OpenSSL_FOUND)
  add_test(
    NAME bsafe-recovery-escrow-selftest
    COMMAND bsafe-recovery-escrow-selftest
  )
  set_tests_properties(bsafe-recovery-escrow-selftest PROPERTIES
    PASS_REGULAR_EXPRESSION "OK escrow BSFRKE1 round-trip"
  )
endif()
