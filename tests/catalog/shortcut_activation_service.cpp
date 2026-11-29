// A real GApplication whose Activate reply is released by the test.
#include <gio/gio.h>

#include <cstdio>
#include <cstdlib>

namespace {
  void startup(GApplication *app, gpointer) {
    g_application_hold(app);
    std::puts("ready");
    std::fflush(stdout);
  }

  void activate(GApplication *, gpointer) {
    std::puts("Activate");
    std::fflush(stdout);
    if (std::getchar() != '\n') {
      std::exit(EXIT_FAILURE);
    }
  }
}

int main(int argc, char **argv) {
  auto *app = g_application_new("org.example.PolarisActivation", G_APPLICATION_IS_SERVICE);
  g_signal_connect(app, "startup", G_CALLBACK(startup), nullptr);
  g_signal_connect(app, "activate", G_CALLBACK(activate), nullptr);
  const int status = g_application_run(app, argc, argv);
  g_object_unref(app);
  return status;
}
