#include <cstdlib>
#include <cstring>

namespace {
  bool saw_fixed_path;

  [[gnu::constructor]] void observe_environment() {
    const char *path = std::getenv("PATH");
    saw_fixed_path = path && std::strcmp(path, "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin") == 0 && !std::getenv("UNLISTED");
  }
}

extern "C" bool library_started_with_fixed_path() {
  return saw_fixed_path;
}
