# Driven by add_test(... -P MissingCatalogRebuildTest.cmake).
#
# Regression for the on-demand catalog rebuild wired into LoadOrBuildCatalog.
# When a manifest's .bscat file is absent, browse must:
#   1. Detect the miss and log "rebuilding from volume image" so users
#      understand the latency.
#   2. Attempt the rebuild via the volume image reader.
#   3. If the rebuild can't proceed (this fixture's payload is not real NTFS),
#      surface the multi-line ComposeMissingCatalogError diagnostic so the
#      user can spot a sibling .bscat or fall back to `restore`.
#
# We copy the fixture to a scratch dir so the source-tree .bscat stays put
# and parallel test invocations don't race on the same files.
#
# Required vars: EXE, SRC_REPO, TMP_REPO.

if(NOT DEFINED EXE)
  message(FATAL_ERROR "MissingCatalogRebuildTest.cmake: EXE not set")
endif()
if(NOT DEFINED SRC_REPO)
  message(FATAL_ERROR "MissingCatalogRebuildTest.cmake: SRC_REPO not set")
endif()
if(NOT DEFINED TMP_REPO)
  message(FATAL_ERROR "MissingCatalogRebuildTest.cmake: TMP_REPO not set")
endif()

file(REMOVE_RECURSE "${TMP_REPO}")
file(MAKE_DIRECTORY "${TMP_REPO}")

# Copy the entire fixture, then delete the .bscat to force the rebuild path.
file(COPY "${SRC_REPO}/" DESTINATION "${TMP_REPO}")
file(REMOVE "${TMP_REPO}/repo/manifests/catalogs/get-fixture.bscat")

execute_process(
  COMMAND "${EXE}" browse --repo "${TMP_REPO}" --manifest get-fixture.bsm --list-dir
  RESULT_VARIABLE rr
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
)
set(combined "${out}\n${err}")

# Browse must exit non-zero (the synthetic fixture isn't NTFS, so the
# rebuild will fail) but the user must see BOTH log lines.
if(rr EQUAL 0)
  message(FATAL_ERROR
    "Expected browse to fail when both catalog AND rebuild are unavailable, "
    "but it returned 0.\nstdout=${out}\nstderr=${err}")
endif()

if(NOT (combined MATCHES "rebuilding from volume image"))
  message(FATAL_ERROR
    "Missing-catalog rebuild was not attempted (LoadOrBuildCatalog wiring "
    "regressed?). Expected '[catalog] no .bscat ... rebuilding from volume "
    "image' in output.\nstdout=${out}\nstderr=${err}")
endif()

if(NOT (combined MATCHES "No file catalog" AND
        combined MATCHES "rebuild also failed"))
  message(FATAL_ERROR
    "ComposeMissingCatalogError diagnostic missing or truncated. The user "
    "needs to see WHY both paths failed.\nstdout=${out}\nstderr=${err}")
endif()
