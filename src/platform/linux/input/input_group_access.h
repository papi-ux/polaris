/**
 * @file src/platform/linux/input/input_group_access.h
 * @brief Whether the streaming account can still open its own isolated input devices.
 *
 * Seat isolation assigns the devices Polaris creates for a client to the
 * `seat-polaris` seat, which stops logind from granting the local desktop
 * session an automatic `uaccess` ACL for them. That ACL is also what normally
 * gives Polaris itself access, so once it is gone the bundled rules'
 * `GROUP="input"` and mode `0660` are the entire access policy. An account
 * outside `input` can no longer open the devices Polaris just created, and
 * neither can the streamed game: gamepads and the virtual keyboard and mouse
 * stop working with nothing in the failure pointing at group membership.
 *
 * Enumeration reports zero visible virtual gamepads and the game sees no
 * controller at all, which reads as a broken isolation feature rather than a
 * missing group. It is cheap to check up front, so it is checked and reported
 * once instead of being diagnosed from a support thread.
 *
 * See input_seat_isolation.h for the marker the udev rules match on.
 */
#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace platf::input_access {

  /// The group the bundled udev rules give the isolated devices to.
  constexpr std::string_view input_group = "input";

  /// What the host says about one account's `input` group membership.
  struct input_group_status_t {
    std::string user;  ///< Account the check applies to, for the message.
    bool group_exists = false;  ///< Whether the host has an `input` group at all.
    bool member = false;  ///< Whether the account is in it.
  };

  /// Which seat isolation options a configuration has turned on.
  struct seat_isolation_options_t {
    bool gamepad = false;
    bool keyboard_mouse = false;

    bool any() const {
      return gamepad || keyboard_mouse;
    }
  };

  /// Read the two seat isolation options out of the active configuration.
  seat_isolation_options_t configured_seat_isolation();

  /// Name the devices the enabled options apply to, for the message.
  std::string isolated_device_summary(const seat_isolation_options_t &options);

  /**
   * @brief Whether the host boots an ostree image, where usermod is not enough.
   *
   * On ostree systems the `input` group is defined in /usr/lib/group rather than
   * /etc/group, so `usermod -aG input` fails outright: the group database it
   * writes has no such group to add anyone to.
   */
  bool host_is_ostree_booted();

  /// Whether Universal Blue's `ujust` recipe runner is on PATH.
  bool host_has_ujust();

  /**
   * @brief The shell command that copies one group's definition out of an ostree image into /etc/group.
   *
   * usermod writes /etc/group only, so a group an ostree image defines in /usr/lib/group has to be
   * copied over before anyone can be added to it. The match is anchored on the whole name and its
   * colon, so it copies that group's line and nothing that merely starts with or contains the name.
   * The input group's remedy prints it. It is harmless for a group the image ships, and never used
   * for polaris-kms, whose line in /etc/group stops rpm-ostree from applying any change.
   *
   * @param group The group to copy.
   */
  inline std::string image_group_copy_command(std::string_view group) {
    std::string command = "grep ^";
    command += group;
    command += ": /usr/lib/group >> /etc/group";
    return command;
  }

  /**
   * @brief The command that adds an account to the group.
   *
   * Pure, so the ostree variants can be tested without an ostree host.
   *
   * @param user Account to add.
   * @param ostree_host Whether the group lives in /usr/lib/group.
   * @param has_ujust Whether Universal Blue's `ujust` is available.
   */
  std::string input_group_remedy_command(std::string_view user, bool ostree_host, bool has_ujust);

  /// The remedy for this host, detected.
  std::string input_group_remedy_command(std::string_view user);

  /**
   * @brief Explain a configuration that cannot work as configured.
   *
   * Pure: the caller supplies both the configuration and what was found on the
   * host, so the message is testable without a host that reproduces it.
   *
   * @return The warning, or empty when the configuration is fine.
   */
  std::string seat_isolation_access_warning(
    const seat_isolation_options_t &options,
    const input_group_status_t &status
  );

  /// Look up one account's membership by name.
  input_group_status_t input_group_status_for_user(std::string_view user);

  /// Look up the membership of the account this process runs as.
  input_group_status_t current_input_group_status();

  /**
   * @brief The account `--setup-host` should report on.
   *
   * Host setup runs under `sudo`, so the process' own membership is root's and
   * says nothing about the account that will actually stream. `SUDO_USER` names
   * the account that asked for it.
   */
  std::string setup_host_target_user();

  /// Injectable account/path access probe used by the setup-host readiness check.
  using input_node_access_probe_t =
    std::function<bool(std::string_view user, std::string_view path, int mode)>;

  /**
   * @brief Whether the live process account can open both virtual-input nodes.
   *
   * The injectable overload keeps the account/path routing contract testable.
   * If `SUDO_USER` differs from the running process account, readiness is unknown
   * and fails closed without invoking the probe; database membership cannot prove
   * which supplementary groups the original shell currently has.
   */
  bool setup_host_target_can_access_input_nodes(const input_node_access_probe_t &probe);
  bool setup_host_target_can_access_input_nodes();

  /**
   * @brief Advice for `--setup-host` to print, or empty when the account is ready.
   *
   * Host setup runs before the configuration is parsed, so it cannot know
   * whether seat isolation is enabled and states the requirement conditionally.
   * Preparing the host is the moment to mention it either way.
   */
  std::string setup_host_input_group_advice();

  /// Warn once at startup when seat isolation cannot work for this account.
  void warn_if_seat_isolation_lacks_input_group();

}  // namespace platf::input_access
