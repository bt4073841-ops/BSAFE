// Stub until bsafe_core + platform_posix are linked (see RECOVERY_LINUX_PORT.md).
#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  std::fprintf(stderr,
      "bsafe-recovery: Linux build is not yet linked to BSAFE core.\n"
      "See docs/developer/bsafe/RECOVERY_LINUX_PORT.md\n");
  return 2;
}
