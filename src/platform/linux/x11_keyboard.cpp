/**
 * @file src/platform/linux/x11_keyboard.cpp
 * @brief Wait for the X server to enable the keyboard that Polaris just registered.
 */
#include "x11_keyboard.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <xcb/xcbext.h>
#include <xcb/xinput.h>

using namespace std::chrono_literals;

namespace platf {
  namespace {
    using steady_clock = std::chrono::steady_clock;

    // Admission runs before control packets are accepted. Keep a grabbed or
    // unresponsive X server from holding it up while waiting for XI replies.
    template<class Reply, class Cookie>
    auto read_reply(xcb_connection_t *connection, Cookie cookie, steady_clock::time_point deadline) {
      void *reply = nullptr;
      if (xcb_flush(connection) > 0) {
        while (steady_clock::now() < deadline && !xcb_connection_has_error(connection)) {
          if (xcb_poll_for_reply(connection, cookie.sequence, &reply, nullptr)) break;
          std::this_thread::sleep_for(2ms);
        }
      }
      return std::unique_ptr<Reply, decltype(&std::free)>(static_cast<Reply *>(reply), &std::free);
    }
  }

  bool wait_for_x11_keyboard(const std::vector<std::string> &nodes) {
    if (nodes.empty()) return false;
    const auto deadline = steady_clock::now() + 500ms;
    std::unique_ptr<xcb_connection_t, decltype(&xcb_disconnect)> connection(
      xcb_connect(nullptr, nullptr), xcb_disconnect);
    auto *xcb = connection.get();
    if (!xcb || xcb_connection_has_error(xcb)) return false;

    // Send the core request after extension discovery. Its reply also establishes
    // that xcb has the extension opcode before the first XI request needs it.
    xcb_prefetch_extension_data(xcb, &xcb_input_id);
    constexpr std::string_view device_node = "Device Node";
    const auto atom = read_reply<xcb_intern_atom_reply_t>(
      xcb, xcb_intern_atom(xcb, 0, device_node.size(), device_node.data()), deadline);
    if (!atom) return false;
    const auto version = read_reply<xcb_input_xi_query_version_reply_t>(
      xcb, xcb_input_xi_query_version(xcb, 2, 0), deadline);
    if (!version || version->major_version < 2) return false;

    do {
      const auto devices = read_reply<xcb_input_xi_query_device_reply_t>(
        xcb, xcb_input_xi_query_device(xcb, XCB_INPUT_DEVICE_ALL), deadline);
      if (!devices) return false;
      for (auto it = xcb_input_xi_query_device_infos_iterator(devices.get()); it.rem;
           xcb_input_xi_device_info_next(&it)) {
        const auto &device = *it.data;
        if (!device.enabled || !device.attachment || device.type != XCB_INPUT_DEVICE_TYPE_SLAVE_KEYBOARD) continue;
        const auto property = read_reply<xcb_input_xi_get_property_reply_t>(xcb,
          xcb_input_xi_get_property(xcb, device.deviceid, 0, atom->atom, XCB_ATOM_STRING, 0, 256), deadline);
        if (!property || property->type != XCB_ATOM_STRING || property->format != 8 || property->bytes_after) continue;
        std::string_view node(static_cast<const char *>(xcb_input_xi_get_property_items(property.get())), property->num_items);
        if (node.ends_with('\0')) node.remove_suffix(1);
        if (std::ranges::find(nodes, node) != nodes.end()) return true;
      }
      std::this_thread::sleep_until(std::min(deadline, steady_clock::now() + 10ms));
    } while (steady_clock::now() < deadline);
    return false;
  }
}  // namespace platf
