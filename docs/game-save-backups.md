# Game Save Backups

**Game Save Backups** is an optional Marketplace tool for Linux hosts. For one saved game at a time, it uses the [Ludusavi](https://github.com/mtkennerly/ludusavi) installed on the host. Ludusavi previews the game's save files, backs them up to a folder you choose, and restores a backup you confirm. A game plays the same with or without the tool.

## Before you start

- **Install Ludusavi yourself.** Polaris never installs or updates it. Polaris uses the native `ludusavi` command on the host's `PATH`, for example from your distribution or the release archive. A Flatpak-only installation is detected and reported, but not used.
- **Install Game Save Backups** in the **Marketplace** under **Tools**, and grant its access.

## Back up a game

1. In **Library**, open the game's editor with **More → Edit**, then open **Save Backups**.
2. **Get Ludusavi's list of where games keep their saves.** Choose one:
   - **Use My Ludusavi's Data** copies the list your Ludusavi already downloaded.
   - **Download Save Locations** asks Ludusavi to download the list now.

   Polaris never updates the list on its own.
3. **Choose a folder** in your home folder or on a mounted drive, and how many backups to keep per game. When a game has more than that, the oldest is removed at its next backup.
4. **Choose the game's Ludusavi title.** Polaris searches by Steam, GOG or Lutris ID, then by name. Pick the matching title. Your saved game's own name never changes.
5. **Choose Preview Backup.** It lists every file and how each compares to your last backup. Choose **Back Up Now** to make the backup, or **Cancel** to change nothing. When nothing has changed, no new backup is made.

## Restore a backup

Choose **Show Backups**, pick a backup, and choose **Preview Restore**. The preview shows which files the backup would replace or add. To restore, tick the confirmation and choose **Restore This Backup**.

A restore replaces only the files in that backup. Other files in the game's save folder stay as they are. To keep your current saves too, back them up first.

## Things to know

- **Close the game first.** Backing up or restoring is refused while that game is the one being streamed.
- **One operation at a time.** Only one backup or restore runs at once.
- **Changing the folder** leaves earlier backups where they are. Polaris lists backups from the current folder only.
- **Revoking access or disabling the tool** stops every operation. Uninstalling it forgets the folder and titles. Your backup files stay on disk either way.
- **What Polaris tells Ludusavi.** Polaris runs Ludusavi with its own private settings in `~/.config/polaris/game-save-backups/ludusavi`. Those settings turn off cloud sync and update checks, and include only the selected game's store. Every run names exactly one game.
