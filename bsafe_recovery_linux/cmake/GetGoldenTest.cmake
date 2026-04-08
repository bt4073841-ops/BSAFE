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
