/**
 * @file src/platform/linux/x11_keyboard.h
 * @brief Xorg hotplug readiness for a host uinput keyboard.
 */
#pragma once

#include <string>
#include <vector>

namespace platf {
  bool wait_for_x11_keyboard(const std::vector<std::string> &nodes);
}
