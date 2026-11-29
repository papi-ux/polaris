# Add and edit apps

The **Library** page holds every entry Polaris publishes to clients: the Desktop entry, Steam Big
Picture, and the games and launchers you add. This guide covers the page itself and every field
in the app editor. Artwork sources and fixes are on
[Library sources and artwork](https://papi-ux.com/docs/library-and-artwork/).

## The Library page

On a phone, open **View** to switch between **Grid** and **List**. Search by title, filter by source or missing artwork,
and sort by name, source, recent play or client order. Browse changes apply to your view. To change the
order on paired devices, choose **Arrange for Devices**, move the games, then choose **Save Order**.
**Cancel** restores the previous order. Saving the published list can interrupt a running session.

Open a game by its cover or title. Its page has **Launch** or **Stop Stream**, **Artwork & Details**,
**Edit** and **Play History**. **Save Backups** appears when its plugin is installed. You can also
launch directly with the play button on the card. **Back to Library** takes you to the same game
with your collection filters and selection in place. Your saved backdrop appears behind the title,
and a saved logo appears alongside it. If a game has only a poster, the page uses that as its backdrop.

In **Mission Control → Recent Games**, the cover or title opens the same game page. Use the separate
Play button to start streaming directly. **Back to Mission Control** returns to the poster you opened.
Page transitions follow your device’s reduced-motion preference.

**Jump Back In** shows running, pinned, favourite and recently played games. On a game's page,
choose **Pin to Jump Back In** to keep it there. Pins are saved in this browser for this host.

To remove a published game, open its page and choose **Edit**. At the bottom, **Delete Game**
asks you to confirm removal of the Library entry and its play history. The installed game stays on the PC.
Launcher shortcuts have a **Remove Shortcut** action in the same place.

Choose **Artwork** on a phone or **Import Artwork & Details** on a wide screen for your collection, a filtered group or selected games. The
same action on an import receipt starts with the games you just added. Choose a source once, review
the proposed changes and choose **Apply Selected**. Games with a missing or uncertain match stay
available for review. Existing fields, manually chosen images and deliberate removals are respected.

**Libretro Artwork & Metadata** uses the exact system and release name for retro games. Imported
ROM Folders games supply that information. **Wikidata & Wikimedia Commons** works with PC games
and other platforms. **ES-DE / EmulationStation** uses a gamelist and pictures you choose locally.

If you already use LaunchBox, install **LaunchBox Library** in Marketplace. In **Import Artwork
& Details**, choose that provider, open the LaunchBox folder on the host and pick the platform.
Polaris can use its local game details, front covers, backgrounds and clear logos. Review the
matching edition and the images or fields you want to save. The provider works offline.

With **SteamGridDB** installed, **Review Artwork Sets** finds the missing portrait poster, backdrop,
logo and square icon for each game in the group. Pick an edition when several match, and choose
**Apply Selected Artwork** to save your choices together. For a large collection, continue to the
next group after applying or skipping the current one. **Review Missing Posters** is the shorter route
when you only want covers. A ready artwork provider’s Marketplace card can open the Library review.

**Automatic Artwork** in **Marketplace → Art & Metadata** controls background filling on this host.
SteamGridDB 1.1.0 can fill a missing poster, backdrop, logo or square icon once you grant the
plugin access and save its API key. If a game already has three images, Polaris looks for the
fourth. Libretro Artwork & Metadata 1.1.0 can fill a missing poster for an exact ROM Folders
edition. The host can do this with the console closed. Unavailable images stay empty. You can
review uncertain matches yourself, choose a replacement, or turn the feature off.

For games with the same title, choose an edition in Artwork Studio if the provider cannot identify
the game from its saved ID. Heroic, Lutris and Steam Big Picture shortcuts keep their launcher art.
When you have already chosen a SteamGridDB match for a shortcut, Polaris can use that match to fill
its other empty image slots. Games imported from the launcher keep their own matches.

Older plugin versions keep their selected-game access. **Review Update** shows what the new
version requests. After updating, choose **Grant Access** to let it work. LaunchBox and ES-DE
use files you select during review. Wikidata and Wikimedia offer details and images you can review.

**Find Covers** looks up published games without a cover and proposes a match for each.
**Review Proposals** lists what it found, one row per game,
with the title the provider matched and how close that is to the entry's own name. Open a row to see
that game's posters and pick a different one. Untick anything that looks wrong, then **Apply** stores
only what is left ticked.

A title search is right most of the time rather than always, which is why the review exists: three
hundred imported ROMs would otherwise become three hundred guesses to undo by hand. Games Polaris ships
artwork for are never looked up, because a search for one of those finds a coincidental game rather than
nothing, and a game you used **Remove Artwork** on is left alone until you use **Find Artwork Again**.
Set up the API key on the **SteamGridDB** Marketplace card to use Find Covers. It
paces itself and waits out a provider that asks it to slow down, so a large library takes a few minutes.

When you need another artwork source, open **Marketplace** from **Import Artwork & Details**.
On a curated artwork plugin, **Install & Review Artwork** takes you back to your chosen games.
You can enter a SteamGridDB key on its card. **Apply** saves the images or fields you select.

For plugins published by your community, open **Marketplace → Plugin Repositories**. [Add or publish a plugin repository](plugin-repositories.md)

Choose **Add games** in the Library to review games from a connected source, connect a source or add a game manually.
**Connect a Source** opens the Marketplace with **Game Sources** selected. Each card describes which games
it can find and which files it can read. For example, **Launcher found on this PC** means Polaris detected
Lutris. Choose **Connect Lutris games** to grant the listed access, then **Review Lutris Games** to open
that source in the Library. Choose **Review Games** there to see the individual games and select which ones to add.
Community plugins have a separate **Grant Access** step.

To confirm several at once, tick them (or **Select All**) and choose **Import Selected**. Polaris
checks each game again as it saves it, in list order. A game that changed since you reviewed it stays
in the list with the reason, and the others still save. If the source's access changed, the rest wait
for a new **Review Games**. Each saved game offers **View in Library**, which finds that exact entry,
even when a manual game has the same name.

For Linux installation scope, supported files and launch behavior, see [Eden and Lutris Game Sources](library-eden-lutris.md) and [ROM Folders and Linux Game Shortcuts](library-rom-folders-shortcuts.md).
You can also stage several supported launcher games and import them together.
Imported Steam titles keep their app ID and use the Linux launch mode you selected.

The older launcher import form also has an **Automatically Add Matching Covers** checkbox for that import. It is off by default.
With a SteamGridDB key, Polaris then looks up only the games that import actually added and applies
the first suggested match and poster to entries with an empty cover path. Large imports continue
in batches of 500. Keep the Library page open until it finishes; **Stop** prevents further automatic
applications, although a save already in progress may finish. Search matches can need correction;
use the app editor's **Find Cover** to choose another.

Existing covers, Artwork Studio selections and **Remove artwork** choices are preserved. An entry
renamed or removed during its lookup is skipped, and other edits survive. Cover-only saves refresh
the library without ending a running game. A missing key or failed lookup leaves the imported games
available for the normal **Find Covers** review.

**Heroic** 2.0.0 can review installed Epic, GOG, Amazon and sideloaded games from native or Flatpak
Heroic on Linux. The **Heroic** 1.x card lists its narrower access to Legendary's installed Epic games.
Updating keeps the saved games and requires a fresh grant for the expanded file access. When an update
is offered, the Marketplace card says which stores it adds, from the two package declarations, and
**Review Update** shows the access change before the package details. **Review Games** shows what the
installed version finds and what it leaves out. GOG games need
both a local installation record and matching library metadata. Games with the same title or store ID
in different stores remain distinct. If both installations register the same game, new imports prefer
native Heroic. Games you already saved keep their original route and artwork when you update or disconnect.

### ROM Folders

For a collection you keep in folders, install **ROM Folders** from the Marketplace. Open its folder settings, browse a folder on the Polaris host or enter its path, then choose an emulator preset. Choose **Review Games** in the Library to see which records you can import. [ROM Folders and Linux Game Shortcuts](library-rom-folders-shortcuts.md)

For Eden on Linux, add the game folder in Eden first. In Polaris, choose **Library → Add games → Connect a Source**, open **Eden**, then choose **Connect Eden games** and **Review Eden Games**. The review lists NRO, NSP and XCI files directly inside the configured folders. Check the installation and folder number when two files have the same name. Choose **Confirm Import** for one game or **Import Selected** for several. [Eden and Lutris Game Sources](library-eden-lutris.md)

**Open Lutris**, **Open Heroic** and **Open Steam Big Picture** open the installed application on the host. On Linux, the shortcut page also links to the matching game source. For example, **Connect Lutris games** opens its Marketplace card. Once connected, choose **Review Lutris Games** to see individual games. Each saved game has its own Library entry and artwork. To enter an emulator command yourself, choose **Library → Add games → Add a Game Manually**.

Previously imported ROM games keep their saved launch commands, artwork and controller settings. The earlier folder registration and emulator installation screens are documented in the [legacy ROM folder guide](emulators.md).

**Library health** shows import coverage and the host context the library depends on. Keep
entries short and recognisable on a handheld screen, use per-app overrides only where a launcher,
tool, or game needs them, and export `.art` entries when you want favourite launches in another
front end.

## Play History

Open **Library → More → Play History** on a saved game to see how long it streamed from this PC and which paired devices played it. Timing starts when Polaris sends the first captured game frame to the paired device. A game launched with **Desktop Display** earns time for that game. Opening the Desktop tile by itself, watching as a spectator, or playing locally adds no time. Reconnecting starts a new interval. Overlapping devices count once toward the game total. The host saves progress locally every minute and when a stream ends. During a stream, **Refresh** includes the elapsed time.

**Clear Play History** resets that game’s total and device breakdown on this host. A running stream starts accumulating fresh time from the reset. Nova can read the game’s total in seconds. Device names appear only in the signed-in host console. Removing a game with **More → Delete** also clears its Play History after you confirm. Disconnecting a game source keeps the saved game and its history.

## Game Save Backups

On a Linux host with native Ludusavi installed, choose **Marketplace → Tools → Game Save Backups**. In the Library, open **More → Edit → Save Backups** for the game. You can preview the files, back them up to a folder you choose, and restore a specific version. [Game Save Backups guide](game-save-backups.md)

## The app editor

Saving writes the launcher profile immediately; there is no separate apply step.

### Client entry

| Field | What it does |
| --- | --- |
| **Application Name** | The name shown on Moonlight and Nova. |
| **Image** | The icon, picture, or box image sent to clients: PNG, JPEG or WebP. A bare file name such as `lutris.png` or `heroic.png` names an image Polaris ships. When unset, Polaris sends its default box image. **Find Cover** searches SteamGridDB through the host for the name you type and shows up to five of the games it matches that have a poster, with their titles and years. It reads past matches without one, so "Heroic" finds Heroic Games Launcher. Picking a game shows up to five of its posters, the ones Nova's Artwork Studio offers for it, and **All Matches** goes back. Picking a poster saves the full image in Polaris's covers directory and puts its path here; the entry uses it once you save. If the key is missing, choose **Set Up Artwork Key** to open SteamGridDB in the Marketplace. For a saved game, the console returns to its poster after setup. |
| **Artwork in Nova** | How Nova gets posters, backgrounds, logos and icons for a saved entry, with **Remove artwork** and **Find artwork again**. See [Artwork in Nova](#artwork-in-nova). |
| **Game Category** | A classification hint for Auto Quality, detected from Steam genres on import. |
| **Platform and runtime** | Filled in for titles imported from Heroic. Says what the title installs as and what will execute it, such as Windows through Proton-GE. Left blank when Heroic did not record it. |
| **Emulated Gamepad Type** | Which gamepad to emulate for this app, overriding the Input tab's default. |
| **MangoHud Overlay** | On Linux, choose whether the next launch of this saved game requests the host’s MangoHud performance overlay. |

Install **MangoHud** from Marketplace → Tools, grant access, then open **Choose Games**. You can also open **MangoHud Overlay** in a saved game’s Library editor. Installing the plugin alone leaves every game’s overlay off. Changing a selection takes effect on the next launch. Turning plugin access off pauses its selections. Uninstalling clears them.

Open **Runtime Requirements** to check whether Polaris can find the host’s MangoHud command. Vulkan uses the MangoHud layer. Flatpak games need a compatible runtime extension, and some OpenGL games need the upstream wrapper. A game started by an already running launcher may need that launcher’s per-game MangoHud option. Steam Big Picture and Desktop entries are excluded. An existing per-game `MANGOHUD` setting takes precedence and remains editable under **Environment Variables**. [MangoHud setup and supported graphics APIs](https://github.com/flightlessmango/MangoHud#normal-usage)

### Artwork in Nova

An entry's image is its poster in Nova. A new image, including a second cover picked into the
same file, replaces the poster the next time Nova loads the library, and clearing the image lets
the next source show.

Artwork picked in Nova comes before the entry's image. A cover you pick with **Find Cover** takes the
poster back: saving the entry then drops the poster picked in Nova and keeps its background, logo and
icon. Any other image leaves Nova's pick alone, whether you typed the path yourself or a library
rescan refreshed the cover an import downloaded.

On a saved game’s **Artwork & Details** page, choose **Artwork Source** at the top. Select SteamGridDB
and use **Find Artwork Set** to search once for the game.
Pick the edition to see its available portrait poster, backdrop, logo and square icon together. You can
choose an alternative or untick a role before **Apply Selected Artwork**. The review fills missing roles
and keeps existing images and deliberate removals. To replace a saved image, open its individual role.
Connected metadata sources can also supply the game’s developer, release information and other details.

Polaris and Nova Artwork Studio save image selections on the paired host. An open Polaris game page
checks for newer saved art when you return to the tab and every 30 seconds while it is visible.
Nova’s **Reset** clears the game’s Artwork Studio overrides across all four roles. **Reset to Automatic**
in the Polaris role editor resets only that role. Logo size and placement are personal to each Nova device.

Opening a game in Nova or Mission Control reads the saved artwork and eligible images from connected local packages. A title match can fill an empty role for a game. Desktop and other bundled utilities keep their own art unless you explicitly choose an image for that entry. Opening the Library or displaying a missing background does not start a Steam or SteamGridDB search.

To bring in artwork and descriptive fields, install a source from **Marketplace → Art & Metadata** and review its access. Choose **Import Artwork & Details** in the Library to review several games. For one game, open its cover and choose **Artwork & Details**. The source chooser shows what each connected provider can supply. Below the source chooser, tap **Poster**, **Backdrop**, **Logo** or **Icon** to see the saved image credit and edit that role. When a connected provider fills a missing role while this game is open, the new image appears with its provider name.

- **ES-DE / EmulationStation** reads the gamelist.xml you choose. For pictures, also select that system’s media folder. Match an entry by its title and ROM filename. Its description, developer, publisher, genres and other available fields can be previewed separately from its images. The browser reads selected files locally.
- **Libretro Artwork & Metadata** looks up the exact release in the system you choose. A game imported from ROM Folders can prefill its system and edition. For another saved game, select the system and enter the release name, including its region or revision. **Look Up Edition** shows available game details and their original database. Choose a field to compare it with your saved value. Choose **Preview Box Art** to see this edition’s original scan and its source. **Apply as Poster** saves that preview to this game. Box availability varies by edition. [Libretro Database](https://github.com/libretro/libretro-database) · [Libretro Thumbnails](https://github.com/libretro-thumbnails/libretro-thumbnails)
- **Wikidata & Wikimedia Commons** needs no key. **Search Wikidata** sends the title you enter. Choose the game by its description and item ID, then preview an available field or licensed image. The preview shows the source, author and license for an image. A game can have useful details without an eligible image.

**Apply to This Game** saves just the displayed choice. A saved field changes only when you choose that field. Images already chosen for a role are protected. Revoking a source stops new imports and keeps the values, images and credits you already saved.

**Remove artwork** deletes every picture Polaris downloaded for a saved entry, and any you picked
in Nova, and stops Polaris looking up new ones. The entry's own image stays, and Nova shows it the
next time its library loads. **Find artwork again** turns the lookup back on; it does not bring the
deleted pictures back. Picking artwork in Nova still works after a removal.

### Completion estimates

Nova can show how long a game takes to finish. Polaris serves only estimates already saved on this
host; a game without a saved estimate shows none. The app editor's **Information** section says so
for the entry you are editing. The older `beat_times_lookup` setting is still accepted in
configuration files and changes nothing.

### Command path

| Field | What it does |
| --- | --- |
| **Command** | The main application to start. Leave it blank to publish an entry that starts nothing, such as the Desktop. |
| **Working Directory** | Passed to the process; some applications look for their configuration there. Defaults to the parent directory of the command. |
| **Output** | A file that receives the command's output. Ignored when unset. |
| **Detached Commands** | Commands run in the background alongside the app. |

### Launch as

Which display this app gets. **Host default** follows **Where games run** under Settings, Audio/Video, and Nova can still pick another mode for one launch. Any other choice is fixed for this app on every client, Moonlight included.

| Launch as | What the app gets |
|---|---|
| Host default | The host's mode. Nova can choose another per launch; Moonlight gets the host's. |
| Private Stream, Private Stream (GPU-native), Gamescope Stream | A private session of its own, whatever the host's mode. |
| Host Virtual Display | A screen sized to the client, on a Private Stream host too. |
| Desktop Takeover | The live Hyprland desktop on a screen sized to the client, with the host monitors off. |
| Mirror Desktop | The desktop you see on the host. Nova can still give it a screen of its own with Host Virtual Display or Desktop Takeover, and a host whose mode is Desktop Takeover does that for everyone. The built-in Desktop entry uses it. Polaris treats such an entry as the desktop, not a game, so it keeps its own image and gets no artwork lookup or completion time. |

A mode this host cannot run is greyed out with the reason, like the cards under Where games run. An app already set to a mode the host can no longer run is refused at launch with `app_launch_mode_unavailable` and the reason, and Nova offers nothing else for it. Headless Dongle is not offered: it rearranges the host's displays, so only the host can use it. Browser Stream shows only private sessions, so it runs an app set to one of the Private Stream modes on any host and turns away one set to Host Virtual Display, Desktop Takeover or Mirror Desktop.

Older apps.json files: **Mirror the host desktop** became Mirror Desktop. **Always create Virtual Display** became Host Virtual Display on an entry you added, and Host default on a game imported from Steam, Lutris, Heroic or a ROM folder, which had the flag without anyone setting it. An entry with a Steam app id counts as imported, because an earlier apps.json migration marked every such entry as a Steam game. Polaris still writes the old `desktop-mirror` and `virtual-display` keys next to `launch-as`, with `launch-as-basis`, so an older Polaris reads the file as before and an edit made there is not lost.

### Prep and state commands

| Field | What it does |
| --- | --- |
| **Command Preparations** | Commands run before the app starts and undone after the session ends. If any preparation fails, the launch is aborted. |
| **Resume/Pause Commands** | The do command runs when the first client connects to an idle app; the undo command runs when the last client disconnects. Clean up in undo what do sets up. |
| **Global prep and state commands** | Per-app switches that include or exclude the host-wide commands from the General tab for this app. |
| **Allow client prepare commands** | Whether the commands a paired device carries may run when this app starts. |

### Runtime behavior

| Field | What it does |
| --- | --- |
| **Exit Timeout** | Seconds to wait for every app process to exit gracefully when quitting; five by default. Zero or below terminates immediately. In a private-compositor session the wait is at least two seconds and at most thirty, so an emulator can finish writing its save. |
| **Resolution Scale Factor** | Scales the client-requested resolution: 2000x1000 at 120 percent becomes 2400x1200. Only a value other than 100 percent overrides the client's own factor; the stream mode itself is not affected. |
| **Continue streaming until all app processes exit** | Keeps streaming until every process the app started has ended, instead of stopping when the first one does. |
| **Continue streaming if the application exits quickly** | Detects launcher-type apps that close right after starting something else and treats them as detached. |
| **Terminate on Pause** | Ends the app when the last client disconnects instead of keeping it paused for the resume window. |
| **Steam after End Session** | Linux, Host Virtual Display and Mirror Desktop only. **Use host default** follows **Keep Desktop Steam Running After End Session** on the General tab; **Keep desktop Steam running** closes only the game this stream launched; **Close Steam started for this stream** closes the Steam the stream started as well. Private streams clean up as before, and custom undo scripts still run ([Desktop Steam and End Session](steam-lifecycle.md)). |
| **Close desktop Steam for private launches** | When desktop Steam is running as a private stream starts, quits it and waits for it to exit instead of refusing the launch. Unsaved state in that Steam session is lost. Each device's **Close Steam on the host to start games** switch, off by default, does the same for every app that device launches ([Editing a device](devices.md#editing-a-device)). |
| **Per Client App Identity** | Gives the app a separate identity per client, so one app can carry different virtual display configurations for different devices. |
| **Use App Identity** | Creates virtual displays under the app's own identity instead of the client's, so each app gets its own display configuration. |
| **Leave Game Mode before launch** | Not in the editor: set `"leave-game-mode-before-launch": true` on the app in `apps.json`. On a Steam Deck in Game Mode, the app's private launch switches to Desktop Mode first and back afterwards. Off unless set; not yet checked on a Deck ([SteamOS](steamos.md#leave-game-mode-before-launch)). |
| **Enforce Virtual Display Primary** | Makes the virtual display primary when the app starts. Kept on by default; known broken on Windows 11 24H2. |

### Environment variables

Every command the app runs receives a set of environment variables describing the session:
client, resolution, frame rate, and the like. The editor lists them under the Reference section.
Variables starting with `SUNSHINE_` are kept for compatibility with tools written for that host;
their `POLARIS_` twins are the current names. `SUNSHINE_CLIENT_FPS` carries a fractional value for
fractional refresh rates; if a script cannot read a floating-point number there, enable **ENVVAR
compatibility mode** on the Advanced tab. `POLARIS_CLIENT_FPS` is always fractional.
