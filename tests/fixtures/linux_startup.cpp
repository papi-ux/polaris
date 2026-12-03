#include "src/platform/linux/startup_environment.h"

#include <cstdio>

namespace startup = platf::startup;
extern "C" bool library_started_with_fixed_path();

namespace {
  void prepare_fixture(int argc, char **argv, char **env) {
    if (argc != 2) _exit(2);
    if (std::strcmp(argv[1], "auto") == 0) {
      startup::preinit(argc, argv, env);
      return;
    }
    if (std::strcmp(argv[1], "check") == 0) {
      startup::report(startup::valid(env));
      return;
    }
    startup::prepare(std::strcmp(argv[1], "desktop") == 0 ? startup::mode::desktop : startup::mode::capture_helper, argv, env);
  }

  [[gnu::used, gnu::section(".preinit_array")]]
  constexpr auto before_libraries = &prepare_fixture;

  int tray_calls;
  int create_tray() {
    return ++tray_calls;
  }

  // Observe the process environment at constructor time as well as in main.
  const bool constructor_observed_clean = startup::valid(environ);
}

int main(int, char **argv) {
  if (std::strcmp(argv[1], "auto") == 0) startup::enter_main();
  startup::init_tray(create_tray);
  std::printf("%d %d %d\n", library_started_with_fixed_path(), constructor_observed_clean, tray_calls);
  for (auto entry = environ; *entry; ++entry) std::puts(*entry);
}
