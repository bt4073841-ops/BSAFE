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
