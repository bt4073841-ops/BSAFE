# Driven by add_test(... -P ManifestTraversalGuardTest.cmake).
#
# C1 regression: a malicious or corrupted .bsm whose `meta.parent` points
# outside the repo's manifests/ directory must be rejected by every code
# path that walks the parent chain. We synthesize a child .bsm with an
# obviously-bad parent reference (one with path separators / traversal)
# and assert that `bsafe-recovery list --manifest ...` fails with a
# diagnostic mentioning either "invalid parent reference" or the
# "escapes manifests directory" guard.
#
# Required vars: EXE, SOURCE_REPO, OUT_DIR.

if(NOT DEFINED EXE)
  message(FATAL_ERROR "ManifestTraversalGuardTest.cmake: EXE not set")
endif()
if(NOT DEFINED SOURCE_REPO)
  message(FATAL_ERROR "ManifestTraversalGuardTest.cmake: SOURCE_REPO not set")
endif()
if(NOT DEFINED OUT_DIR)
  message(FATAL_ERROR "ManifestTraversalGuardTest.cmake: OUT_DIR not set")
endif()

set(scratch "${OUT_DIR}/c1_traversal_repo")
file(REMOVE_RECURSE "${scratch}")
file(MAKE_DIRECTORY "${scratch}/repo/manifests")
file(MAKE_DIRECTORY "${scratch}/repo/packs")

# Reuse the legitimate fixture's bst, packs, and index so the recovery
# binary's repo-shape checks pass; the only "broken" thing is the
# manifest we add next, which references a parent outside manifests/.
file(COPY "${SOURCE_REPO}/bsafe.bst" DESTINATION "${scratch}")
file(COPY "${SOURCE_REPO}/repo/manifests/index.bsi" DESTINATION "${scratch}/repo/manifests")
file(GLOB packs "${SOURCE_REPO}/repo/packs/*.bspack")
foreach(p IN LISTS packs)
  file(COPY "${p}" DESTINATION "${scratch}/repo/packs")
endforeach()

# A synthetic child manifest whose meta.parent escapes manifests/.
# meta.ver=3 matches the fixture so the parser proceeds far enough to
# resolve the parent (which is exactly what we want to reject).
file(WRITE "${scratch}/repo/manifests/c1-evil.bsm"
"{\"meta\":{\"ver\":3,\"machine\":\"fixture\",\"volume\":\"C:\",\"device\":\"\\\\.\\\\C:\",\"fs\":\"NTFS\",\"mode\":\"incr\",\"chunk\":4096,\"size\":4096,\"pack_mib\":4096,\"ts\":\"2026-04-11T00:00:00Z\",\"parent\":\"../../etc/passwd\"}}\n{\"off\":0,\"len\":4096,\"sha\":\"ad5dc1725525b3889fae9f1037ad5f9baca84655a6621fe8843cffead05b20f0\"}\n")

set(out_file "${OUT_DIR}/c1_traversal_out.bin")
file(REMOVE "${out_file}")

# `restore` resolves the entire parent chain to assemble per-cluster data,
# which is the path that exercises ResolveManifestChain() and hits the
# traversal guard. `get` does the same. We use `restore` because it is
# the operation that would otherwise corrupt user data if the guard
# regressed.
execute_process(
  COMMAND "${EXE}" restore --repo "${scratch}" --manifest c1-evil.bsm --out "${out_file}"
  RESULT_VARIABLE rr
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err
)
string(TOLOWER "${out} ${err}" combined)

if(rr EQUAL 0)
  message(FATAL_ERROR
    "C1 regression: bsafe-recovery accepted a manifest with traversal parent reference.\n"
    "stdout=${out}\nstderr=${err}")
endif()

if(NOT (combined MATCHES "invalid parent reference" OR
        combined MATCHES "escapes manifests directory" OR
        combined MATCHES "manifestchain" OR
        combined MATCHES "parent"))
  message(FATAL_ERROR
    "C1 regression: bsafe-recovery rejected the manifest but the diagnostic does\n"
    "not mention the traversal guard. We need the user to know WHY this failed.\n"
    "stdout=${out}\nstderr=${err}")
endif()
