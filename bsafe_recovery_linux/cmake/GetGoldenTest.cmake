# Driven by add_test(... -P GetGoldenTest.cmake). Compares extracted bytes to expected fixture.
if(NOT DEFINED EXE)
  message(FATAL_ERROR "GetGoldenTest.cmake: EXE not set")
endif()
if(NOT DEFINED REPO)
  message(FATAL_ERROR "GetGoldenTest.cmake: REPO not set")
endif()
if(NOT DEFINED EXPECTED)
  message(FATAL_ERROR "GetGoldenTest.cmake: EXPECTED not set")
endif()
if(NOT DEFINED OUT)
  message(FATAL_ERROR "GetGoldenTest.cmake: OUT not set")
endif()

# Snapshot repo (file paths + sha256) so we can prove `get` is read-only.
function(_snapshot_repo root out_var)
  file(GLOB_RECURSE files RELATIVE "${root}" "${root}/*")
  list(SORT files)
  set(lines "")
  foreach(rel IN LISTS files)
    set(abs "${root}/${rel}")
    file(SHA256 "${abs}" sum)
    list(APPEND lines "${rel} ${sum}")
  endforeach()
  string(REPLACE ";" "\n" joined "${lines}")
  set(${out_var} "${joined}" PARENT_SCOPE)
endfunction()

_snapshot_repo("${REPO}" before_snapshot)

execute_process(
  COMMAND "${EXE}" get --repo "${REPO}" --manifest get-fixture.bsm --path /Users/Readme.txt --out "${OUT}"
  RESULT_VARIABLE rr
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT rr EQUAL 0)
  message(FATAL_ERROR "get failed (${rr}): ${out} ${err}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}" "${EXPECTED}"
  RESULT_VARIABLE cr
)
if(NOT cr EQUAL 0)
  message(FATAL_ERROR "output mismatch vs ${EXPECTED} (compare_files exit ${cr})")
endif()

# C6: prove the repo is byte-for-byte identical after the read-only `get`.
_snapshot_repo("${REPO}" after_snapshot)
if(NOT before_snapshot STREQUAL after_snapshot)
  message(FATAL_ERROR
    "Repo mutated by `get` operation (must be read-only).\n"
    "BEFORE:\n${before_snapshot}\n\nAFTER:\n${after_snapshot}")
endif()
