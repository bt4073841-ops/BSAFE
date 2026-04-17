# Driven by add_test(... -P RestoreGoldenTest.cmake). Compares restored raw volume to expected fixture.
if(NOT DEFINED EXE)
  message(FATAL_ERROR "RestoreGoldenTest.cmake: EXE not set")
endif()
if(NOT DEFINED REPO)
  message(FATAL_ERROR "RestoreGoldenTest.cmake: REPO not set")
endif()
if(NOT DEFINED EXPECTED)
  message(FATAL_ERROR "RestoreGoldenTest.cmake: EXPECTED not set")
endif()
if(NOT DEFINED OUT)
  message(FATAL_ERROR "RestoreGoldenTest.cmake: OUT not set")
endif()

# Snapshot repo (file paths + sha256) so we can prove `restore` is read-only.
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
  COMMAND "${EXE}" restore --repo "${REPO}" --manifest get-fixture.bsm --out "${OUT}"
  RESULT_VARIABLE rr
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
  OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT rr EQUAL 0)
  message(FATAL_ERROR "restore failed (${rr}): ${out} ${err}")
endif()

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E compare_files "${OUT}" "${EXPECTED}"
  RESULT_VARIABLE cr
)
if(NOT cr EQUAL 0)
  message(FATAL_ERROR "restore output mismatch vs ${EXPECTED} (compare_files exit ${cr})")
endif()

# C6: prove the repo is byte-for-byte identical after the restore.
# This catches any code path that accidentally writes a run report, mutates
# bsafe.bst, or otherwise side-effects the source repo during recovery
# (which would be wrong on read-only or shared media).
_snapshot_repo("${REPO}" after_snapshot)
if(NOT before_snapshot STREQUAL after_snapshot)
  message(FATAL_ERROR
    "Repo mutated by `restore` operation (must be read-only).\n"
    "BEFORE:\n${before_snapshot}\n\nAFTER:\n${after_snapshot}")
endif()
