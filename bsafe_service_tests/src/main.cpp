// Copyright (C) BSAFE Software
//
// bsafe_service_tests: a tiny self-contained test runner for the
// modules that were extracted out of service_main.cpp during the
// BENDOC Task 1 decomposition.
//
// Why a hand-rolled harness rather than gtest / catch2? The rest of
// the BSAFE codebase is mostly C++17 + MSBuild with no existing
// package-managed C++ test framework, and one of the explicit goals
// of Task 1 was to keep the build graph simple. A 50-line macro layer
// covers the assertions we need today (boolean expectations + string
// equality + exception checks) and lets us add coverage for each new
// module as it lands without introducing a new external dep. If the
// scope grows beyond ~1k lines of test code, this file is the place
// to swap in a real framework.
//
// Conventions:
//   * Each TEST_CASE() runs in isolation; a failed EXPECT_* / ASSERT_*
//     records the failure and (for ASSERT_*) returns from the case
//     so dependent assertions do not fire on broken state.
//   * Tests that need scratch files create them under
//     %TEMP%\bsafe_service_tests\<unique>\ and delete the directory on
//     scope exit. Failed runs leave the directory behind so it is
//     possible to inspect what the file-touching modules wrote.
//   * The runner returns 0 iff every test case completed without
//     failures, so the existing MSBuild post-build hook can run this
//     directly with no shell glue.

#include "agent_auth_state.h"
#include "command_dedup.h"
#include "recover_authz.h"
#include "recover_job_queue.h"
#include "recover_path_map.h"
#include "recover_policy.h"
#include "update_status_tracker.h"
#include "updater_state.h"
#include "../../bsafe_service_common/bsafe_corr.h"
#include "../../bsafe_service_common/bsafe_ct.h"
#include "../../bsafe_service_common/health_registry.h"
#include "../../bsafe_service_common/json_helpers.h"
#include "../../bsafe_service_common/metrics_registry.h"
#include "../../bsafe_service_common/registry_secret.h"

#include <windows.h>
#include <aclapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct TestCase {
  const char* name;
  std::function<void()> body;
};

// Global registry. Populated at static-init time by REGISTER_TEST and
// drained by main(). Plain function-static container avoids surprise
// initialization-order issues across translation units (we currently
// only have one TU, but the harness is the kind of thing that grows
// new TUs the moment it gets used).
std::vector<TestCase>& AllTests() {
  static std::vector<TestCase> cases;
  return cases;
}

struct Registrar {
  Registrar(const char* name, std::function<void()> body) {
    AllTests().push_back({name, std::move(body)});
  }
};

// Per-test failure recorder. Reset() runs at the start of each test
// case; failures during the body increment fail_count, which the
// runner uses to compute the final exit code.
struct TestContext {
  int fail_count = 0;
  const char* current_test = "";
  std::string last_failure_detail;
};
TestContext& Ctx() {
  static TestContext c;
  return c;
}

void RecordFailure(const char* file, int line, const std::string& detail) {
  ++Ctx().fail_count;
  Ctx().last_failure_detail = detail;
  std::cerr << "  FAIL " << Ctx().current_test << " @ " << file << ":" << line
            << ":\n    " << detail << "\n";
}

// Unique scratch dir for the test that opts in to file I/O. The
// %TEMP%\bsafe_service_tests root is created once per process; each
// caller gets a fresh sub-directory so parallel runs (e.g. ctest-like
// futures) do not collide.
fs::path FreshScratchDir() {
  static const fs::path root = []() {
    // std::filesystem::temp_directory_path() already honours TEMP /
    // TMP on Windows and is the cross-runtime safe choice (no SDL
    // warnings, no _CRT_SECURE_NO_WARNINGS escape hatch needed).
    fs::path base = fs::temp_directory_path();
    base /= "bsafe_service_tests";
    std::error_code ec;
    fs::create_directories(base, ec);
    return base;
  }();
  static std::atomic<unsigned> counter{0};
  const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto pid = static_cast<unsigned long long>(GetCurrentProcessId());
  fs::path d =
      root / (std::to_string(pid) + "_" +
              std::to_string(static_cast<unsigned long long>(stamp)) + "_" +
              std::to_string(counter.fetch_add(1)));
  std::error_code ec;
  fs::create_directories(d, ec);
  return d;
}

struct ScratchDir {
  fs::path path;
  ScratchDir() : path(FreshScratchDir()) {}
  // Leave the dir behind on failure so a developer can inspect what
  // was written; only clean up if the test passed.
  ~ScratchDir() {
    if (Ctx().fail_count == 0) {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
  }
};

}  // namespace

#define TEST_CASE(name)                                                      \
  static void name##_body();                                                 \
  static const ::Registrar name##_registrar(#name, &name##_body);            \
  static void name##_body()

#define EXPECT_TRUE(expr)                                                    \
  do {                                                                       \
    if (!(expr)) {                                                           \
      ::RecordFailure(__FILE__, __LINE__,                                    \
                      "EXPECT_TRUE(" #expr ") was false");                   \
    }                                                                        \
  } while (0)

#define EXPECT_FALSE(expr)                                                   \
  do {                                                                       \
    if ((expr)) {                                                            \
      ::RecordFailure(__FILE__, __LINE__,                                    \
                      "EXPECT_FALSE(" #expr ") was true");                   \
    }                                                                        \
  } while (0)

#define EXPECT_EQ(a, b)                                                      \
  do {                                                                       \
    auto _va = (a);                                                          \
    auto _vb = (b);                                                          \
    if (!(_va == _vb)) {                                                     \
      std::ostringstream _oss;                                               \
      _oss << "EXPECT_EQ(" #a ", " #b ") failed: lhs=`" << _va               \
           << "` rhs=`" << _vb << "`";                                       \
      ::RecordFailure(__FILE__, __LINE__, _oss.str());                       \
    }                                                                        \
  } while (0)

#define ASSERT_TRUE(expr)                                                    \
  do {                                                                       \
    if (!(expr)) {                                                           \
      ::RecordFailure(__FILE__, __LINE__,                                    \
                      "ASSERT_TRUE(" #expr ") was false");                   \
      return;                                                                \
    }                                                                        \
  } while (0)

#include <sstream>

// -----------------------------------------------------------------------------
// UpdateStatusTracker
// -----------------------------------------------------------------------------

TEST_CASE(UpdateStatusTracker_DefaultIsIdle) {
  bsafe::service::UpdateStatusTracker t;
  EXPECT_EQ(t.Status(), std::string("idle"));
  EXPECT_TRUE(t.Correlation().empty());
}

TEST_CASE(UpdateStatusTracker_SetStatusOverwrites) {
  bsafe::service::UpdateStatusTracker t;
  t.SetStatus("checking");
  EXPECT_EQ(t.Status(), std::string("checking"));
  t.SetStatus("downloading");
  EXPECT_EQ(t.Status(), std::string("downloading"));
}

TEST_CASE(UpdateStatusTracker_CorrelationIsSticky) {
  // SECURITY (correlation): once the first request's id is recorded
  // it must NOT be replaced by a late-arriving retry; otherwise log
  // lines for one logical update get attributed to a different id.
  bsafe::service::UpdateStatusTracker t;
  t.SetCorrelation("first");
  t.SetCorrelation("second");
  EXPECT_EQ(t.Correlation(), std::string("first"));
}

TEST_CASE(UpdateStatusTracker_ResetClears) {
  bsafe::service::UpdateStatusTracker t;
  t.SetStatus("applied");
  t.SetCorrelation("abc");
  t.Reset();
  EXPECT_EQ(t.Status(), std::string("idle"));
  EXPECT_TRUE(t.Correlation().empty());
}

TEST_CASE(UpdateStatusTracker_ConcurrentReadersAndWriters) {
  // Smoke test for the internal mutex: spin two writers and two
  // readers for ~50 ms and verify the final state is one of the
  // legal terminal values (i.e. no torn-string read).
  bsafe::service::UpdateStatusTracker t;
  std::atomic<bool> stop{false};
  const std::vector<std::string> legal = {"checking", "downloading", "applied",
                                          "idle"};
  std::thread w1([&] {
    while (!stop.load()) {
      t.SetStatus("checking");
      t.SetStatus("downloading");
    }
  });
  std::thread w2([&] {
    while (!stop.load()) {
      t.SetStatus("applied");
      t.SetStatus("idle");
    }
  });
  std::thread r1([&] {
    while (!stop.load()) (void)t.Status();
  });
  std::thread r2([&] {
    while (!stop.load()) (void)t.Status();
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  stop.store(true);
  w1.join();
  w2.join();
  r1.join();
  r2.join();
  const std::string final_status = t.Status();
  bool found = false;
  for (const auto& s : legal) {
    if (s == final_status) {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found);
}

// -----------------------------------------------------------------------------
// CommandDedupStore
// -----------------------------------------------------------------------------

TEST_CASE(CommandDedup_MissingIdIsHandled) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  EXPECT_TRUE(store.try_reserve_inflight("") ==
              bsafe::service::DedupReserveResult::kMissingId);
}

TEST_CASE(CommandDedup_NewIdIsAccepted) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  EXPECT_TRUE(store.try_reserve_inflight("cmd-1") ==
              bsafe::service::DedupReserveResult::kAcceptedNew);
  EXPECT_TRUE(store.is_inflight("cmd-1"));
  EXPECT_FALSE(store.is_completed("cmd-1"));
}

TEST_CASE(CommandDedup_DuplicateInflightIsRejected) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  store.try_reserve_inflight("cmd-2");
  EXPECT_TRUE(store.try_reserve_inflight("cmd-2") ==
              bsafe::service::DedupReserveResult::kRejectedInflight);
}

TEST_CASE(CommandDedup_PromoteThenReplayIsRejected) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  store.try_reserve_inflight("cmd-3");
  store.promote_to_completed("cmd-3");
  EXPECT_FALSE(store.is_inflight("cmd-3"));
  EXPECT_TRUE(store.is_completed("cmd-3"));
  EXPECT_TRUE(store.try_reserve_inflight("cmd-3") ==
              bsafe::service::DedupReserveResult::kRejectedCompleted);
}

TEST_CASE(CommandDedup_ReleaseAllowsReissue) {
  // Worker crash before promote_to_completed must NOT poison the id;
  // the operator should be able to re-issue the same command.
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  store.try_reserve_inflight("cmd-4");
  store.release_inflight("cmd-4");
  EXPECT_FALSE(store.is_inflight("cmd-4"));
  EXPECT_TRUE(store.try_reserve_inflight("cmd-4") ==
              bsafe::service::DedupReserveResult::kAcceptedNew);
}

TEST_CASE(CommandDedup_PersistenceSurvivesNewInstance) {
  // Two stores pointing at the same persistent file: the completed
  // set survives a "process restart" because it is loaded on demand.
  ScratchDir scratch;
  const auto persist = scratch.path / "dedup.txt";
  {
    bsafe::service::CommandDedupStore a(persist, 16);
    a.try_reserve_inflight("cmd-5");
    a.promote_to_completed("cmd-5");
  }
  bsafe::service::CommandDedupStore b(persist, 16);
  EXPECT_TRUE(b.is_completed("cmd-5"));
  EXPECT_TRUE(b.try_reserve_inflight("cmd-5") ==
              bsafe::service::DedupReserveResult::kRejectedCompleted);
}

TEST_CASE(CommandDedup_FifoEvictionAtCapacity) {
  // With keep=3, the fourth promote must evict the oldest id.
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 3);
  store.try_reserve_inflight("a");
  store.promote_to_completed("a");
  store.try_reserve_inflight("b");
  store.promote_to_completed("b");
  store.try_reserve_inflight("c");
  store.promote_to_completed("c");
  store.try_reserve_inflight("d");
  store.promote_to_completed("d");
  // 'a' should have been evicted; the others should still be present.
  EXPECT_FALSE(store.is_completed("a"));
  EXPECT_TRUE(store.is_completed("b"));
  EXPECT_TRUE(store.is_completed("c"));
  EXPECT_TRUE(store.is_completed("d"));
}

TEST_CASE(CommandDedup_GuardPromotesOnMarkComplete) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  store.try_reserve_inflight("cmd-guard-ok");
  {
    bsafe::service::CommandDedupGuard guard(store, "cmd-guard-ok");
    guard.mark_complete();
  }
  EXPECT_TRUE(store.is_completed("cmd-guard-ok"));
  EXPECT_FALSE(store.is_inflight("cmd-guard-ok"));
}

TEST_CASE(CommandDedup_GuardReleasesIfNotMarkedComplete) {
  ScratchDir scratch;
  bsafe::service::CommandDedupStore store(scratch.path / "dedup.txt", 16);
  store.try_reserve_inflight("cmd-guard-fail");
  { bsafe::service::CommandDedupGuard guard(store, "cmd-guard-fail"); }
  EXPECT_FALSE(store.is_completed("cmd-guard-fail"));
  EXPECT_FALSE(store.is_inflight("cmd-guard-fail"));
}

// -----------------------------------------------------------------------------
// FilePerLineStateStore (BENDOC Task 3 spike)
// -----------------------------------------------------------------------------
//
// The wrapper interface that cmd_dedup now uses. These tests pin
// the load / add-bounded contract independently of CommandDedupStore
// so a future SqliteStateStore can be checked against the same
// expectations.

TEST_CASE(FilePerLineStateStore_LoadOnMissingFileReturnsEmpty) {
  ScratchDir scratch;
  bsafe::service::FilePerLineStateStore store(scratch.path);
  EXPECT_TRUE(store.load_set("absent").empty());
}

TEST_CASE(FilePerLineStateStore_AddReturnsTrueOnNew_FalseOnDuplicate) {
  ScratchDir scratch;
  bsafe::service::FilePerLineStateStore store(scratch.path);
  EXPECT_TRUE(store.add_to_set_bounded("dedup", "id-1", 8));
  EXPECT_FALSE(store.add_to_set_bounded("dedup", "id-1", 8));
}

TEST_CASE(FilePerLineStateStore_AddPersistsAcrossInstances) {
  // Equivalent of the CommandDedup_PersistenceSurvivesNewInstance
  // test, exercised at the StateStore level so the SQLite-backed
  // implementation will pick the same contract up.
  ScratchDir scratch;
  {
    bsafe::service::FilePerLineStateStore a(scratch.path);
    a.add_to_set_bounded("dedup", "persist-me", 8);
  }
  bsafe::service::FilePerLineStateStore b(scratch.path);
  auto loaded = b.load_set("dedup");
  EXPECT_EQ(loaded.size(), static_cast<std::size_t>(1));
  if (!loaded.empty()) EXPECT_EQ(loaded[0], std::string("persist-me"));
}

TEST_CASE(FilePerLineStateStore_BoundedAddEvictsOldestFifo) {
  ScratchDir scratch;
  bsafe::service::FilePerLineStateStore store(scratch.path);
  EXPECT_TRUE(store.add_to_set_bounded("ring", "a", 3));
  EXPECT_TRUE(store.add_to_set_bounded("ring", "b", 3));
  EXPECT_TRUE(store.add_to_set_bounded("ring", "c", 3));
  EXPECT_TRUE(store.add_to_set_bounded("ring", "d", 3));
  auto loaded = store.load_set("ring");
  EXPECT_EQ(loaded.size(), static_cast<std::size_t>(3));
  // FIFO: oldest ("a") evicted, b/c/d in order.
  if (loaded.size() == 3) {
    EXPECT_EQ(loaded[0], std::string("b"));
    EXPECT_EQ(loaded[1], std::string("c"));
    EXPECT_EQ(loaded[2], std::string("d"));
  }
}

TEST_CASE(FilePerLineStateStore_SetsAreNameScopedIndependently) {
  ScratchDir scratch;
  bsafe::service::FilePerLineStateStore store(scratch.path);
  store.add_to_set_bounded("alpha", "1", 8);
  store.add_to_set_bounded("beta", "2", 8);
  auto a = store.load_set("alpha");
  auto b = store.load_set("beta");
  EXPECT_EQ(a.size(), static_cast<std::size_t>(1));
  EXPECT_EQ(b.size(), static_cast<std::size_t>(1));
  if (!a.empty()) EXPECT_EQ(a[0], std::string("1"));
  if (!b.empty()) EXPECT_EQ(b[0], std::string("2"));
}

TEST_CASE(CommandDedup_AcceptsExternalStateStore) {
  // The new spike constructor lets a caller plug in any StateStore;
  // CommandDedupStore must behave identically whether it owns the
  // backing FilePerLineStateStore or borrows one.
  ScratchDir scratch;
  bsafe::service::FilePerLineStateStore backend(scratch.path);
  bsafe::service::CommandDedupStore store(backend, "cmd_dedup_external", 4);
  store.try_reserve_inflight("ext-1");
  store.promote_to_completed("ext-1");
  EXPECT_TRUE(store.is_completed("ext-1"));
  // A second CommandDedupStore over the same backend + setName sees
  // the persisted state.
  bsafe::service::CommandDedupStore store2(backend, "cmd_dedup_external", 4);
  EXPECT_TRUE(store2.is_completed("ext-1"));
}

// -----------------------------------------------------------------------------
// UpdaterStateStore
// -----------------------------------------------------------------------------

TEST_CASE(UpdaterStateStore_LoadOnMissingFileReturnsEmpty) {
  ScratchDir scratch;
  bsafe::service::UpdaterStateStore store(scratch.path / "missing.txt");
  bsafe::service::UpdateState s;
  s.pendingVersion = "stale";  // load() must reset before populating
  EXPECT_FALSE(store.load(s));
  EXPECT_TRUE(s.pendingVersion.empty());
}

TEST_CASE(UpdaterStateStore_RoundTrip) {
  ScratchDir scratch;
  bsafe::service::UpdaterStateStore store(scratch.path / "state.txt");
  bsafe::service::UpdateState s;
  s.pendingVersion = "1.2.3.4";
  s.pendingChannel = "beta";
  s.pendingUrl = "https://example.test/p.msi";
  s.pendingSha256 = "abc123";
  s.pendingNotes = "release notes with = and \n newline";
  s.rollbackPackage = "C:\\rollback.msi";
  s.lastError = "";
  s.lastPolicyMode = "auto";
  ASSERT_TRUE(store.save(s, nullptr));

  bsafe::service::UpdateState back;
  ASSERT_TRUE(store.load(back));
  EXPECT_EQ(back.pendingVersion, s.pendingVersion);
  EXPECT_EQ(back.pendingChannel, s.pendingChannel);
  EXPECT_EQ(back.pendingUrl, s.pendingUrl);
  EXPECT_EQ(back.pendingSha256, s.pendingSha256);
  EXPECT_EQ(back.rollbackPackage, s.rollbackPackage);
  EXPECT_EQ(back.lastPolicyMode, s.lastPolicyMode);
}

TEST_CASE(UpdaterStateStore_SaveIsAtomicReplace) {
  // Two consecutive saves should never leave a half-merged file; the
  // second save's contents must be readable in full and the first
  // save's contents must not bleed through.
  ScratchDir scratch;
  bsafe::service::UpdaterStateStore store(scratch.path / "state.txt");
  bsafe::service::UpdateState s1;
  s1.pendingVersion = "1.0";
  s1.pendingChannel = "stable";
  s1.pendingNotes = "first";
  ASSERT_TRUE(store.save(s1, nullptr));
  bsafe::service::UpdateState s2;
  s2.pendingVersion = "2.0";
  s2.pendingChannel = "beta";
  s2.pendingNotes = "second";
  ASSERT_TRUE(store.save(s2, nullptr));
  bsafe::service::UpdateState back;
  ASSERT_TRUE(store.load(back));
  EXPECT_EQ(back.pendingVersion, std::string("2.0"));
  EXPECT_EQ(back.pendingChannel, std::string("beta"));
  EXPECT_EQ(back.pendingNotes, std::string("second"));
}

// -----------------------------------------------------------------------------
// bsafe::ct (constant-time equality + secure zero)
// -----------------------------------------------------------------------------

TEST_CASE(BsafeCt_EqStringTrueForEqual) {
  EXPECT_TRUE(bsafe::ct::eq(std::string("the-quick-brown-fox"),
                            std::string("the-quick-brown-fox")));
}

TEST_CASE(BsafeCt_EqStringFalseForDifferent) {
  EXPECT_FALSE(bsafe::ct::eq(std::string("the-quick-brown-fox"),
                             std::string("the-quick-brown-FOX")));
}

TEST_CASE(BsafeCt_EqFalseForLengthMismatch) {
  // SECURITY: prior bug used length-modulo-256 so a 256-byte token
  // compared as if length 0 and matched any other 256-byte token.
  // Length mismatch MUST always return false regardless of content.
  std::string short_s = "abc";
  std::string long_s(256, 'a');
  EXPECT_FALSE(bsafe::ct::eq(short_s, long_s));
  std::string s256a(256, 'a');
  std::string s256b(256, 'b');
  EXPECT_FALSE(bsafe::ct::eq(s256a, s256b));
}

TEST_CASE(BsafeCt_EqEmpty) {
  EXPECT_TRUE(bsafe::ct::eq(std::string(), std::string()));
}

TEST_CASE(BsafeCt_SecureZeroWipesBuffer) {
  unsigned char buf[32];
  for (int i = 0; i < 32; ++i) buf[i] = static_cast<unsigned char>(i + 1);
  bsafe::ct::secure_zero(buf, sizeof(buf));
  for (int i = 0; i < 32; ++i) EXPECT_EQ(static_cast<int>(buf[i]), 0);
}

TEST_CASE(BsafeCt_SecretWipesOnDestruction) {
  // Allocate a Secret on the heap so we keep a pointer to the same
  // bytes after destruction. (Same storage is observable because we
  // never free it; the test must not be ported to a stack-allocated
  // Secret without reinstating that property.)
  auto* s = new bsafe::ct::Secret<16>();
  unsigned char* raw = s->data();
  for (std::size_t i = 0; i < bsafe::ct::Secret<16>::size(); ++i)
    raw[i] = static_cast<unsigned char>(0xAA);
  s->~Secret<16>();
  for (int i = 0; i < 16; ++i) EXPECT_EQ(static_cast<int>(raw[i]), 0);
  ::operator delete(s);
}

// -----------------------------------------------------------------------------
// json_helpers
// -----------------------------------------------------------------------------

TEST_CASE(JsonHelpers_FieldExtractsString) {
  const std::string body = R"({"version":"1.2.3","channel":"stable"})";
  EXPECT_EQ(bsafe::jsonhelp::json_field(body, "version"), std::string("1.2.3"));
  EXPECT_EQ(bsafe::jsonhelp::json_field(body, "channel"),
            std::string("stable"));
}

TEST_CASE(JsonHelpers_FieldEatsBackslashEscape) {
  // The legacy parser intentionally does NOT translate JSON escapes
  // to their semantic characters (\n -> newline, \" -> quote, etc).
  // Instead it strips the backslash and keeps the following char
  // literally. The service consumes the result as opaque text so
  // this is correct for our wire format; documenting the behavior
  // here so a future "let's add proper JSON" change does not break
  // the manager-side strings silently. A literal `\"` IS still
  // produced as `"`, and the parser MUST keep reading the value
  // (not terminate the string early on the escaped quote).
  const std::string body = R"({"notes":"a\"b\nc"})";
  EXPECT_EQ(bsafe::jsonhelp::json_field(body, "notes"),
            std::string("a\"bnc"));
}

TEST_CASE(JsonHelpers_FieldReturnsEmptyOnMissing) {
  const std::string body = R"({"version":"1.2.3"})";
  EXPECT_TRUE(bsafe::jsonhelp::json_field(body, "channel").empty());
}

TEST_CASE(JsonHelpers_EscapeQuoteAndBackslash) {
  EXPECT_EQ(bsafe::jsonhelp::json_escape("a\"b\\c"),
            std::string("a\\\"b\\\\c"));
}

TEST_CASE(JsonHelpers_EscapeControlChars) {
  EXPECT_EQ(bsafe::jsonhelp::json_escape("\n\r\t"), std::string("\\n\\r\\t"));
  EXPECT_EQ(bsafe::jsonhelp::json_escape(std::string(1, '\x01')),
            std::string("\\u0001"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldHappyPath) {
  // Baseline: a normal payload with a single top-level object-valued
  // key returns the brace-matched substring including the outer
  // braces, so callers can hand it back into json_field for nested
  // extraction.
  const std::string body =
      R"({"verb":"query","fields":{"k":"v","n":42},"trail":1})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string(R"({"k":"v","n":42})"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldMissingReturnsBraces) {
  // Missing-field contract preserved from the legacy implementation:
  // we hand callers an empty object rather than an empty string so
  // they can pass the result straight into json_field without first
  // null-checking it.
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(
                R"({"verb":"query"})", "fields"),
            std::string("{}"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldIgnoresKeyInsideStringValue) {
  // Audit C1 regression: the previous substring scanner matched the
  // literal bytes `"fields"` anywhere in the document. A message
  // value mentioning the word "fields" must NOT anchor the parser
  // there; the real top-level fields object follows it and must be
  // returned verbatim.
  const std::string body =
      R"({"message":"see \"fields\":{ignore-me}","fields":{"real":"v"}})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string(R"({"real":"v"})"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldHandlesBracesInsideStringValues) {
  // The inner brace scan must honour strings, otherwise a `}` inside
  // a value terminates the object too early. Caller would then feed
  // half a JSON document into json_field and read the wrong key.
  const std::string body =
      R"({"fields":{"label":"a}b{c","ok":true},"after":1})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string(R"({"label":"a}b{c","ok":true})"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldRejectsNonObjectValue) {
  // When the key exists but the value is a string / number / array,
  // the legacy contract says we return "{}" (callers treat that as
  // "no usable object"). Verify we don't accidentally start
  // returning the scalar.
  const std::string body = R"({"fields":"not-an-object","other":1})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string("{}"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldHandlesEscapedQuotesInKey) {
  // Tangential but worth pinning: a key whose preceding string value
  // ends in `\"` (escaped quote) must not confuse the scanner into
  // thinking we are still inside the value string. The state
  // machine handles this via the `\\` look-ahead.
  const std::string body =
      R"({"a":"endswith\"","fields":{"k":"v"}})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string(R"({"k":"v"})"));
}

TEST_CASE(JsonHelpers_FieldBailsPastDepthCap) {
  // Audit MEDIUM-10: a hostile peer that sends ~1MB of opening braces
  // used to pin a CPU walking the whole document. With the depth
  // cap we bail and return empty as soon as nesting exceeds the
  // documented limit. We synthesise an input deeper than the cap
  // and confirm that the parser refuses to scan further.
  std::string deep;
  deep.reserve(bsafe::jsonhelp::kMaxJsonNestingDepth + 64);
  for (int i = 0; i < bsafe::jsonhelp::kMaxJsonNestingDepth + 16; ++i) {
    deep.push_back('{');
  }
  deep += R"("k":"v")";
  EXPECT_TRUE(bsafe::jsonhelp::json_field(deep, "k").empty());
}

TEST_CASE(JsonHelpers_FieldAcceptsModeratelyDeepNesting) {
  // Sanity guard: legitimate (shallow) nesting must keep working
  // unchanged. The wire payloads in production are <8 levels deep;
  // we exercise 6 here so a future schema bump that adds a couple
  // more wrapping objects still resolves correctly.
  const std::string body =
      R"({"a":{"b":{"c":{"d":{"e":{"target":"42"}}}}},"target":"99"})";
  EXPECT_EQ(bsafe::jsonhelp::json_field(body, "target"),
            std::string("99"));
}

TEST_CASE(JsonHelpers_ExtractObjectFieldBailsPastDepthCap) {
  // Pair of the depth-cap regression for the object extractor. We
  // build a key whose value is an object nested past the cap; the
  // extractor must return "{}" without spending unbounded time
  // walking the rest of the buffer.
  std::string val;
  for (int i = 0; i < bsafe::jsonhelp::kMaxJsonNestingDepth + 4; ++i) {
    val.push_back('{');
  }
  for (int i = 0; i < bsafe::jsonhelp::kMaxJsonNestingDepth + 4; ++i) {
    val.push_back('}');
  }
  const std::string body = R"({"fields":)" + val + R"(})";
  EXPECT_EQ(bsafe::jsonhelp::extract_object_field(body, "fields"),
            std::string("{}"));
}

// -----------------------------------------------------------------------------
// bsafe::service::secret (DPAPI-wrapped registry secrets)
// -----------------------------------------------------------------------------
//
// These tests exercise both the in-memory protect/unprotect primitives
// and the round-trip through a sandboxed HKCU subkey so we never
// touch the real HKLM\SOFTWARE\bsafe\Config values that the live
// service uses. DPAPI itself is identical under either hive
// (CRYPTPROTECT_LOCAL_MACHINE binds to the machine master key, not
// the registry root).
//
// Sandbox path: HKCU\Software\bsafe_tests\registry_secret\<pid>. The
// CleanupSecretTestKey helper deletes the whole subkey on scope exit
// so failed runs leave nothing behind for the next run to confuse.

namespace {

struct SecretTestKey {
  std::wstring path;
  SecretTestKey() {
    wchar_t buf[256] = {};
    swprintf_s(buf, L"Software\\bsafe_tests\\registry_secret\\%lu_%llu",
               static_cast<unsigned long>(GetCurrentProcessId()),
               static_cast<unsigned long long>(GetTickCount64()));
    path = buf;
    // Ensure parent exists; the helpers create the leaf on first
    // write but we want a deterministic teardown rooted at the leaf
    // so we create it eagerly.
    HKEY h = nullptr;
    DWORD dispo = 0;
    RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr,
                    REG_OPTION_NON_VOLATILE, KEY_READ | KEY_WRITE,
                    nullptr, &h, &dispo);
    if (h) RegCloseKey(h);
  }
  ~SecretTestKey() {
    // Best-effort recursive delete; missing key is fine.
    RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
  }
};

}  // namespace

TEST_CASE(SecretProtect_RoundTripPreservesBytes) {
  // Sanity: any byte sequence we hand to ProtectSecret comes back
  // intact from UnprotectSecret. UTF-8 with multi-byte characters
  // and embedded NULs is fair game because the agent token is opaque
  // bytes from the manager's perspective.
  const std::string plaintext = std::string("token-\xE2\x9C\x93-end\0tail", 17);
  std::string ciphertext;
  ASSERT_TRUE(bsafe::service::secret::ProtectSecret(plaintext, ciphertext));
  EXPECT_TRUE(!ciphertext.empty());
  EXPECT_TRUE(ciphertext != plaintext);

  std::string decrypted;
  ASSERT_TRUE(bsafe::service::secret::UnprotectSecret(ciphertext, decrypted));
  EXPECT_EQ(decrypted, plaintext);
}

TEST_CASE(SecretProtect_EmptyCiphertextRejected) {
  // Unprotect with no input must fail rather than producing an empty
  // string (which would be indistinguishable from a successfully
  // decrypted empty secret).
  std::string out;
  EXPECT_TRUE(!bsafe::service::secret::UnprotectSecret("", out));
  EXPECT_TRUE(out.empty());
}

TEST_CASE(SecretProtect_CorruptedCiphertextRejected) {
  std::string ciphertext;
  ASSERT_TRUE(bsafe::service::secret::ProtectSecret("real-secret", ciphertext));
  // Flip a byte in the middle of the blob. DPAPI signs its envelope
  // so any mutation must fail to decrypt.
  if (ciphertext.size() > 8) ciphertext[ciphertext.size() / 2] ^= 0x5A;
  std::string out;
  EXPECT_TRUE(!bsafe::service::secret::UnprotectSecret(ciphertext, out));
}

TEST_CASE(SecretProtect_CiphertextDiffersAcrossCalls) {
  // DPAPI mixes in a random IV per call, so two protections of the
  // same plaintext must not be byte-identical (defends against trivial
  // "this user has the same secret as that user" attacks if the blob
  // ever leaks into a log).
  std::string a, b;
  ASSERT_TRUE(bsafe::service::secret::ProtectSecret("same", a));
  ASSERT_TRUE(bsafe::service::secret::ProtectSecret("same", b));
  EXPECT_TRUE(a != b);
}

TEST_CASE(SecretRegistry_WriteThenReadReturnsPlaintext) {
  SecretTestKey k;
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"TheSecret", "hello-world"));
  std::string out = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"TheSecret", "fallback");
  EXPECT_EQ(out, std::string("hello-world"));
}

TEST_CASE(SecretRegistry_WriteRemovesLegacyPlaintext) {
  SecretTestKey k;
  // Plant a legacy plaintext REG_SZ value first to simulate the
  // pre-migration state.
  HKEY h = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ | KEY_WRITE, &h) == ERROR_SUCCESS);
  const wchar_t legacy[] = L"plaintext-legacy";
  ASSERT_TRUE(RegSetValueExW(h, L"TheSecret", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(legacy),
                             sizeof(legacy)) == ERROR_SUCCESS);
  RegCloseKey(h);

  // The write must overwrite-by-encrypting AND wipe the plaintext.
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"TheSecret", "new-secret"));

  HKEY ck = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ, &ck) == ERROR_SUCCESS);
  // Legacy REG_SZ must be gone.
  DWORD cb = 0, type = 0;
  LONG rc = RegQueryValueExW(ck, L"TheSecret", nullptr, &type, nullptr, &cb);
  EXPECT_EQ(rc, ERROR_FILE_NOT_FOUND);
  // <name>Enc REG_BINARY must exist.
  rc = RegQueryValueExW(ck, L"TheSecretEnc", nullptr, &type, nullptr, &cb);
  EXPECT_EQ(rc, ERROR_SUCCESS);
  EXPECT_EQ(type, REG_BINARY);
  RegCloseKey(ck);
}

TEST_CASE(SecretRegistry_LegacyPlaintextReadUpgradesInPlace) {
  // The transparent-upgrade flow: pre-existing plaintext value, no
  // encrypted variant. First Read returns the plaintext value AND
  // rewrites it as encrypted, deleting the legacy plaintext.
  SecretTestKey k;
  HKEY h = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ | KEY_WRITE, &h) == ERROR_SUCCESS);
  const wchar_t legacy[] = L"upgrade-me";
  ASSERT_TRUE(RegSetValueExW(h, L"Token", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(legacy),
                             sizeof(legacy)) == ERROR_SUCCESS);
  RegCloseKey(h);

  std::string out = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Token", "fallback");
  EXPECT_EQ(out, std::string("upgrade-me"));

  // After the read, the encrypted variant exists and the plaintext
  // variant is gone.
  HKEY ck = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ, &ck) == ERROR_SUCCESS);
  DWORD cb = 0, type = 0;
  LONG rc = RegQueryValueExW(ck, L"Token", nullptr, &type, nullptr, &cb);
  EXPECT_EQ(rc, ERROR_FILE_NOT_FOUND);
  rc = RegQueryValueExW(ck, L"TokenEnc", nullptr, &type, nullptr, &cb);
  EXPECT_EQ(rc, ERROR_SUCCESS);
  EXPECT_EQ(type, REG_BINARY);
  RegCloseKey(ck);

  // Second read must hit the encrypted-only path and return the
  // same plaintext (verifies the upgrade did not corrupt the value).
  std::string out2 = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Token", "fallback");
  EXPECT_EQ(out2, std::string("upgrade-me"));
}

TEST_CASE(SecretRegistry_ReadReturnsFallbackWhenAbsent) {
  SecretTestKey k;
  std::string out = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"NoSuchValue", "fallback-default");
  EXPECT_EQ(out, std::string("fallback-default"));
}

TEST_CASE(SecretRegistry_DeleteRemovesBothVariants) {
  SecretTestKey k;
  // Plant both: a plaintext legacy AND a fresh encrypted write.
  HKEY h = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ | KEY_WRITE, &h) == ERROR_SUCCESS);
  const wchar_t legacy[] = L"legacy";
  ASSERT_TRUE(RegSetValueExW(h, L"Both", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(legacy),
                             sizeof(legacy)) == ERROR_SUCCESS);
  RegCloseKey(h);
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Both", "encrypted"));
  // (Write side-effect already deletes the legacy; re-plant it for
  // this test to confirm Delete handles both names independently.)
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ | KEY_WRITE, &h) == ERROR_SUCCESS);
  ASSERT_TRUE(RegSetValueExW(h, L"Both", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(legacy),
                             sizeof(legacy)) == ERROR_SUCCESS);
  RegCloseKey(h);

  EXPECT_TRUE(bsafe::service::secret::DeleteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Both"));

  HKEY ck = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ, &ck) == ERROR_SUCCESS);
  DWORD cb = 0, type = 0;
  EXPECT_EQ(RegQueryValueExW(ck, L"Both", nullptr, &type, nullptr, &cb),
            ERROR_FILE_NOT_FOUND);
  EXPECT_EQ(RegQueryValueExW(ck, L"BothEnc", nullptr, &type, nullptr, &cb),
            ERROR_FILE_NOT_FOUND);
  RegCloseKey(ck);
}

TEST_CASE(SecretRegistry_WriteEmptyDeletesBothVariants) {
  // Documented contract: WriteProtectedString("") is equivalent to
  // DeleteProtectedString.
  SecretTestKey k;
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Slot", "original"));
  // Now "clear" via empty write.
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Slot", ""));
  std::string out = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Slot", "fallback");
  EXPECT_EQ(out, std::string("fallback"));
}

TEST_CASE(SecretRegistry_LeftoverPlaintextAfterEncryptedReadGetsWiped) {
  // Defence in depth: an external actor (MSI re-seed, manual regedit)
  // can land a plaintext value alongside an existing encrypted one.
  // ReadProtectedString must scrub the plaintext on the read path so
  // the migration is self-healing without requiring an explicit
  // upgrade pass.
  SecretTestKey k;
  ASSERT_TRUE(bsafe::service::secret::WriteProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Dual", "real-value"));
  HKEY h = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ | KEY_WRITE, &h) == ERROR_SUCCESS);
  const wchar_t leaked[] = L"leaked-via-regedit";
  ASSERT_TRUE(RegSetValueExW(h, L"Dual", 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(leaked),
                             sizeof(leaked)) == ERROR_SUCCESS);
  RegCloseKey(h);

  // Read returns the AUTHORITATIVE encrypted value, not the leaked
  // plaintext (which would otherwise let an attacker overwrite a
  // protected secret by writing the legacy name).
  std::string out = bsafe::service::secret::ReadProtectedString(
      HKEY_CURRENT_USER, k.path.c_str(), L"Dual", "fallback");
  EXPECT_EQ(out, std::string("real-value"));

  // The plaintext leftover must be gone after the read.
  HKEY ck = nullptr;
  ASSERT_TRUE(RegOpenKeyExW(HKEY_CURRENT_USER, k.path.c_str(), 0,
                            KEY_READ, &ck) == ERROR_SUCCESS);
  DWORD cb = 0, type = 0;
  EXPECT_EQ(RegQueryValueExW(ck, L"Dual", nullptr, &type, nullptr, &cb),
            ERROR_FILE_NOT_FOUND);
  RegCloseKey(ck);
}

// -----------------------------------------------------------------------------
// bsafe::corr (correlation id primitives)
// -----------------------------------------------------------------------------

TEST_CASE(BsafeCorr_DefaultIsEmpty) {
  // No Scope has been pushed on this thread before; Current() must be
  // empty so log sinks omit the opId field rather than synthesize one.
  EXPECT_TRUE(bsafe::corr::Current().empty());
}

TEST_CASE(BsafeCorr_GenerateProducesSixteenHex) {
  std::string id = bsafe::corr::Generate();
  EXPECT_EQ(id.size(), static_cast<std::size_t>(16));
  for (char c : id) {
    bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    EXPECT_TRUE(is_hex);
  }
}

TEST_CASE(BsafeCorr_GenerateUniqueAcrossCalls) {
  // Not a strict uniqueness guarantee (16 hex chars = 64 bits) but a
  // smoke test that the RNG actually advances between calls. Across
  // 1024 generations the birthday probability of any collision in 64
  // bits is vanishingly small; a failure here means the RNG is stuck.
  std::vector<std::string> seen;
  seen.reserve(1024);
  for (int i = 0; i < 1024; ++i) seen.push_back(bsafe::corr::Generate());
  std::sort(seen.begin(), seen.end());
  auto dup = std::adjacent_find(seen.begin(), seen.end());
  EXPECT_TRUE(dup == seen.end());
}

TEST_CASE(BsafeCorr_ScopeSetsAndRestores) {
  EXPECT_TRUE(bsafe::corr::Current().empty());
  {
    bsafe::corr::Scope s("op-outer");
    EXPECT_EQ(bsafe::corr::Current(), std::string("op-outer"));
  }
  EXPECT_TRUE(bsafe::corr::Current().empty());
}

TEST_CASE(BsafeCorr_ScopeNestsAndUnwinds) {
  // The outer scope must come back into view after the inner one
  // destructs; otherwise an inner-scoped helper that runs during a
  // longer operation would silently leak its id to the rest of the
  // outer body.
  bsafe::corr::Scope outer("op-A");
  EXPECT_EQ(bsafe::corr::Current(), std::string("op-A"));
  {
    bsafe::corr::Scope inner("op-B");
    EXPECT_EQ(bsafe::corr::Current(), std::string("op-B"));
  }
  EXPECT_EQ(bsafe::corr::Current(), std::string("op-A"));
}

TEST_CASE(BsafeCorr_ScopeDefaultConstructorGenerates) {
  bsafe::corr::Scope s;
  EXPECT_EQ(bsafe::corr::Current().size(), static_cast<std::size_t>(16));
}

TEST_CASE(BsafeCorr_ThreadIsolation) {
  // Each thread has its own current id. A Scope on thread A must NOT
  // leak into thread B; this would lead to crossed log lines and
  // defeat the entire point of the feature.
  bsafe::corr::Scope outer("main-thread-id");
  std::string seen_in_worker = "<unset>";
  std::thread w([&] {
    // The worker has never set a Scope; its current() must be empty.
    seen_in_worker = bsafe::corr::Current();
  });
  w.join();
  EXPECT_TRUE(seen_in_worker.empty());
  // The main thread's id is still in place.
  EXPECT_EQ(bsafe::corr::Current(), std::string("main-thread-id"));
}

// -----------------------------------------------------------------------------
// MetricsRegistry
// -----------------------------------------------------------------------------

TEST_CASE(Metrics_IsValidMetricName) {
  EXPECT_TRUE(bsafe::observability::IsValidMetricName("foo"));
  EXPECT_TRUE(bsafe::observability::IsValidMetricName("foo_bar"));
  EXPECT_TRUE(bsafe::observability::IsValidMetricName("ns:metric_42"));
  EXPECT_FALSE(bsafe::observability::IsValidMetricName(""));
  EXPECT_FALSE(bsafe::observability::IsValidMetricName("UpperCase"));
  EXPECT_FALSE(bsafe::observability::IsValidMetricName("with-dash"));
  EXPECT_FALSE(bsafe::observability::IsValidMetricName("with space"));
}

TEST_CASE(Metrics_CounterStartsAtZeroAndIncrements) {
  bsafe::observability::MetricsRegistry r;
  EXPECT_EQ(r.CounterValue("bsafe_backups_total"),
            static_cast<std::uint64_t>(0));
  r.IncrementCounter("bsafe_backups_total", "Backups started", 1);
  r.IncrementCounter("bsafe_backups_total", "Backups started", 3);
  EXPECT_EQ(r.CounterValue("bsafe_backups_total"),
            static_cast<std::uint64_t>(4));
}

TEST_CASE(Metrics_IncrementByZeroIsNoop) {
  bsafe::observability::MetricsRegistry r;
  r.IncrementCounter("c", "h", 0);
  EXPECT_EQ(r.CounterValue("c"), static_cast<std::uint64_t>(0));
}

TEST_CASE(Metrics_InvalidNameRejected) {
  bsafe::observability::MetricsRegistry r;
  r.IncrementCounter("BadName", "h", 1);
  // Reading by the same bad name returns 0 because nothing was
  // stored; this is the contract for "silently dropped".
  EXPECT_EQ(r.CounterValue("BadName"), static_cast<std::uint64_t>(0));
}

TEST_CASE(Metrics_GaugeSetAndAdd) {
  bsafe::observability::MetricsRegistry r;
  r.SetGauge("g", "h", 42.0);
  EXPECT_EQ(r.GaugeValue("g"), 42.0);
  r.AddGauge("g", "h", -10.0);
  EXPECT_EQ(r.GaugeValue("g"), 32.0);
  r.AddGauge("g2", "h2", 5.0);
  EXPECT_EQ(r.GaugeValue("g2"), 5.0);
}

TEST_CASE(Metrics_RenderEmitsPrometheusFormat) {
  bsafe::observability::MetricsRegistry r;
  r.IncrementCounter("bsafe_backups_total", "Total backups started", 7);
  r.SetGauge("bsafe_queue_depth", "Pending backups in queue", 3.0);
  std::string out = r.Render();
  // Counters render before gauges; both have HELP + TYPE lines.
  EXPECT_TRUE(out.find("# HELP bsafe_backups_total Total backups started") !=
              std::string::npos);
  EXPECT_TRUE(out.find("# TYPE bsafe_backups_total counter") !=
              std::string::npos);
  EXPECT_TRUE(out.find("bsafe_backups_total 7") != std::string::npos);
  EXPECT_TRUE(out.find("# TYPE bsafe_queue_depth gauge") != std::string::npos);
  EXPECT_TRUE(out.find("bsafe_queue_depth 3") != std::string::npos);
}

TEST_CASE(Metrics_RenderSortsAlphabetically) {
  bsafe::observability::MetricsRegistry r;
  r.IncrementCounter("z_total", "Z", 1);
  r.IncrementCounter("a_total", "A", 1);
  r.IncrementCounter("m_total", "M", 1);
  std::string out = r.Render();
  std::size_t a = out.find("a_total 1");
  std::size_t m = out.find("m_total 1");
  std::size_t z = out.find("z_total 1");
  EXPECT_TRUE(a != std::string::npos);
  EXPECT_TRUE(m != std::string::npos);
  EXPECT_TRUE(z != std::string::npos);
  EXPECT_TRUE(a < m && m < z);
}

TEST_CASE(Metrics_ConcurrentIncrement) {
  // Smoke test: 4 threads, 5000 increments each on the same counter.
  // Total must be exactly 20000; any torn write or missed bump fails.
  bsafe::observability::MetricsRegistry r;
  constexpr int kThreads = 4;
  constexpr int kPerThread = 5000;
  std::vector<std::thread> ts;
  for (int t = 0; t < kThreads; ++t) {
    ts.emplace_back([&]() {
      for (int i = 0; i < kPerThread; ++i) {
        r.IncrementCounter("concurrent", "concurrent test", 1);
      }
    });
  }
  for (auto& t : ts) t.join();
  EXPECT_EQ(r.CounterValue("concurrent"),
            static_cast<std::uint64_t>(kThreads * kPerThread));
}

// -----------------------------------------------------------------------------
// HealthRegistry
// -----------------------------------------------------------------------------

TEST_CASE(Health_EmptyRegistryIsOk) {
  bsafe::observability::HealthRegistry r;
  auto s = r.Evaluate();
  EXPECT_TRUE(s.overall == bsafe::observability::HealthStatus::kOk);
  EXPECT_TRUE(s.checks.empty());
}

TEST_CASE(Health_AllOkAggregatesOk) {
  bsafe::observability::HealthRegistry r;
  r.Register("a", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, "fine"};
  });
  r.Register("b", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, "fine"};
  });
  auto s = r.Evaluate();
  EXPECT_TRUE(s.overall == bsafe::observability::HealthStatus::kOk);
  EXPECT_EQ(s.checks.size(), static_cast<std::size_t>(2));
}

TEST_CASE(Health_OneDegradedShowsDegradedOverall) {
  bsafe::observability::HealthRegistry r;
  r.Register("a", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, "fine"};
  });
  r.Register("b", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kDegraded, "slow"};
  });
  auto s = r.Evaluate();
  EXPECT_TRUE(s.overall == bsafe::observability::HealthStatus::kDegraded);
}

TEST_CASE(Health_DownDominatesDegraded) {
  // Worst-of semantics: kDown must beat kDegraded in the aggregate.
  bsafe::observability::HealthRegistry r;
  r.Register("a", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kDegraded, "slow"};
  });
  r.Register("b", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kDown, "dead"};
  });
  auto s = r.Evaluate();
  EXPECT_TRUE(s.overall == bsafe::observability::HealthStatus::kDown);
}

TEST_CASE(Health_ChecksAreSortedByName) {
  bsafe::observability::HealthRegistry r;
  r.Register("zzz", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, ""};
  });
  r.Register("aaa", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, ""};
  });
  r.Register("mmm", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, ""};
  });
  auto s = r.Evaluate();
  EXPECT_EQ(s.checks.size(), static_cast<std::size_t>(3));
  EXPECT_EQ(s.checks[0].name, std::string("aaa"));
  EXPECT_EQ(s.checks[1].name, std::string("mmm"));
  EXPECT_EQ(s.checks[2].name, std::string("zzz"));
}

TEST_CASE(Health_ProducerExceptionBecomesDown) {
  // A producer that throws must NOT poison the whole aggregate.
  // It should appear as one Down check; siblings still evaluate.
  bsafe::observability::HealthRegistry r;
  r.Register("buggy", []() -> bsafe::observability::HealthCheckResult {
    throw std::runtime_error("boom");
  });
  r.Register("ok", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kOk, "fine"};
  });
  auto s = r.Evaluate();
  EXPECT_TRUE(s.overall == bsafe::observability::HealthStatus::kDown);
  EXPECT_EQ(s.checks.size(), static_cast<std::size_t>(2));
  // The buggy check carries a message referencing the throw text.
  bsafe::observability::HealthCheckResult* buggy = nullptr;
  for (auto& c : s.checks) {
    if (c.name == "buggy") buggy = &c.result;
  }
  EXPECT_TRUE(buggy != nullptr);
  if (buggy) {
    EXPECT_TRUE(buggy->message.find("boom") != std::string::npos);
  }
}

TEST_CASE(Health_UnregisterRemovesCheck) {
  bsafe::observability::HealthRegistry r;
  r.Register("only", []() {
    return bsafe::observability::HealthCheckResult{
        bsafe::observability::HealthStatus::kDown, "x"};
  });
  EXPECT_EQ(r.Evaluate().checks.size(), static_cast<std::size_t>(1));
  r.Unregister("only");
  EXPECT_EQ(r.Evaluate().checks.size(), static_cast<std::size_t>(0));
}

// -----------------------------------------------------------------------------
// AgentAuthState (Task 5 FSM)
// -----------------------------------------------------------------------------

namespace {

// In-memory Backend so tests do not touch the real registry. The
// production wiring (a thin shim over bsafe::service::registry) is
// in service_main.cpp; the contract is identical so anything that
// passes here behaves the same way against HKLM.
struct FakeAuthBackend : public bsafe::service::auth::Backend {
  std::string agent_token;
  std::string pairing_secret;

  std::string GetAgentToken() override { return agent_token; }
  void SetAgentToken(const std::string& v) override { agent_token = v; }
  void DeleteAgentToken() override { agent_token.clear(); }
  std::string GetPairingSecret() override { return pairing_secret; }
  void SetPairingSecret(const std::string& v) override { pairing_secret = v; }
};

}  // namespace

TEST_CASE(AuthFsm_CurrentReflectsEmptyRegistry) {
  FakeAuthBackend be;
  bsafe::service::auth::AgentAuthState s(be);
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kUnenrolled);
}

TEST_CASE(AuthFsm_CurrentReflectsPairingPresented) {
  FakeAuthBackend be;
  be.pairing_secret = "ps";
  bsafe::service::auth::AgentAuthState s(be);
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kPairingPresented);
  // Pairing always wins over a present token (the agent's outbound
  // header bundle uses x-pairing-secret in preference).
  be.agent_token = "tok";
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kPairingPresented);
}

TEST_CASE(AuthFsm_CurrentReflectsTokenActive) {
  FakeAuthBackend be;
  be.agent_token = "tok";
  bsafe::service::auth::AgentAuthState s(be);
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kTokenActive);
}

TEST_CASE(AuthFsm_ClassifyOkWithTokenIsTokenIssued) {
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(200, "", true) ==
              bsafe::service::auth::ResponseClass::kOkAgentTokenIssued);
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(204, "x", true) ==
              bsafe::service::auth::ResponseClass::kOkAgentTokenIssued);
}

TEST_CASE(AuthFsm_ClassifyOkWithoutTokenIsNoTokenChange) {
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(200, "", false) ==
              bsafe::service::auth::ResponseClass::kOkNoTokenChange);
}

TEST_CASE(AuthFsm_Classify401MessagesMatchManagerStrings) {
  using bsafe::service::auth::ResponseClass;
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  401, "Agent token presented but server has no record.",
                  false) == ResponseClass::kUnauthorizedServerHasNoRecord);
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  401, "Agent token invalid. An administrator must rotate",
                  false) == ResponseClass::kUnauthorizedTokenInvalid);
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  401, "Agent token missing. Administrator must issue",
                  false) == ResponseClass::kUnauthorizedTokenMissing);
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  401, "Agent has not enrolled (no agent token on file).",
                  false) == ResponseClass::kUnauthorizedNotEnrolled);
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  403, "Agent was disconnected by administrator. Re-enrollment requires a new pairing secret.",
                  false) == ResponseClass::kAdministrativelyDisconnected);
  // An unrecognised 401 is transient (do not mutate state).
  EXPECT_TRUE(bsafe::service::auth::ClassifyResponse(
                  401, "Something else entirely", false) ==
              ResponseClass::kTransientFailure);
}

TEST_CASE(AuthFsm_ApplyAdminDisconnectClearsToken) {
  FakeAuthBackend be;
  be.agent_token = "old-token";
  bsafe::service::auth::AgentAuthState s(be);
  auto next = s.Apply(403,
                      "Agent was disconnected by administrator. Re-enrollment requires a new pairing secret.",
                      "");
  EXPECT_TRUE(be.agent_token.empty());
  EXPECT_TRUE(next == bsafe::service::auth::AuthState::kUnenrolled);
}

TEST_CASE(AuthFsm_ApplyOkWithTokenStoresAndClearsPairing) {
  FakeAuthBackend be;
  be.pairing_secret = "ps-from-installer";
  bsafe::service::auth::AgentAuthState s(be);
  auto next = s.Apply(200, "", "fresh-token");
  EXPECT_EQ(be.agent_token, std::string("fresh-token"));
  EXPECT_TRUE(be.pairing_secret.empty());
  EXPECT_TRUE(next == bsafe::service::auth::AuthState::kTokenActive);
}

TEST_CASE(AuthFsm_ApplyOkWithTokenIsIdempotent) {
  // A second 2xx with the same token must not re-write the registry
  // (avoids triggering a registry-watcher cascade). The FSM does
  // this by reading the current token first; the SetAgentToken
  // count via the backend therefore stays at 1.
  struct CountingBackend : FakeAuthBackend {
    int sets = 0;
    void SetAgentToken(const std::string& v) override {
      ++sets;
      agent_token = v;
    }
  } be;
  bsafe::service::auth::AgentAuthState s(be);
  s.Apply(200, "", "same-token");
  s.Apply(200, "", "same-token");
  EXPECT_EQ(be.sets, 1);
}

TEST_CASE(AuthFsm_ApplyServerHasNoRecordClearsToken) {
  FakeAuthBackend be;
  be.agent_token = "stale";
  bsafe::service::auth::AgentAuthState s(be);
  auto next = s.Apply(
      401, "Agent token presented but server has no record.", "");
  EXPECT_TRUE(be.agent_token.empty());
  EXPECT_TRUE(next == bsafe::service::auth::AuthState::kUnenrolled);
}

TEST_CASE(AuthFsm_ApplyTokenInvalidKeepsToken) {
  // The whole point of the FSM: a 401 "invalid" must NOT silently
  // wipe state that the operator could otherwise use to recover.
  FakeAuthBackend be;
  be.agent_token = "previously-good";
  bsafe::service::auth::AgentAuthState s(be);
  auto next = s.Apply(
      401, "Agent token invalid. An administrator must rotate.", "");
  EXPECT_EQ(be.agent_token, std::string("previously-good"));
  EXPECT_TRUE(next ==
              bsafe::service::auth::AuthState::kTokenRejectedNeedsOperator);
}

TEST_CASE(AuthFsm_ApplyTokenMissingKeepsToken) {
  FakeAuthBackend be;
  be.agent_token = "previously-good";
  bsafe::service::auth::AgentAuthState s(be);
  auto next = s.Apply(
      401, "Agent token missing. Administrator must issue.", "");
  EXPECT_EQ(be.agent_token, std::string("previously-good"));
  EXPECT_TRUE(next ==
              bsafe::service::auth::AuthState::kTokenRejectedNeedsOperator);
}

TEST_CASE(AuthFsm_ApplyOkClearsStickyRejection) {
  // If the operator rotates and the next response is 2xx, the
  // sticky rejection flag must clear so the health check recovers.
  FakeAuthBackend be;
  be.agent_token = "tok";
  bsafe::service::auth::AgentAuthState s(be);
  s.Apply(401, "Agent token invalid.", "");
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kTokenRejectedNeedsOperator);
  s.Apply(200, "", "");
  EXPECT_TRUE(s.Current() ==
              bsafe::service::auth::AuthState::kTokenActive);
}

TEST_CASE(AuthFsm_ApplyTransientFailureDoesNotMutate) {
  FakeAuthBackend be;
  be.agent_token = "tok";
  be.pairing_secret = "";
  bsafe::service::auth::AgentAuthState s(be);
  s.Apply(503, "Service Unavailable", "");
  EXPECT_EQ(be.agent_token, std::string("tok"));
  EXPECT_TRUE(s.Current() == bsafe::service::auth::AuthState::kTokenActive);
}

TEST_CASE(AuthFsm_ApplyLogsTransitions) {
  FakeAuthBackend be;
  std::vector<std::string> log;
  bsafe::service::auth::AgentAuthState s(
      be, [&](const std::string& m) { log.push_back(m); });
  s.Apply(200, "", "fresh-token");
  // Expect at least the "stored token" log line.
  bool found_stored = false;
  for (const auto& line : log) {
    if (line.find("stored agent token") != std::string::npos) found_stored = true;
  }
  EXPECT_TRUE(found_stored);
}

TEST_CASE(AuthFsm_ApplyEmitsMetricNameForEveryClass) {
  // Smoke test that the metric sink fires once per Apply with a
  // recognisable name. We do not assert exact name strings (they're
  // tied to ResponseClassText) but we do assert non-empty + prefix.
  FakeAuthBackend be;
  std::vector<std::string> metrics;
  bsafe::service::auth::AgentAuthState s(
      be, nullptr, [&](const std::string& n) { metrics.push_back(n); });
  s.Apply(200, "", "tok");
  s.Apply(401, "Agent token invalid.", "");
  EXPECT_EQ(metrics.size(), static_cast<std::size_t>(2));
  for (const auto& n : metrics) {
    EXPECT_TRUE(n.find("bsafe_agent_auth_") == 0);
    EXPECT_TRUE(n.find("_total") != std::string::npos);
  }
}

// -----------------------------------------------------------------------------
// CLI correlation-id propagation (BENDOC Task 8e)
//
// These tests cover the *injection* half of the propagation chain: when a
// parent (service IPC scope, UpdaterService Scope, future GUI scope) has
// pushed a `bsafe::corr::Scope`, every CLI invocation must inherit the id
// as `--op-id <hex>`. We test the pure helper directly to keep the suite
// independent of the actual subprocess spawn (which would require either
// the bsafe.exe binary on disk or a fixture pipe; covered by the
// integration harness when it lands per BENDOC task 10).
//
// The helper is a local copy of `with_propagated_op_id` from
// bsafe_core/src/bsafe_core.cpp; the contract under test is the one the
// production helper relies on, not a behaviour-equivalent reimplementation.
// Update this fixture in lock-step if that contract changes.
// -----------------------------------------------------------------------------

namespace {

inline std::vector<std::wstring> WithPropagatedOpIdForTest(
    const std::vector<std::wstring>& args) {
  const std::string& cur = bsafe::corr::Current();
  if (cur.empty()) return args;
  for (const auto& a : args) {
    if (a == L"--op-id") return args;
  }
  std::vector<std::wstring> out = args;
  out.push_back(L"--op-id");
  out.emplace_back(cur.begin(), cur.end());
  return out;
}

}  // namespace

TEST_CASE(CorrCli_NoScopeLeavesArgsUnchanged) {
  // No Scope active on this thread; the helper must return the args
  // verbatim so plain `bsafe.exe diag` from a developer shell does not
  // get a phantom --op-id appended.
  EXPECT_TRUE(bsafe::corr::Current().empty());
  std::vector<std::wstring> in = {L"diag", L"--repo", L"C:\\repo"};
  auto out = WithPropagatedOpIdForTest(in);
  EXPECT_EQ(out.size(), in.size());
  for (size_t i = 0; i < in.size(); ++i) EXPECT_TRUE(out[i] == in[i]);
}

TEST_CASE(CorrCli_ScopePropagatesOpId) {
  bsafe::corr::Scope s("abc123");
  std::vector<std::wstring> in = {L"backup", L"--volume", L"C:"};
  auto out = WithPropagatedOpIdForTest(in);
  // Original three args + "--op-id" + value.
  EXPECT_EQ(out.size(), static_cast<std::size_t>(5));
  EXPECT_TRUE(out[0] == L"backup");
  EXPECT_TRUE(out[3] == L"--op-id");
  EXPECT_TRUE(out[4] == L"abc123");
}

TEST_CASE(CorrCli_ExplicitArgWins) {
  // The caller already chose an id (e.g. a service that wants the
  // child to log the IPC requestId rather than the worker thread's
  // current Scope). The helper must NOT clobber that choice with the
  // ambient Scope id.
  bsafe::corr::Scope s("ambient-id");
  std::vector<std::wstring> in = {
      L"backup", L"--op-id", L"caller-chosen", L"--volume", L"C:"};
  auto out = WithPropagatedOpIdForTest(in);
  // Length unchanged: no second --op-id was appended.
  EXPECT_EQ(out.size(), in.size());
  for (size_t i = 0; i < in.size(); ++i) EXPECT_TRUE(out[i] == in[i]);
  // The caller-chosen id is still in the slot it occupied.
  EXPECT_TRUE(out[2] == L"caller-chosen");
}

TEST_CASE(CorrCli_PropagatedIdMatchesGeneratedScope) {
  // Smoke test that a default-constructed Scope (no explicit id) still
  // makes the helper inject a non-empty 16-hex id.
  bsafe::corr::Scope s;
  std::vector<std::wstring> in = {L"diag"};
  auto out = WithPropagatedOpIdForTest(in);
  EXPECT_EQ(out.size(), static_cast<std::size_t>(3));
  EXPECT_TRUE(out[1] == L"--op-id");
  EXPECT_EQ(out[2].size(), static_cast<std::size_t>(16));
}

TEST_CASE(RecoverAuthz_RejectsEmptyAndUnc) {
  auto empty = bsafe::service::CanonicalizeLivePath(L"");
  EXPECT_FALSE(empty.allowed);
  EXPECT_EQ(empty.error_code, std::string("error.recover.path_invalid"));

  auto unc = bsafe::service::CanonicalizeLivePath(L"\\\\server\\share\\file.txt");
  EXPECT_FALSE(unc.allowed);
  EXPECT_EQ(unc.error_code, std::string("error.recover.path_invalid"));

  // Device-namespace UNC must not sneak past as a local \\?\ path.
  auto uncDevice = bsafe::service::CanonicalizeLivePath(L"\\\\?\\UNC\\server\\share\\file.txt");
  EXPECT_FALSE(uncDevice.allowed);
  EXPECT_TRUE(bsafe::service::IsRejectedRemotePath(L"\\\\?\\UNC\\server\\share\\x"));
  EXPECT_FALSE(bsafe::service::IsRejectedRemotePath(L"C:\\Windows\\System32"));
  EXPECT_FALSE(bsafe::service::IsRejectedRemotePath(L"\\\\?\\C:\\Windows\\System32"));
}

TEST_CASE(RecoverAuthz_AllowsWritableScratchFile) {
  ScratchDir scratch;
  const fs::path file = scratch.path / "owned.txt";
  {
    std::ofstream out(file, std::ios::binary);
    out << "hello";
  }
  auto r = bsafe::service::CheckLiveWriteAccess(nullptr, file.wstring());
  EXPECT_TRUE(r.allowed);
  EXPECT_TRUE(r.target_exists);
  EXPECT_FALSE(r.checked_as_create);
}

TEST_CASE(RecoverAuthz_AllowsCreateInWritableParent) {
  ScratchDir scratch;
  const fs::path missing = scratch.path / "does-not-exist-yet.txt";
  auto r = bsafe::service::CheckLiveWriteAccess(nullptr, missing.wstring());
  EXPECT_TRUE(r.allowed);
  EXPECT_FALSE(r.target_exists);
  EXPECT_TRUE(r.checked_as_create);
}

TEST_CASE(RecoverAuthz_DeniesReadOnlyAclFile) {
  ScratchDir scratch;
  const fs::path file = scratch.path / "readonly.txt";
  {
    std::ofstream out(file, std::ios::binary);
    out << "x";
  }

  HANDLE procTok = nullptr;
  ASSERT_TRUE(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &procTok));
  DWORD needed = 0;
  GetTokenInformation(procTok, TokenUser, nullptr, 0, &needed);
  std::vector<unsigned char> buf(needed);
  ASSERT_TRUE(GetTokenInformation(procTok, TokenUser, buf.data(), needed, &needed));
  CloseHandle(procTok);
  auto* tu = reinterpret_cast<TOKEN_USER*>(buf.data());

  EXPLICIT_ACCESSW ea{};
  ea.grfAccessPermissions = GENERIC_READ;
  ea.grfAccessMode = SET_ACCESS;
  ea.grfInheritance = NO_INHERITANCE;
  ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
  ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(tu->User.Sid);

  PACL acl = nullptr;
  ASSERT_TRUE(SetEntriesInAclW(1, &ea, nullptr, &acl) == ERROR_SUCCESS);
  ASSERT_TRUE(SetNamedSecurityInfoW(const_cast<LPWSTR>(file.wstring().c_str()), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                    nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS);
  LocalFree(acl);

  auto r = bsafe::service::CheckLiveWriteAccess(nullptr, file.wstring());
  EXPECT_FALSE(r.allowed);
  EXPECT_EQ(r.error_code, std::string("error.recover.access_denied"));
}

TEST_CASE(RecoverPathMap_MapsDriveRelativeNtfsPath) {
  ScratchDir scratch;
  const fs::path file = scratch.path / "map-me.txt";
  {
    std::ofstream out(file, std::ios::binary);
    out << "y";
  }
  auto m = bsafe::service::MapLivePathToSnapshotAddress(file.wstring());
  ASSERT_TRUE(m.ok);
  EXPECT_FALSE(m.volume_root.empty());
  EXPECT_FALSE(m.ntfs_path.empty());
  EXPECT_TRUE(m.ntfs_path[0] == L'\\');
  // Relative NTFS path should include the leaf name.
  EXPECT_TRUE(m.ntfs_path.find(L"map-me.txt") != std::wstring::npos);
}

TEST_CASE(RecoverJobQueue_EnforcesCapsAndOwnership) {
  bsafe::service::SelfServiceRecoverPolicy policy;
  policy.enabled = true;
  policy.max_jobs = 2;
  policy.max_jobs_per_user = 1;
  bsafe::service::RecoverJobQueue q(policy);

  bsafe::service::RecoverJob j1;
  auto r1 = q.TryEnqueue("S-1-5-21-A", bsafe::service::RecoverJobKind::kGet, L"C:\\a", L"C:\\a",
                         "snap1", j1);
  EXPECT_TRUE(r1 == bsafe::service::RecoverEnqueueResult::kOk);

  bsafe::service::RecoverJob j2;
  auto r2 = q.TryEnqueue("S-1-5-21-A", bsafe::service::RecoverJobKind::kGet, L"C:\\b", L"C:\\b",
                         "snap1", j2);
  EXPECT_TRUE(r2 == bsafe::service::RecoverEnqueueResult::kPerUserCap);

  bsafe::service::RecoverJob j3;
  auto r3 = q.TryEnqueue("S-1-5-21-B", bsafe::service::RecoverJobKind::kGet, L"C:\\c", L"C:\\c",
                         "snap1", j3);
  EXPECT_TRUE(r3 == bsafe::service::RecoverEnqueueResult::kOk);

  bsafe::service::RecoverJob j4;
  auto r4 = q.TryEnqueue("S-1-5-21-C", bsafe::service::RecoverJobKind::kGet, L"C:\\d", L"C:\\d",
                         "snap1", j4);
  EXPECT_TRUE(r4 == bsafe::service::RecoverEnqueueResult::kGlobalCap);

  bsafe::service::RecoverJob got;
  EXPECT_FALSE(q.TryGet(j1.id, "S-1-5-21-B", got));
  EXPECT_TRUE(q.TryGet(j1.id, "S-1-5-21-A", got));
  EXPECT_TRUE(q.Cancel(j1.id, "S-1-5-21-A"));
  EXPECT_EQ(q.ActiveCount(), 1);
}

TEST_CASE(RecoverJobQueue_DisabledRejectsEnqueue) {
  bsafe::service::SelfServiceRecoverPolicy policy;
  policy.enabled = false;
  bsafe::service::RecoverJobQueue q(policy);
  bsafe::service::RecoverJob j;
  auto r = q.TryEnqueue("S-1-5-21-A", bsafe::service::RecoverJobKind::kProbe, L"C:\\a", L"", "", j);
  EXPECT_TRUE(r == bsafe::service::RecoverEnqueueResult::kDisabled);
}

// -----------------------------------------------------------------------------
// Runner
// -----------------------------------------------------------------------------

int main() {
  int failed_cases = 0;
  int passed_cases = 0;
  for (const auto& tc : AllTests()) {
    Ctx().fail_count = 0;
    Ctx().current_test = tc.name;
    Ctx().last_failure_detail.clear();
    std::cout << "RUN  " << tc.name << "\n";
    try {
      tc.body();
    } catch (const std::exception& e) {
      ::RecordFailure(__FILE__, __LINE__,
                      std::string("uncaught exception: ") + e.what());
    } catch (...) {
      ::RecordFailure(__FILE__, __LINE__, "uncaught non-std exception");
    }
    if (Ctx().fail_count == 0) {
      std::cout << "PASS " << tc.name << "\n";
      ++passed_cases;
    } else {
      std::cout << "FAIL " << tc.name << " (" << Ctx().fail_count
                << " expectation failure(s))\n";
      ++failed_cases;
    }
  }
  std::cout << "\nSummary: " << passed_cases << " passed, " << failed_cases
            << " failed, " << AllTests().size() << " total\n";
  return failed_cases == 0 ? 0 : 1;
}
