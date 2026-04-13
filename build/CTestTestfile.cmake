# CMake generated Testfile for 
# Source directory: D:/BSAFE/bsafe_recovery_linux
# Build directory: D:/BSAFE/build
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test(bsafe-recovery-list-smoke "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo")
set_tests_properties(bsafe-recovery-list-smoke PROPERTIES  _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;66;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-repo-preview-smoke "D:/BSAFE/build/bsafe-recovery.exe" "repo-preview" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo")
set_tests_properties(bsafe-recovery-repo-preview-smoke PROPERTIES  PASS_REGULAR_EXPRESSION "\"ok\":true" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;70;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-list-telemetry-smoke "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--telemetry")
set_tests_properties(bsafe-recovery-list-telemetry-smoke PROPERTIES  PASS_REGULAR_EXPRESSION "RESULT	OK" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;78;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-list-manifest-filter "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--manifest" "demo-2026-04-05T12-00-00Z.bsm")
set_tests_properties(bsafe-recovery-list-manifest-filter PROPERTIES  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;86;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-list-latest-filter "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--latest")
set_tests_properties(bsafe-recovery-list-latest-filter PROPERTIES  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;95;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-list-at-filter "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--at" "2026-04-05")
set_tests_properties(bsafe-recovery-list-at-filter PROPERTIES  PASS_REGULAR_EXPRESSION "demo-2026-04-05T12-00-00Z\\.bsm" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;103;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-list-manifest-missing "D:/BSAFE/build/bsafe-recovery.exe" "list" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--manifest" "no-such.bsm")
set_tests_properties(bsafe-recovery-list-manifest-missing PROPERTIES  WILL_FAIL "TRUE" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;111;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-browse-list-root "D:/BSAFE/build/bsafe-recovery.exe" "browse" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--manifest" "demo-2026-04-05T12-00-00Z.bsm" "--list-dir")
set_tests_properties(bsafe-recovery-browse-list-root PROPERTIES  PASS_REGULAR_EXPRESSION "Users" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;117;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-browse-list-subdir "D:/BSAFE/build/bsafe-recovery.exe" "browse" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--latest" "--list-dir" "--path" "/Users")
set_tests_properties(bsafe-recovery-browse-list-subdir PROPERTIES  PASS_REGULAR_EXPRESSION "Readme\\.txt" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;126;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-get-missing-file "D:/BSAFE/build/bsafe-recovery.exe" "get" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/minimal_repo" "--manifest" "demo-2026-04-05T12-00-00Z.bsm" "--path" "\\NoSuch.bin" "--out" "D:/BSAFE/build/get-out.bin")
set_tests_properties(bsafe-recovery-get-missing-file PROPERTIES  PASS_REGULAR_EXPRESSION "Path not found" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;134;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-get-golden "C:/Strawberry/c/bin/cmake.exe" "-DCMAKE_COMMAND=C:/Strawberry/c/bin/cmake.exe" "-DEXE=D:/BSAFE/build/bsafe-recovery.exe" "-DREPO=D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo" "-DEXPECTED=D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo/expected_Readme_4096.bin" "-DOUT=D:/BSAFE/build/get-golden-out.bin" "-P" "D:/BSAFE/bsafe_recovery_linux/cmake/GetGoldenTest.cmake")
set_tests_properties(bsafe-recovery-get-golden PROPERTIES  _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;144;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-verify-quick-get-fixture "D:/BSAFE/build/bsafe-recovery.exe" "verify" "--quick" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo" "--manifest" "get-fixture.bsm")
set_tests_properties(bsafe-recovery-verify-quick-get-fixture PROPERTIES  PASS_REGULAR_EXPRESSION "verified=1" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;155;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-verify-full-get-fixture "D:/BSAFE/build/bsafe-recovery.exe" "verify" "--repo" "D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo" "--manifest" "get-fixture.bsm")
set_tests_properties(bsafe-recovery-verify-full-get-fixture PROPERTIES  PASS_REGULAR_EXPRESSION "verified=1" _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;165;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
add_test(bsafe-recovery-restore-golden "C:/Strawberry/c/bin/cmake.exe" "-DCMAKE_COMMAND=C:/Strawberry/c/bin/cmake.exe" "-DEXE=D:/BSAFE/build/bsafe-recovery.exe" "-DREPO=D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo" "-DEXPECTED=D:/BSAFE/bsafe_recovery_linux/testdata/get_fixture_repo/expected_Readme_4096.bin" "-DOUT=D:/BSAFE/build/restore-golden-out.bin" "-P" "D:/BSAFE/bsafe_recovery_linux/cmake/RestoreGoldenTest.cmake")
set_tests_properties(bsafe-recovery-restore-golden PROPERTIES  _BACKTRACE_TRIPLES "D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;175;add_test;D:/BSAFE/bsafe_recovery_linux/CMakeLists.txt;0;")
