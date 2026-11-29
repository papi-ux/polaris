// These suites fulfill every host API request and need only this checkout's frontend.
// Keep the live and mocked lanes complementary so a case cannot silently move hosts.
export const mockedFrontendSpecs = [
  '**/live-tuning.spec.js',
  '**/manual-pairing.spec.js',
  '**/update-channel.spec.js',
  '**/welcome-layout.spec.js',
  '**/polaris-settings-ux.spec.js',
  '**/polaris-ui-followup.spec.js',
  '**/polaris-look-feel.spec.js',
  '**/recording-policy.spec.js',
  // Doctor & Support before a stream: its cases need their own stats stream per case (connected,
  // dropped, live), which the look-and-feel fixture's fixed idle EventSource cannot express.
  '**/doctor-idle-host-findings.spec.js',
  // Mission Control's stage states, preview opt-in and phone/tablet matrix (issue #408).
  '**/mission-control.spec.js',
  '**/epic-setup-checklist.spec.js',
  // The Marketplace page: heading, mascot, curated titles and widths, with every change refused.
  '**/marketplace-experience.spec.js',
  // Library batch import, Jump Back In pins, the Settings leave guard and the SteamGridDB key round trip.
  '**/player-ux.spec.js',
  // Game Save Backups in a saved game's editor: preview, back up, restore, with every mutation recorded.
  '**/game-save-backups.spec.js',
  // The Library collection: 25/150/600 synthetic games, Arrange for Devices, namesakes and a 15-game import.
  '**/library-collection.spec.js',
  // The art-led game page and cover cards with synthetic, fictional artwork at phone and desktop widths.
  '**/library-game-stage.spec.js',
  // Jump Back In as a cover shelf: one and several returning games, keyboard, Stop, motion and 200% text.
  '**/library-jump-back-in.spec.js',
  // The Library's first screen (approved phone sketch) and removing a game from its editor.
  '**/library-first-screen.spec.js',
  // Mission Control posters open the same saved game's page; one shared page entrance across screens.
  '**/mission-navigation.spec.js',
  // The first-run Marketplace: a clean host's suggestion, Connect, review and return, with Browse All and Skip.
  '**/first-run-marketplace.spec.js',
  // The Library's Sources view: found launchers, ROM Folders and shortcuts, installed states, Find, and Back.
  '**/library-sources.spec.js',
  // Missing posters as title cards on the Library, Jump Back In, the game page and Mission Control.
  '**/poster-title-cards.spec.js',
]
