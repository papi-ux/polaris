# Eden and Lutris Game Sources

Open **Marketplace**, select **Game Sources** and inspect **Eden** or **Lutris**. Each card describes the local data Polaris will read. Choose **Connect Eden games** or **Connect Lutris games** to grant access. In the Library, review the games, check the installation and confirm the ones to add. To stop future discovery, open **Manage Plugin** and choose **Disconnect Source**, **Revoke Access** or **Uninstall**. A game you already added keeps its saved route, name, place in the Library and artwork.

## Eden

Add a dedicated game folder in Eden. Polaris reads the folder list in that installation’s `qt-config.ini` and offers regular NRO homebrew, NSP and XCI files directly inside those folders. Filename stems supply the displayed titles, including their original capitalization. The installation, configured folder and file distinguish namesakes. Supported locations include a folder under your home, a specific mounted game directory and a directory selected through your Linux document portal. The host leaves nested folders, NAND entries, keys, firmware and game contents alone.

A saved game opens in fullscreen through the selected `eden` executable on the host's program search path or the official Flatpak `dev.eden_emu.eden`. Flatpak receives the selected file through normal document forwarding. An AppImage needs to be available as `eden` for the native option. Review a moved or changed file again. Polaris checks file identity and change time without reading the game. The private binding stays with the saved game on this PC.

If a game file changes, choose **Review Games** and confirm the updated file to keep using the same Library entry. Host Library games use the host installation of Eden. A Linux Space has its own launchers and game access.

## Lutris

The **Lutris** launcher shortcut opens Lutris for streaming. To add individual games, choose **Connect Lutris games** on the shortcut’s page, then review the access on the Marketplace card. **Launcher found on this PC** describes detection of the application. **Lutris games connected** means its game source has access. Choose **Review Lutris Games** to see the individual games you can add.

Lutris keeps an installed game’s name, numeric launch ID, slug and config identity in its library database. Polaris reads installed records from the default Lutris data directory for each installation. It checks the database-location setting so that a custom database cannot silently send a numeric ID to a different game. If Lutris is updating its database, close it and choose **Review Games** again. The database and runner settings stay unmodified.

The saved game opens by its complete numeric ID in native Lutris or the official Flatpak `net.lutris.Lutris`. Different games can share a title or slug. Existing games from the older YAML source keep their saved slug routes. The updated package requires a new access grant. You can explicitly link an unambiguous historical import without changing its launch command.

## Upstream Contracts

Eden’s settings code reads the game-directory array, its command-line guide documents the game and fullscreen arguments, and its Flatpak manifest pins the application and launcher. [Eden game directory settings](https://git.eden-emu.dev/eden-emu/eden/src/commit/58c1e20ee58efa3900ba616207d460886214480b/src/qt_common/config/qt_config.cpp), [Eden command-line guide](https://git.eden-emu.dev/eden-emu/eden/src/commit/58c1e20ee58efa3900ba616207d460886214480b/docs/user/CommandLine.md), [Eden Flatpak manifest](https://github.com/flathub/dev.eden_emu.eden/blob/527a53dc0f6b1c6477393dccaf84233e640a3468/dev.eden_emu.eden.yml), [Flatpak file forwarding](https://docs.flatpak.org/en/latest/flatpak-command-reference.html#flatpak-run).

The Lutris release and the source pinned by its Flatpak use the same installed-game table and numeric launch action. [Lutris game schema](https://github.com/lutris/lutris/blob/159d7a21e5f171b815328e7e85aa40cfc3125ac8/lutris/database/schema.py), [Lutris settings](https://github.com/lutris/lutris/blob/159d7a21e5f171b815328e7e85aa40cfc3125ac8/lutris/settings.py), [Lutris launch actions](https://github.com/lutris/lutris/blob/159d7a21e5f171b815328e7e85aa40cfc3125ac8/lutris/gui/application.py), [Lutris Flatpak manifest](https://github.com/flathub/net.lutris.Lutris/blob/3065c883888c67ddf4a5006e6d221311a07ef5a0/net.lutris.Lutris.yml).
