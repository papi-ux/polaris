<template>
  <GameArtworkManager v-if="mediaApp" :key="mediaApp.uuid" :app="mediaApp" :initial-role="mediaInitialRole" :preferred-source="artworkSource"
    :back-label="gameUuid ? 'Back to Game' : undefined" @back="closeMedia" @saved="mediaSaved" />
  <GamePlayHistory v-else-if="historyApp" :key="historyApp.uuid" :app="historyApp" :back-label="gameUuid ? 'Back to Game' : undefined" @back="closeHistory" />
  <section v-else-if="props.emulatorManagement" class="page-shell operator-console" data-library-sources aria-labelledby="library-sources-heading">
    <button type="button" class="focus-ring library-tool min-h-11 self-start" data-sources-back @click="leaveSources()">Back to Add Games</button>
    <h1 id="library-sources-heading" ref="sourcesHeading" tabindex="-1" class="page-title w-fit" data-library-sources-heading>Library Sources</h1>
    <LibraryEmulatorRuntimes />
    <section class="section-card space-y-3" aria-labelledby="library-connected-heading">
      <h2 id="library-connected-heading" class="section-title">Game Sources</h2>
      <p class="text-sm text-support">Review games from your connected sources. On Linux, connect ROM Folders in the Marketplace to choose a folder on the host.</p>
      <div class="flex flex-wrap gap-2">
        <Button type="button" size="sm" variant="outline" class="min-h-11" data-sources-review @click="leaveSources(true)">Review Games</Button>
        <RouterLink :to="addSourceRoute" class="focus-ring library-tool inline-flex min-h-11 items-center" data-sources-connect>Connect a Source</RouterLink>
      </div>
    </section>
  </section>
  <!-- The Library stays mounted under the artwork review, so an import review's results, the selection and
       the scroll position are still there when the player comes back. -->
  <div v-else v-show="!bulkOpen && !gameApp" class="page-shell operator-console library-view" @pointerdown="dismissLibraryMore" @keydown.esc="closeLibraryMore($event, true)">
    <RouterLink v-if="['manual','review','desktop'].includes(setupIntent)" data-setup-return class="focus-ring inline-flex min-h-11 items-center self-start text-ice underline" to="/setup">{{ $t('guided.return_setup') }}</RouterLink>
    <RouterLink v-else-if="libraryImport === 'review'" data-marketplace-return class="focus-ring inline-flex min-h-11 items-center self-start text-ice underline" :to="addSourceRoute">Back to Marketplace</RouterLink>
    <p v-if="setupIntent === 'desktop' && setupAppsRead && !selectedSetupDesktop" role="status" class="text-support">{{ $t('guided.desktop_unavailable') }}</p>
    <!-- The Library leads with its games: one Add games action beside the title, then Jump Back In and the collection.
         Bulk artwork, Arrange for Devices and Select live with the games they act on. -->
    <section v-if="!showEditForm" class="page-header library-page-header">
      <div class="library-head-row">
        <h1 class="page-title library-title">{{ $t('navbar.library') }}</h1>
        <LibraryViewTabs v-if="isPhone" compact :current="libraryTab" @select="selectView" />
        <!-- The guide sits beside the title, as on Mission Control, instead of taking its own row. -->
        <a v-if="!inNova" href="https://papi-ux.com/docs/apps/" target="_blank" rel="noopener" class="focus-ring inline-flex h-11 w-11 shrink-0 items-center justify-center rounded-lg text-storm hover:text-ice"
          aria-label="Library and App Editor Guide" title="Library and App Editor Guide" data-tab-docs-link>
          <svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="1.75" stroke-linecap="round" aria-hidden="true"><circle cx="12" cy="12" r="9.25" /><path d="M9.6 9.3a2.5 2.5 0 0 1 4.8.9c0 1.7-2.4 2.2-2.4 3.8" /><path d="M12 17h.01" /></svg>
        </a>
        <Button ref="addToggle" variant="primary" class="library-add-toggle" data-library-add :aria-expanded="addOpen ? 'true' : 'false'" aria-controls="library-add-panel" @click="toggleAdd">
          <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v16m8-8H4"/></svg>
          Add games
        </Button>
      </div>
      <p v-if="!quickLaunchRailApps.length" class="page-subtitle">Choose the games and apps that appear on your paired devices.</p>
    </section>

    <section v-if="showEditForm" class="page-header">
      <div class="page-heading">
        <div class="section-title-row">
          <h1 class="page-title">{{ editForm?.name || 'Untitled App' }}</h1>
        </div>
        <p class="page-subtitle">Edit the launcher profile that Polaris publishes to clients.</p>
      </div>
      <div class="page-actions">
        <div class="page-actions-secondary">
          <Button variant="outline" @click="showEditForm = false">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18 18 6M6 6l12 12"/></svg>
            {{ $t('_common.cancel') }}
          </Button>
          <Button variant="outline" :disabled="!canExportEdit" @click="exportLauncherFile(editForm)">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 16v1a3 3 0 0 0 3 3h10a3 3 0 0 0 3-3v-1m-4-8-4-4m0 0L8 8m4-4v12"/></svg>
            {{ $t('apps.export_launcher_file') }}
          </Button>
        </div>
        <div class="page-actions-primary">
          <Button variant="primary" :disabled="actionDisabled || !canSaveEdit" @click="save">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M8 7H5a2 2 0 0 0-2 2v9a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2V9a2 2 0 0 0-2-2h-3m-1 4-3 3m0 0-3-3m3 3V4"/></svg>
            {{ $t('_common.save') }}
          </Button>
        </div>
      </div>
    </section>
    <LibraryViewTabs v-if="!showEditForm && !isPhone" :current="libraryTab" @select="selectView" />

    <!-- Games stays mounted while Sources shows, so its search, filters, selection and scroll are kept. -->
    <div v-if="!showEditForm" v-show="libraryTab === 'games'" id="library-games-panel" class="space-y-4" role="tabpanel" aria-labelledby="library-tab-games" @focusin="noteGamesFocus">
    <!-- Add games: review what a connected source offers, connect another source, or add one game by hand.
         A fresh Library opens with it; a returning one keeps it folded behind the button. -->
    <section v-if="!showEditForm && addOpen" id="library-add-panel" class="section-card library-add-panel" data-library-add-panel aria-labelledby="library-add-heading">
      <h2 id="library-add-heading" class="section-title">Add Games</h2>
      <ul class="library-add-choices">
        <li>
          <button type="button" class="focus-ring library-add-choice" data-library-add-review @click="openSourceReview">
            <span class="library-add-choice-title">Review Games</span>
            <span class="library-add-choice-text">{{ reviewChoiceText }}</span>
          </button>
        </li>
        <li>
          <button type="button" class="focus-ring library-add-choice" data-add-source @click="openSources($event, { focusHeading: true })">
            <span class="library-add-choice-title">Connect a Source</span>
            <span class="library-add-choice-text">Steam, Heroic, Lutris, ROM folders and more.</span>
          </button>
        </li>
        <li>
          <button type="button" class="focus-ring library-add-choice" data-library-add-one :disabled="actionDisabled" @click="newApp">
            <span class="library-add-choice-title">Add a Game Manually</span>
            <span class="library-add-choice-text">Any game or app with a launch command.</span>
          </button>
        </li>
        <li>
          <RouterLink class="focus-ring library-add-choice no-underline" data-library-open-sources :to="emulatorManagementRoute">
            <span class="library-add-choice-title">Library Sources</span>
            <span class="library-add-choice-text">Manage emulators and review games from connected sources.</span>
          </RouterLink>
        </li>
      </ul>
    </section>

    <div v-if="!showEditForm && showImport" class="library-review-bar">
      <button type="button" class="focus-ring library-tool" data-library-review-close @click="closeSourceReview">Close Review</button>
    </div>
    <LibrarySourceReview v-if="!showEditForm && showImport" ref="sourceReview" :review-source="reviewingSource ? (setupSource || '') : null" @changed="loadApps" @batch="openBatchReview" @view="viewInLibrary" @imported="onSourceImported" @artwork="openBulk('last')" />

    <section v-if="!showEditForm && showImport && (batchReview || hasImportSources || romSources.length || romPresets.length)" class="section-card library-import-console">
      <div class="flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
        <div>
          <div class="section-kicker">Import Console</div>
          <div class="section-title-row">
            <h2 class="section-title">Import Games</h2>
          </div>
        </div>
        <div class="page-actions-secondary">
          <Button variant="outline" @click="showImport = false">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18 18 6M6 6l12 12"/></svg>
            Hide Import
          </Button>
          <Button variant="outline" :disabled="gameScanning" @click="scanGames">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M21 21l-6-6m2-5a7 7 0 1 1-14 0 7 7 0 0 1 14 0z"/></svg>
            {{ gameScanning ? 'Scanning...' : 'Rescan Sources' }}
          </Button>
        </div>
      </div>

      <section v-if="romPresets.length || romSources.length" class="surface-subtle mt-5 p-4" data-rom-folders>
        <div class="flex flex-col gap-3 sm:flex-row sm:items-start sm:justify-between">
          <div class="min-w-0">
            <div class="section-kicker">ROM Folders</div>
            <div class="text-sm font-semibold text-silver">Emulator Games</div>
            <p class="mt-1 text-sm text-support">Point Polaris at a folder of games and pick the emulator that loads them. Every file it can load becomes an entry named from its filename; covers come from SteamGridDB when a key is set in Settings.</p>
          </div>
          <Button variant="outline" size="sm" data-rom-folder-add @click="showRomSourceForm ? closeRomSourceForm() : openRomSourceForm()">
            {{ showRomSourceForm ? 'Cancel' : 'Add Folder' }}
          </Button>
        </div>

        <form v-if="showRomSourceForm" class="mt-4 grid gap-3 sm:grid-cols-2" data-rom-folder-form @submit.prevent="submitRomSource">
          <div class="app-editor-field">
            <label for="romFolderPath" class="settings-field-label">Folder</label>
            <input id="romFolderPath" type="text" class="app-editor-input" v-model="romSourceForm.path" placeholder="~/Games/switch" autocomplete="off" />
          </div>
          <div class="app-editor-field">
            <label for="romFolderEmulator" class="settings-field-label">Emulator</label>
            <select id="romFolderEmulator" class="app-editor-input" v-model="romSourceForm.emulator">
              <option v-for="preset in romPresets" :key="preset.id" :value="preset.id">{{ preset.label }} ({{ preset.platform }})</option>
              <option :value="CUSTOM_EMULATOR">Custom Command</option>
            </select>
            <div v-if="selectedRomPresetInstall" class="mt-2 flex flex-wrap items-center gap-2" data-rom-preset-install>
              <span class="text-xs" :class="selectedRomPresetInstall === 'installing' ? 'text-storm' : 'text-warning-bright'">
                {{ selectedRomPresetInstall === 'installing' ? `${selectedRomPreset.install_job.message} ${$t('apps.flathub_install_wait')}` : $t('apps.flathub_not_installed', { name: selectedRomPreset.label }) }}
              </span>
              <Button v-if="selectedRomPresetInstall === 'offer'" type="button" variant="outline" size="sm" :disabled="!!romInstallRequests[selectedRomPreset.id]" :loading="!!romInstallRequests[selectedRomPreset.id]" data-rom-preset-install-button @click="installRomEmulator(selectedRomPreset)">{{ $t('apps.flathub_install') }}</Button>
            </div>
            <div v-if="romInstallFailure(selectedRomPreset || {})" class="mt-1 text-xs text-warning-bright" data-rom-preset-install-failed>{{ romInstallFailure(selectedRomPreset || {}) }}</div>
            <div v-for="check in selectedRomPreset?.prerequisites || []" :key="check.id" class="mt-1 text-xs" :class="check.severity === 'warning' ? 'text-warning-bright' : 'text-storm'" data-rom-preset-check>
              {{ check.message }} <span class="font-mono">{{ check.action }}</span>
            </div>
          </div>
          <template v-if="romSourceIsCustom">
            <div class="app-editor-field">
              <label for="romFolderCommand" class="settings-field-label">Command</label>
              <input id="romFolderCommand" type="text" class="app-editor-input app-editor-input-mono" v-model="romSourceForm.command" placeholder="retroarch -f -L ~/.config/retroarch/cores/snes9x_libretro.so {rom}" autocomplete="off" />
              <div class="mt-1 text-xs text-storm">{rom} is replaced with the game file, quoted.</div>
            </div>
            <div class="app-editor-field">
              <label for="romFolderExtensions" class="settings-field-label">File Extensions</label>
              <input id="romFolderExtensions" type="text" class="app-editor-input" v-model="romSourceForm.extensions" placeholder="sfc, smc, zip" autocomplete="off" />
            </div>
          </template>
          <div v-else class="app-editor-field">
            <label for="romFolderLauncher" class="settings-field-label">Emulator File (Optional)</label>
            <input id="romFolderLauncher" type="text" class="app-editor-input app-editor-input-mono" v-model="romSourceForm.launcher" placeholder="~/Apps/Eden.AppImage" autocomplete="off" />
            <div class="mt-1 text-xs text-storm">Leave blank to use the binary on PATH or the Flatpak.</div>
          </div>
          <div v-if="romSourceError" class="text-xs text-warning-bright sm:col-span-2" data-rom-folder-error>{{ romSourceError }}</div>
          <div class="flex flex-wrap gap-2 sm:col-span-2">
            <Button type="button" variant="primary" size="sm" :disabled="romSourceSaving" :loading="romSourceSaving" data-rom-folder-save @click="submitRomSource">Add Folder</Button>
          </div>
        </form>

        <div v-if="romSourceCards.length" class="mt-4 grid gap-2">
          <article v-for="source in romSourceCards" :key="source.id" class="library-import-review-row" data-rom-folder>
            <div class="min-w-0">
              <div class="flex flex-wrap items-center gap-2">
                <span class="min-w-0 max-w-full break-words text-sm font-semibold text-silver">{{ romSourceInstallLabel(source) }}</span>
                <span class="control-chip">{{ romSourceCountLabel(source) }}</span>
              </div>
              <div class="mt-1 break-all font-mono text-xs text-storm">{{ source.path }}</div>
              <div v-if="source.warning" class="mt-1 text-xs text-warning-bright">{{ source.warning }}</div>
              <div v-for="check in source.prerequisites || []" :key="check.id" class="mt-1 text-xs" :class="check.severity === 'warning' ? 'text-warning-bright' : 'text-storm'" data-rom-folder-check>
                {{ check.message }} <span class="font-mono break-all">{{ check.action }}</span>
              </div>
              <div v-if="romEmulatorInstallState(source) === 'installing'" class="mt-1 text-xs text-storm" data-rom-folder-installing>{{ source.install_job.message }} {{ $t('apps.flathub_install_wait') }}</div>
              <div v-else-if="romInstallFailure(source)" class="mt-1 text-xs text-warning-bright" data-rom-folder-install-failed>{{ romInstallFailure(source) }}</div>
            </div>
            <div class="flex shrink-0 flex-wrap items-start justify-end gap-2">
              <Button
                v-if="romEmulatorInstallState(source)"
                variant="outline"
                size="sm"
                :disabled="romEmulatorInstallState(source) === 'installing' || !!romInstallRequests[source.emulator]"
                :loading="romEmulatorInstallState(source) === 'installing' || !!romInstallRequests[source.emulator]"
                data-rom-folder-install
                @click="installRomEmulator(source)"
              >{{ romEmulatorInstallState(source) === 'installing' ? $t('apps.flathub_installing') : $t('apps.flathub_install') }}</Button>
              <Button variant="ghost" size="sm" :disabled="romSourceSaving" data-rom-folder-remove @click="removeRomSource(source)">Remove</Button>
            </div>
          </article>
        </div>
        <div v-else-if="!showRomSourceForm" class="mt-3 text-xs text-storm">No ROM folders yet.</div>

        <article v-if="romSourceCards.length" class="surface-subtle mt-4 p-4" data-rom-readiness>
          <div class="section-title-row">
            <div class="text-sm font-semibold text-silver">Emulator Readiness · {{ romSourceReadyCount }}/{{ romSourceCards.length }} Ready</div>
          </div>
          <!-- A launcher path or a warning can be one long token: the single bounded column, the
               shrinkable row and spans keep it inside the card, and a status that cannot fit
               beside its label moves to its own line, still at the right. -->
          <div class="mt-3 grid grid-cols-1 gap-2">
            <div v-for="source in romSourceCards" :key="source.id" class="flex min-w-0 flex-wrap items-start justify-between gap-x-3 gap-y-1 rounded-xl border border-storm/15 bg-void/40 px-3 py-2">
              <span class="min-w-0 max-w-full grow basis-40 break-words text-sm text-silver">{{ romSourceInstallLabel(source) }}</span>
              <span class="ml-auto min-w-0 max-w-full break-words text-right text-xs" :class="romSourceReady(source) ? 'text-success' : 'text-warning-bright'">{{ romSourceStatus(source) }}</span>
            </div>
          </div>
        </article>
      </section>

      <div v-if="hasImportSources" class="library-import-overview">
        <div class="library-import-metric">
          <span>New</span>
          <strong>{{ availableImportCount }}</strong>
        </div>
        <div class="library-import-metric">
          <span>Staged</span>
          <strong>{{ selectedImportCount }}</strong>
        </div>
        <div class="library-import-metric">
          <span>Imported</span>
          <strong>{{ importedImportCount }}</strong>
        </div>
      </div>

      <section v-if="hasImportSources" class="library-import-staged-summary">
        <div class="min-w-0" role="status" aria-live="polite" aria-atomic="true">
          <div class="section-kicker">Staged Import</div>
          <div class="library-import-staged-title">{{ stagedImportSummaryTitle }}</div>
          <div class="library-import-staged-copy">{{ stagedImportSummaryCopy }}</div>
          <label class="mt-3 flex items-start gap-2 text-sm text-silver" data-import-auto-covers>
            <input v-model="importWithCovers" type="checkbox" class="mt-1" :disabled="gameImporting || coverSweep.starting.value || coverSweep.automatic.value" />
            <span>Automatically Add Matching Covers
              <span class="block text-xs text-storm">Only newly imported games without covers. Keep this page open while covers are added. Requires a SteamGridDB key.</span>
            </span>
          </label>
          <div v-if="stagedImportSources.length" class="library-import-staged-sources">
            <span v-for="source in stagedImportSources" :key="source.key" class="meta-pill">
              {{ source.label }} {{ source.selected }}
            </span>
          </div>
        </div>
        <div class="library-import-staged-actions">
          <Button variant="outline" :disabled="allImportGames.length === 0" data-import-review-open @click="showImportReview = !showImportReview">
            {{ showImportReview ? 'Hide Review' : 'Review Staged' }}
          </Button>
          <Button variant="outline" :disabled="selectedImportCount === 0" data-import-stage-clear-all @click="clearAllImportStaging">
            Clear All
          </Button>
          <Button variant="primary" :disabled="gameImporting || coverSweep.starting.value || coverSweep.automatic.value || selectedImportCount === 0" :loading="gameImporting" @click="doImport">
            {{ importSelectedButtonLabel }}
          </Button>
        </div>
      </section>


      <section v-if="hasImportSources && showImportReview" class="library-import-review-drawer">
        <div class="flex flex-col gap-3 sm:flex-row sm:items-start sm:justify-between">
          <div>
            <div class="section-kicker">Review Queue</div>
            <h3 class="text-base font-semibold text-silver">Confirm Staged and Already Imported Games</h3>
            <p class="mt-1 text-sm text-support">Remove individual staged entries before importing, or use already-imported rows as a sanity check.</p>
          </div>
          <span class="meta-pill">{{ reviewImportGames.length }} discovered</span>
        </div>
        <div class="library-import-review-list">
          <article v-for="game in reviewImportGames" :key="importGameKey(game)" class="library-import-review-row">
            <div class="min-w-0">
              <div class="flex flex-wrap items-center gap-2">
                <span class="truncate text-sm font-semibold text-silver">{{ game.name }}</span>
                <span class="control-chip">{{ importSourceChip(game) }}</span>
                <span class="control-chip">{{ importGameStateLabel(game) }}</span>
              </div>
              <div class="mt-1 text-xs text-storm">{{ importGameStateCopy(game) }}</div>
            </div>
            <Button
              v-if="game.selected && !game.already_imported"
              variant="ghost"
              size="sm"
              :data-import-stage-remove="importGameKey(game)"
              @click="unstageImportGame(game)"
            >
              Remove
            </Button>
          </article>
        </div>
      </section>

      <div v-if="gameScanError" class="library-import-alert">
        <div class="min-w-0">
          <div class="text-sm font-semibold text-warning-bright">Import Needs Attention</div>
          <div class="mt-1 text-xs text-storm">{{ gameScanError }}</div>
        </div>
        <Button variant="outline" size="sm" :disabled="gameScanning" @click="scanGames">Retry Scan</Button>
      </div>

      <p v-for="warning in epicWarnings" :key="warning" class="mt-3 text-xs text-warning-bright" role="status">{{ warning }}</p>
      <EpicSetupChecklist v-if="platform === 'linux' && epicGames.length" :games="epicGames" :scanning="gameScanning" :switching="gameSwitching" :scan-error="gameScanError" :scan="scanGames" />

      <div v-if="!hasImportSources && !gameScanning" class="mt-5 rounded-lg border border-storm/20 bg-deep/35 px-5 py-10 text-center">
        <div class="mx-auto flex h-12 w-12 items-center justify-center rounded-lg border border-storm/20 bg-void/60 text-storm">
          <svg class="h-6 w-6" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M21 21l-6-6m2-5a7 7 0 1 1-14 0 7 7 0 0 1 14 0z"/></svg>
        </div>
        <div class="mt-4 flex items-center justify-center gap-2">
          <h3 class="text-lg font-semibold text-silver">Review Installed Games</h3>
        </div>
        <p class="mt-2 text-sm text-support">Connect a game source in the Marketplace or add a game manually.</p>
        <div class="mt-5">
          <Button variant="primary" :disabled="gameScanning" @click="scanGames">
            <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M21 21l-6-6m2-5a7 7 0 1 1-14 0 7 7 0 0 1 14 0z"/></svg>
            Scan for Games
          </Button>
        </div>
      </div>

      <div v-else-if="gameScanning" class="mt-5 rounded-lg border border-storm/20 bg-deep/35 px-5 py-10 text-center" role="status" aria-live="polite">
        <svg class="mx-auto h-7 w-7 animate-spin text-ice" fill="none" viewBox="0 0 24 24"><circle class="opacity-25" cx="12" cy="12" r="10" stroke="currentColor" stroke-width="4" /><path class="opacity-75" fill="currentColor" d="M4 12a8 8 0 0 1 8-8V0C5.373 0 0 5.373 0 12h4Zm2 5.291A7.962 7.962 0 0 1 4 12H0c0 3.042 1.135 5.824 3 7.938l3-2.647Z" /></svg>
        <h3 class="mt-4 text-lg font-semibold text-silver">Scanning installed libraries</h3>
        <p class="mt-2 text-sm text-support">Checking the installed sources you granted access to for new and already-imported entries.</p>
      </div>

      <div v-else class="library-import-workspace">
        <div class="library-import-source-list">
          <button
            v-for="source in importSources"
            :key="source.key"
            type="button"
            class="focus-ring library-import-source-button"
            :class="activeImportSourceKey === source.key ? source.activeClass : 'border-storm/15 bg-deep/30 text-storm hover:border-storm/35 hover:text-silver'"
            @click="selectImportSource(source.key)"
          >
            <span class="library-import-source-head">
              <span>{{ source.label }}</span>
              <strong>{{ source.available }}</strong>
            </span>
            <span class="library-import-source-meta">
              {{ source.selected }} staged / {{ source.imported }} imported
            </span>
          </button>
        </div>

        <div class="library-import-stage">
          <div class="library-import-stage-head">
            <div class="min-w-0">
              <div class="section-kicker">Stage Entries</div>
              <div class="mt-1 text-sm text-silver">
                {{ activeImportSource?.label || 'Source' }} / {{ visibleImportGames.length }} shown
              </div>
            </div>
            <Button variant="primary" :disabled="gameImporting || coverSweep.starting.value || coverSweep.automatic.value || selectedImportCount === 0" :loading="gameImporting" @click="doImport">
              {{ importSelectedButtonLabel }}
            </Button>
          </div>

          <div class="library-import-toolbar">
            <label class="library-search">
              <svg class="h-4 w-4 shrink-0 text-storm" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="m21 21-4.35-4.35M10.5 18a7.5 7.5 0 1 1 0-15 7.5 7.5 0 0 1 0 15Z"/></svg>
              <input
                v-model="importSearch"
                class="library-search-input"
                type="search"
                aria-label="Search Import Candidates"
                placeholder="Search candidates"
              />
            </label>
            <div class="library-filter-strip">
              <button
                v-for="filter in importStatusFilters"
                :key="filter.key"
                type="button"
                class="focus-ring library-filter-button"
                :class="{ 'is-active': importStatus === filter.key }"
                @click="importStatus = filter.key"
              >
                <span>{{ filter.label }}</span>
                <span>{{ filter.count }}</span>
              </button>
            </div>
            <div class="library-import-toolbar-actions">
              <Button variant="ghost" size="sm" :disabled="visibleImportSelectableCount === 0" @click="selectVisibleImportGames(true)">Select Shown</Button>
              <Button variant="ghost" size="sm" :disabled="activeImportSelectedCount === 0" @click="clearActiveImportSource">Clear Source</Button>
            </div>
          </div>

          <div v-if="visibleImportGames.length === 0" class="library-import-empty">
            <div class="text-sm font-semibold text-silver">No Matching Games</div>
            <div class="mt-1 text-xs text-storm">Clear the search or switch filters to see more import candidates.</div>
            <Button v-if="importViewFiltered" class="mt-4" variant="outline" size="sm" @click="clearImportFilters">Clear Filters</Button>
          </div>

          <div v-else class="library-import-game-grid">
            <label
              v-for="game in visibleImportGames"
              :key="importGameKey(game)"
              class="library-import-game-card"
              :class="game.already_imported ? 'is-imported' : game.selected ? 'is-selected' : ''"
            >
              <input type="checkbox" v-model="game.selected" :disabled="game.already_imported" class="mt-1 h-4 w-4 rounded accent-ice" />
              <div class="min-w-0 flex-1">
                <div class="flex min-w-0 flex-wrap items-start justify-between gap-2">
                  <div class="truncate text-sm font-medium text-silver">{{ game.name }}</div>
                  <span class="control-chip">{{ game.already_imported ? 'Imported' : game.selected ? 'Staged' : 'New' }}</span>
                </div>
                <div class="mt-1 text-xs text-storm">
                  {{ game.already_imported ? 'Already in Polaris.' : game.selected ? 'Queued for import.' : 'Ready to stage.' }}
                </div>
                <div class="mt-2 flex flex-wrap gap-1.5 text-[11px] text-storm">
                  <span v-if="game.appid" class="control-chip">{{ game.appid }}</span>
                  <span v-if="game.runner" class="control-chip">{{ game.runner }}</span>
                  <span v-if="game.slug" class="control-chip">{{ game.slug }}</span>
                  <span v-if="game.emulator_label" class="control-chip">{{ game.emulator_label }}</span>
                  <span v-if="game.source === 'emulator' && game.platform" class="control-chip">{{ game.platform }}</span>
                  <span v-if="game.source === 'epic_launcher' && epicProviderLabel(game.provider)" class="control-chip">{{ epicProviderLabel(game.provider) }}</span>
                  <span v-if="game.source === 'epic_launcher' && epicPlatformChip(game)" class="control-chip">{{ epicPlatformChip(game) }}</span>
                  <span v-if="game.game_category && game.game_category !== 'unknown'" class="control-chip">{{ formatCategory(game.game_category) }}</span>
                </div>
                <!-- Explicit, two-step provider switch for a deduped title both launchers can provide. -->
                <div v-if="canSwitchEpicProvider(game)" class="mt-2 text-[11px]" @click.stop.prevent>
                  <button
                    v-if="providerSwitchKey !== importGameKey(game)"
                    type="button"
                    class="focus-ring mc-inline-link"
                    :data-epic-provider-switch="importGameKey(game)"
                    @click.stop.prevent="beginEpicProviderSwitch(game)"
                  >{{ epicProviderSwitchLabel(game) }}</button>
                  <span v-else class="flex flex-wrap items-center gap-2 text-storm">
                    <span>Switch to {{ epicProviderSwitchLabel(game) }}? Your imported entry, art and settings are kept.</span>
                    <button type="button" class="focus-ring mc-inline-link text-ice" :disabled="gameSwitching" data-epic-provider-confirm @click.stop.prevent="confirmEpicProviderSwitch(game)">Confirm</button>
                    <button type="button" class="focus-ring mc-inline-link" :disabled="gameSwitching" data-epic-provider-cancel @click.stop.prevent="cancelEpicProviderSwitch">Cancel</button>
                  </span>
                </div>
              </div>
            </label>
          </div>
        </div>
      </div>
    </section>

    <!-- The games the last finished import saved, by the UUIDs the host returned. Nothing here guesses
         from titles or list position, and it stays until the player dismisses it or imports again. -->
    <section v-if="!showEditForm && lastImportIds.length && !arranging" ref="lastImportPanel" tabindex="-1" class="section-card library-last-import"
      data-library-last-import aria-labelledby="library-last-import-heading">
      <div class="min-w-0">
        <div class="section-kicker">Last Import</div>
        <h2 id="library-last-import-heading" class="section-title">{{ lastImportTitle }}</h2>
        <p class="mt-1 text-sm text-support" data-library-last-import-copy>{{ lastImportCopy }}</p>
      </div>
      <div class="library-last-import-actions">
        <Button variant="primary" data-library-last-import-artwork @click="openBulk('last', '', $event)">Import Artwork &amp; Details</Button>
        <Button variant="outline" data-library-last-import-show @click="showLastImport">Show These Games</Button>
        <Button variant="ghost" data-library-last-import-dismiss @click="dismissLastImport">Dismiss</Button>
      </div>
    </section>

    <!-- Jump Back In: one row of covers for games with a reason to be here (running, pinned, a saved
         favorite or played from this host), on the page itself like Mission Control's shelf. A fresh
         collection opens directly on its games. Each cover carries the collection's own quiet Play, Stop
         or Fix tab; the title opens the game's page, and its hit area is the whole cover. -->
    <section v-if="!showEditForm && quickLaunchRailApps.length && !arranging" class="library-quick-launch-rail"
      aria-labelledby="library-shelf-heading" data-library-shelf>
      <div class="library-shelf-head">
        <h2 id="library-shelf-heading" class="library-shelf-heading">Jump Back In</h2>
        <p v-if="pinnedUuids.length" class="library-shelf-scope" data-pin-scope>Pins stay in this browser.</p>
      </div>
      <ul class="library-shelf" aria-labelledby="library-shelf-heading">
        <li
          v-for="app in quickLaunchRailApps"
          :key="`quick-${app.uuid}`"
          class="library-quick-card"
          :data-quick-launch-app="app.uuid"
          @click="openCardGame($event, app, true)"
        >
          <div class="library-shelf-cover">
            <PosterImage :name="app.name" :src="libraryPoster(app)" />
          </div>
          <h3 class="library-shelf-title" :title="app.name">
            <button type="button" class="focus-ring library-item-open" :data-quick-open="app.uuid" @click.stop="openGameFromCard(app, true)">{{ app.name || 'Untitled App' }}</button>
          </h3>
          <p class="quick-entry-meta" :data-quick-status="app.uuid" :title="quickLaunchMeta(app)">
            <span :class="'is-' + quickLaunchState(app)" :data-quick-pinned="quickLaunchState(app) === 'pinned' ? '' : undefined">{{ quickLaunchReason(app) }}</span>
            <span v-if="quickLaunchSource(app)" class="library-shelf-source">{{ quickLaunchSource(app) }}</span>
          </p>
          <button
            v-if="quickLaunchDetails(app).running"
            type="button"
            class="focus-ring library-item-play library-quick-launch-action is-stop"
            :class="{ 'is-confirm': pendingStopAppUuid === app.uuid }"
            :disabled="actionDisabled || !currentAppAvailable"
            :aria-label="(pendingStopAppUuid === app.uuid ? 'Confirm Stop for ' : 'Stop Stream for ') + app.name"
            :title="(pendingStopAppUuid === app.uuid ? 'Confirm Stop for ' : 'Stop Stream for ') + app.name"
            data-quick-stop
            @click.stop="requestCloseApp(app)"
          >
            <span v-if="pendingStopAppUuid === app.uuid">Confirm Stop</span>
            <svg v-else class="h-4 w-4" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><rect x="6" y="6" width="12" height="12" rx="2"/></svg>
          </button>
          <a
            v-else-if="quickLaunchDetails(app).launchReady"
            class="focus-ring library-item-play library-quick-launch-action"
            :href="currentAppAvailable && !actionDisabled ? launchHref(app) : undefined"
            :aria-disabled="!currentAppAvailable || actionDisabled"
            :tabindex="currentAppAvailable && !actionDisabled ? 0 : -1"
            :aria-label="quickLaunchLabel(app)"
            :title="quickLaunchLabel(app)"
            data-quick-launch
            @click.prevent.stop="launchApp($event, app)"
          >
            <svg class="h-4 w-4" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path d="M8 5.14v13.72a1 1 0 0 0 1.52.85l10.98-6.86a1 1 0 0 0 0-1.7L9.52 4.29A1 1 0 0 0 8 5.14Z"/></svg>
          </a>
          <button
            v-else
            type="button"
            class="focus-ring library-item-play library-quick-launch-action is-fix"
            :aria-label="'Fix Entry for ' + app.name"
            :title="'Fix Entry for ' + app.name"
            data-quick-fix
            @click.stop="editApp(app)"
          >
            <svg class="h-4 w-4" fill="none" stroke="currentColor" stroke-width="2" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" d="M14.7 6.3a4 4 0 0 0-5.4 5.2L4 16.8V20h3.2l5.3-5.3a4 4 0 0 0 5.2-5.4l-2.6 2.6-2.4-.6-.6-2.4 2.6-2.6Z"/></svg>
          </button>
        </li>
      </ul>
    </section>

    <!-- The collection. Search, Source, Show and Sort change only this view; the order paired devices
         see changes only in Arrange for Devices. -->
    <!-- An empty Library with Add games open shows only that panel; the collection appears with its first game. -->
    <section v-if="!showEditForm && !arranging && (appCount || !addOpen)" class="section-card min-w-0 library-collection" data-library-body aria-labelledby="library-collection-heading">
      <!-- Games: the count, the actions that work on games (artwork, the order devices see, selection), then
           Search, Filters and View. Filters and View only change this browser's view of the collection. -->
      <div class="library-collection-head">
        <div class="min-w-0">
          <h2 id="library-collection-heading" tabindex="-1" class="section-title library-games-heading">Games <span v-if="appCount" class="library-games-count" data-library-count>{{ appCount }}</span></h2>
          <p class="text-sm text-support library-wide-only" data-library-summary>{{ collectionSummary }}</p>
        </div>
        <div v-if="appCount" class="library-collection-actions">
          <button type="button" class="focus-ring library-tool library-text-tool" data-library-artwork-open aria-label="Import Artwork & Details"
            title="Import Artwork & Details" @click="openBulk(defaultBulkScope, '', $event)">
            <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 16l4.6-4.6a2 2 0 0 1 2.8 0L16 16m-2-2 1.6-1.6a2 2 0 0 1 2.8 0L20 14M14 8h.01M6 20h12a2 2 0 0 0 2-2V6a2 2 0 0 0-2-2H6a2 2 0 0 0-2 2v12a2 2 0 0 0 2 2Z"/></svg>
            <span><span class="library-wide-only">Import </span>Artwork<span class="library-wide-only"> &amp; Details</span></span>
          </button>
          <button type="button" class="focus-ring library-tool library-text-tool" data-library-arrange-open aria-label="Arrange for Devices" title="Arrange for Devices"
            :disabled="actionDisabled || appCount < 2" @click="startArrange">
            <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M7 4v16m0 0-3-3m3 3 3-3M17 20V4m0 0-3 3m3-3 3 3"/></svg>
            <span>Arrange<span class="library-wide-only"> for Devices</span></span>
          </button>
          <button type="button" class="focus-ring library-tool library-text-tool" :aria-pressed="selecting" :aria-label="selecting ? 'Done Selecting' : 'Select Games'" data-library-select-toggle @click="toggleSelecting">
            <span>{{ selecting ? 'Done' : 'Select' }}<span class="library-wide-only">{{ selecting ? ' Selecting' : ' Games' }}</span></span>
          </button>
        </div>
      </div>

      <div v-if="appCount" class="library-collection-toolbar">
        <div class="library-search">
          <svg class="h-4 w-4 text-storm" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M21 21l-4.35-4.35m1.85-5.15a7 7 0 1 1-14 0 7 7 0 0 1 14 0Z"/></svg>
          <input
            v-model="librarySearch"
            class="library-search-input"
            type="search"
            placeholder="Search games"
            aria-label="Search Library Apps"
            data-library-search
          />
        </div>
        <button type="button" class="focus-ring library-tool library-disclosure" data-library-filters-summary :aria-expanded="filtersOpen ? 'true' : 'false'"
          aria-controls="library-filter-panel" @click="filtersOpen = !filtersOpen">
          <span>Filters</span>
          <span v-if="libraryFilterActive" class="library-facet-count" data-library-filters-active>{{ activeFilterSummary }}</span>
        </button>
        <button v-if="isPhone" type="button" class="focus-ring library-tool library-disclosure" data-library-view-toggle :aria-expanded="viewOpen ? 'true' : 'false'"
          aria-controls="library-view-panel" @click="viewOpen = !viewOpen">
          <span>View</span>
        </button>
        <div v-else id="library-view-panel" class="library-view-controls" data-library-view>
          <label class="library-sort">
            <span class="library-sort-label">Sort</span>
            <select v-model="librarySort" class="app-editor-input" data-library-sort>
              <option v-for="(label, key) in SORTS" :key="key" :value="key">{{ label }}</option>
            </select>
          </label>
          <div class="library-layout-toggle" role="group" aria-label="Layout">
            <button type="button" class="focus-ring library-layout-button" :aria-pressed="libraryLayout === 'grid'" aria-label="Grid" data-library-layout="grid" @click="setLayout('grid')">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 5h6v6H4zM14 5h6v6h-6zM4 15h6v6H4zM14 15h6v6h-6z"/></svg>
              <span>Grid</span>
            </button>
            <button type="button" class="focus-ring library-layout-button" :aria-pressed="libraryLayout === 'list'" aria-label="List" data-library-layout="list" @click="setLayout('list')">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 6h16M4 12h16M4 18h16"/></svg>
              <span>List</span>
            </button>
          </div>
        </div>
      </div>
      <!-- On a phone, View holds the sort and the layout; the choices are the same ones a desktop shows inline. -->
      <div v-if="appCount && isPhone && viewOpen" id="library-view-panel" class="library-view-panel" data-library-view>
        <label class="library-sort">
          <span>Sort</span>
          <select v-model="librarySort" class="app-editor-input" data-library-sort>
            <option v-for="(label, key) in SORTS" :key="key" :value="key">{{ label }}</option>
          </select>
        </label>
        <div class="library-layout-toggle" role="group" aria-label="Layout">
          <button type="button" class="focus-ring library-layout-button" :aria-pressed="libraryLayout === 'grid'" data-library-layout="grid" @click="setLayout('grid')">Grid</button>
          <button type="button" class="focus-ring library-layout-button" :aria-pressed="libraryLayout === 'list'" data-library-layout="list" @click="setLayout('list')">List</button>
        </div>
      </div>
      <div v-if="appCount && filtersOpen" id="library-filter-panel" ref="filtersPanel" class="library-filters" data-library-filters>
      <div v-if="stateFacets.length > 1" class="library-facets" role="group" aria-label="Show" data-library-state-filter>
        <button v-for="facet in stateFacets" :key="facet.key" type="button" class="focus-ring library-facet" :aria-pressed="libraryState === facet.key"
          :data-library-state="facet.key" @click="setLibraryState(facet.key)">
          <span>{{ facet.label }}</span><span class="library-facet-count">{{ facet.count }}</span>
        </button>
      </div>
      <div ref="sourceFilter" tabindex="-1" class="library-facets" role="group" aria-labelledby="library-source-filter-heading" data-library-source-filter>
        <span id="library-source-filter-heading" class="library-facets-label">Source</span>
        <button type="button" class="focus-ring library-facet" :aria-pressed="librarySource === 'all'" data-library-source="all" @click="setLibrarySource('all')">
          <span>All Sources</span><span class="library-facet-count">{{ appCount }}</span>
        </button>
        <button v-for="facet in sourceFacetList" :key="facet.key" type="button" class="focus-ring library-facet" :aria-pressed="librarySource === facet.key"
          :data-library-source="facet.key" @click="setLibrarySource(facet.key)">
          <span>{{ facet.label }}</span><span class="library-facet-count">{{ facet.count }}</span>
        </button>
      </div>
      </div>

      <div v-if="selecting" class="library-selection-bar" data-library-selection>
        <span class="text-sm text-silver" data-library-selection-count>{{ selectedCount }} selected</span>
        <button type="button" class="focus-ring library-layout-button" data-library-select-shown :disabled="!visibleApps.length" @click="selectShown">Select Shown ({{ visibleApps.length }})</button>
        <button type="button" class="focus-ring library-layout-button" data-library-select-clear :disabled="!selectedCount" @click="clearSelection">Clear Selection</button>
        <Button variant="primary" data-library-selection-artwork :disabled="!selectedCount" @click="openBulk('selected', '', $event)">Import Artwork &amp; Details</Button>
      </div>

      <p class="sr-only" role="status" aria-live="polite" aria-atomic="true" data-library-results>{{ resultsStatus }}</p>
      <p class="sr-only" role="status" aria-live="polite" aria-atomic="true" data-pin-status>{{ pinStatus }}</p>

      <template v-if="visibleApps.length">
        <template v-for="group in renderedGroups" :key="group.key">
          <h3 v-if="group.label" class="library-group-heading" :data-library-group="group.key">{{ group.label }} <span class="library-facet-count">{{ group.total }}</span></h3>
          <ul class="library-collection-items" :class="libraryLayout === 'list' ? 'is-list' : 'is-grid'" :aria-label="group.label || 'Games'" :data-library-layout-items="libraryLayout">
            <li
              v-for="row in group.rows"
              :key="row.app.uuid"
              :data-library-uuid="row.app.uuid"
              :data-library-app="row.app.uuid"
              :data-setup-desktop-target="selectedSetupDesktop?.uuid === row.app.uuid ? '' : undefined"
              :data-library-focus-target="libraryFocusUuid === row.app.uuid ? '' : undefined"
              :data-selected="selectedSet.has(row.app.uuid) ? '' : undefined"
              :tabindex="selectedSetupDesktop?.uuid === row.app.uuid || libraryFocusUuid === row.app.uuid ? -1 : undefined"
              class="library-row library-item"
              @blur="libraryFocusUuid === row.app.uuid && (libraryFocusUuid = '')"
              @click="selecting ? toggleCardSelection($event, row.app) : openCardGame($event, row.app)"
            >
              <label v-if="selecting" class="library-item-select">
                <input type="checkbox" class="focus-ring" :checked="selectedSet.has(row.app.uuid)" :data-library-select="row.app.uuid"
                  :aria-label="'Select ' + gameName(row)" @change="toggleSelected(row.app.uuid, $event.target.checked)" />
              </label>
              <div class="library-item-poster">
                <PosterImage :name="row.app.name" :src="libraryPoster(row.app)" />
                <span v-if="currentApp === row.app.uuid" class="library-item-live">Live</span>
              </div>
              <div class="library-item-body">
                <!-- The title opens the game's page; on a pointer, so does the rest of the card. -->
                <component :is="group.label ? 'h4' : 'h3'" class="library-item-title" :title="row.app.name">
                  <button type="button" class="focus-ring library-item-open" :data-library-open="row.app.uuid"
                    :aria-label="selecting ? 'Open ' + gameName(row) : undefined" @click.stop="openGameFromCard(row.app)">{{ row.app.name || 'Untitled App' }}</button>
                </component>
                <p class="library-item-source" :class="sourceTone(row.source.key)" :data-library-source-label="row.app.uuid">{{ sourceText(row.source) }}</p>
              </div>
              <div class="library-item-actions">
                <span class="library-item-status" :data-library-status="row.app.uuid">
                  <template v-if="!currentAppAvailable">Checking Status</template>
                  <template v-else-if="currentApp === row.app.uuid">Live</template>
                  <span v-else-if="!isLaunchReadyApp(row.app)" class="text-warning-bright">Needs Fix</span>
                  <template v-else-if="missingArtSet?.has(row.app.uuid)">No Cover</template>
                  <span v-if="launchAsPinned(row.app)" class="meta-pill" :class="{ 'text-warning-bright border-warning/25 bg-warning/10': !launchAsChoice(row.app)?.available }">{{ launchAsPill(row.app) }}</span>
                </span>
                <button
                  v-if="currentApp === row.app.uuid"
                  type="button"
                  class="focus-ring library-item-play is-stop"
                  :disabled="actionDisabled || !currentAppAvailable"
                  :aria-label="`Terminate ${row.app.name}`"
                  :title="`Terminate ${row.app.name}`"
                  @click.stop="closeApp()"
                >
                  <svg class="h-4 w-4" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><rect x="6" y="6" width="12" height="12" rx="2"/></svg>
                </button>
                <a
                  v-else-if="isLaunchReadyApp(row.app)"
                  class="focus-ring library-item-play"
                  :aria-label="cardLaunchLabel(row)"
                  :title="cardLaunchLabel(row)"
                  :aria-disabled="!currentAppAvailable || actionDisabled"
                  :tabindex="currentAppAvailable && !actionDisabled ? 0 : -1"
                  :data-library-launch="row.app.uuid"
                  @click.prevent.stop="launchApp($event, row.app)"
                  :href="currentAppAvailable && !actionDisabled ? launchHref(row.app) : undefined"
                >
                  <svg class="h-4 w-4" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path d="M8 5.14v13.72a1 1 0 0 0 1.52.85l10.98-6.86a1 1 0 0 0 0-1.7L9.52 4.29A1 1 0 0 0 8 5.14Z"/></svg>
                </a>
                <details class="relative" :data-library-more="row.app.uuid" @toggle="onLibraryMoreToggle">
                  <summary class="focus-ring library-item-more" :aria-label="'More Actions for ' + row.app.name">
                    <svg class="h-5 w-5" fill="currentColor" viewBox="0 0 24 24" aria-hidden="true"><circle cx="5" cy="12" r="2"/><circle cx="12" cy="12" r="2"/><circle cx="19" cy="12" r="2"/></svg>
                  </summary>
                  <div class="library-more-menu absolute right-0 z-10 mt-2 flex min-w-44 flex-col rounded-lg border border-storm/25 bg-void p-1 shadow-card">
                    <button type="button" class="focus-ring inline-flex min-h-11 items-center gap-2 whitespace-nowrap rounded-lg px-3 text-sm text-silver hover:bg-twilight/30"
                            :data-media-open="row.app.uuid" :aria-label="'Artwork and Media for ' + row.app.name"
                            @click="closeLibraryMore($event); openMedia(row.app)">Artwork &amp; Details</button>
                    <button v-if="!isFavoriteApp(row.app)" type="button" class="focus-ring inline-flex min-h-11 items-center gap-2 whitespace-nowrap rounded-lg px-3 text-sm text-silver hover:bg-twilight/30"
                            :data-library-pin="row.app.uuid" :data-pinned="isPinned(row.app) ? '' : undefined" :disabled="!hostUUID" @click="togglePin(row.app, $event)">
                      <svg class="w-4 h-4 shrink-0" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M9 4h6l-1 6 3 3H7l3-3-1-6Zm3 9v7"/></svg><span>{{ isPinned(row.app) ? 'Unpin from Jump Back In' : 'Pin to Jump Back In' }}</span>
                    </button>
                    <button class="focus-ring inline-flex min-h-11 items-center gap-2 rounded-lg px-3 text-sm text-silver hover:bg-twilight/30" :disabled="actionDisabled" :aria-label="`Edit ${row.app.name}`" :title="`Edit ${row.app.name}`" @click="closeLibraryMore($event); editApp(row.app)">
                      <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M11 5H6a2 2 0 0 0-2 2v11a2 2 0 0 0 2 2h11a2 2 0 0 0 2-2v-5m-1.414-9.414a2 2 0 1 1 2.828 2.828L11.828 15H9v-2.828l8.586-8.586z"/></svg>
                      <span>Edit</span>
                    </button>
                    <button type="button" class="focus-ring inline-flex min-h-11 items-center gap-2 rounded-lg px-3 text-sm text-silver hover:bg-storm/10"
                            :data-history-open="row.app.uuid" @click="closeLibraryMore($event); historyApp = row.app">{{ $t('play_history.title') }}</button>
                  </div>
                </details>
              </div>
            </li>
          </ul>
        </template>
        <div v-if="renderedCount < visibleApps.length" class="library-window" data-library-window>
          <p class="text-sm text-support" data-library-shown>Showing {{ renderedCount }} of {{ visibleApps.length }}</p>
          <Button variant="outline" data-library-show-more @click="showMoreGames">Show {{ Math.min(WINDOW_STEP, visibleApps.length - renderedCount) }} More</Button>
          <Button variant="ghost" data-library-show-all @click="showAllGames">Show All {{ visibleApps.length }}</Button>
        </div>
      </template>

      <div v-else-if="appCount" class="mt-5 rounded-lg border border-storm/20 bg-deep/35 px-5 py-10 text-center" data-library-empty="filtered">
        <h3 class="text-lg font-semibold text-silver">No Matching Games</h3>
        <button type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary mt-5" data-library-clear-filters @click="clearLibraryFilters">
          Clear Filters
        </button>
      </div>

      <div v-else class="mt-5 rounded-lg border border-storm/20 bg-deep/35 px-5 py-10 text-center" data-library-empty="none">
        <div class="mx-auto flex h-12 w-12 items-center justify-center rounded-lg border border-storm/20 bg-void/60 text-storm">
          <svg class="h-6 w-6" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v16m8-8H4"/></svg>
        </div>
        <div class="mt-4 flex items-center justify-center gap-2">
          <h3 class="text-lg font-semibold text-silver">No Games Yet</h3>
        </div>
        <p class="mt-2 text-sm text-support">Games you add appear here.</p>
        <button v-if="!addOpen" type="button" class="focus-ring dashboard-action-button dashboard-action-button-secondary mt-4" data-library-empty-add @click="toggleAdd">Add Games</button>
      </div>
    </section>

    <p v-if="!showEditForm" class="sr-only" role="status" aria-live="polite" aria-atomic="true" data-reorder-status>{{ reorderStatus }}</p>
    <!-- Arrange for Devices: the only place that changes the order paired devices list games in.
         Nothing is sent until Save Order; Cancel puts the saved order back. -->
    <section v-if="!showEditForm && arranging" class="section-card library-arrange" data-library-arrange aria-labelledby="library-arrange-heading">
      <div class="library-collection-head">
        <div class="min-w-0">
          <div class="section-kicker">Arrange for Devices</div>
          <h2 id="library-arrange-heading" ref="arrangeHeading" tabindex="-1" class="section-title">Client Order</h2>
          <p class="mt-1 text-sm text-support">Paired devices list your games in this order. Use the buttons, or drag on a desktop, then save.</p>
        </div>
        <Button variant="outline" data-arrange-alphabetize :disabled="actionDisabled" @click="alphabetizeApps">Sort A to Z</Button>
      </div>
      <p id="library-reorder-state" class="console-inline-note mt-3" data-arrange-state>
        <span class="font-medium text-silver">{{ listReordered ? 'Pending order save' : 'Order unchanged' }}</span>
      </p>
      <ol class="library-arrange-list" aria-label="Client Order">
        <li
          v-for="(app, index) in apps"
          :key="app.uuid || 'drop-slot'"
          v-show="app.uuid"
          :data-library-app="app.uuid"
          class="library-arrange-row"
          :class="{ 'is-dragover': app.dragover }"
          :draggable="Boolean(app.uuid)"
          @dragstart="onLibraryDragStart($event, app)"
          @dragenter="onDragEnter($event, app)"
          @dragover="onDragOver($event)"
          @dragleave="onDragLeave(app)"
          @dragend="onDragEnd()"
          @drop="onLibraryDrop($event, app)"
        >
          <span class="library-arrange-position" aria-hidden="true">{{ index + 1 }}</span>
          <div class="min-w-0 flex-1">
            <div class="truncate text-sm font-semibold text-silver" :title="app.name">{{ app.name || 'Untitled App' }}</div>
            <div class="truncate text-xs text-storm">{{ sourceText(gameSourceOf(app)) }}</div>
          </div>
          <div class="library-arrange-controls" role="group" :aria-label="'Move ' + app.name">
            <button type="button" class="focus-ring library-arrange-button" :aria-label="'Move ' + app.name + ' to Top'" :title="'Move ' + app.name + ' to Top'"
              aria-describedby="library-reorder-state" :disabled="!canMoveLibraryApp(app, -1)" data-move-edge="top" :data-move-top="app.uuid" @click="moveLibraryAppToEdge(app, 'top', $event)">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M5 5h14M7 13l5-5 5 5"/></svg>
            </button>
            <button type="button" class="focus-ring library-arrange-button" :aria-label="'Move ' + app.name + ' Up'" :title="'Move ' + app.name + ' Up'"
              aria-describedby="library-reorder-state" :disabled="!canMoveLibraryApp(app, -1)" data-move-direction="-1" :data-move-up="app.uuid" @click="moveLibraryApp(app, -1, $event)">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="m6 14 6-6 6 6"/></svg>
            </button>
            <button type="button" class="focus-ring library-arrange-button" :aria-label="'Move ' + app.name + ' Down'" :title="'Move ' + app.name + ' Down'"
              aria-describedby="library-reorder-state" :disabled="!canMoveLibraryApp(app, 1)" data-move-direction="1" :data-move-down="app.uuid" @click="moveLibraryApp(app, 1, $event)">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="m6 10 6 6 6-6"/></svg>
            </button>
            <button type="button" class="focus-ring library-arrange-button" :aria-label="'Move ' + app.name + ' to Bottom'" :title="'Move ' + app.name + ' to Bottom'"
              aria-describedby="library-reorder-state" :disabled="!canMoveLibraryApp(app, 1)" data-move-edge="bottom" :data-move-bottom="app.uuid" @click="moveLibraryAppToEdge(app, 'bottom', $event)">
              <svg class="h-4 w-4" fill="none" stroke="currentColor" viewBox="0 0 24 24" aria-hidden="true"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M5 19h14M7 11l5 5 5-5"/></svg>
            </button>
          </div>
        </li>
      </ol>
      <div class="library-arrange-footer">
        <Button variant="outline" data-arrange-cancel :disabled="actionDisabled" @click="cancelArrange">Cancel</Button>
        <Button variant="primary" data-arrange-save :disabled="actionDisabled || !listReordered" @click="saveArrange">Save Order</Button>
      </div>
    </section>

    <!-- Finding covers needs games to find them for. -->
    <section v-if="!showEditForm && !arranging && appCount" class="section-card">
    <section class="library-cover-sweep-summary">
      <div class="min-w-0" role="status" aria-live="polite" aria-atomic="true">
        <div class="section-kicker">Covers</div>
        <div class="library-import-staged-title">{{ sweepTitle }}</div>
        <div class="library-import-staged-copy">{{ sweepCopy }}</div>
        <div v-if="coverSweep.error.value" class="mt-1 text-xs text-rose" data-sweep-error>
          {{ coverSweep.error.value }}
        </div>
      </div>
      <div class="library-import-staged-actions">
        <Button
          v-if="sweepSearching || coverSweep.automatic.value"
          variant="outline"
          data-sweep-stop
          @click="coverSweep.stop()"
        >
          Stop
        </Button>
        <Button
          v-else
          variant="outline"
          :loading="coverSweep.starting.value"
          :disabled="coverSweep.starting.value || coverSweep.applying.value || coverSweep.automatic.value"
          data-sweep-start
          @click="coverSweep.start()"
        >
          Find Covers
        </Button>
        <Button
          variant="outline"
          :disabled="sweepRows.length === 0"
          data-sweep-review-open
          @click="showSweepReview = !showSweepReview"
        >
          {{ showSweepReview ? 'Hide Review' : 'Review Proposals' }}
        </Button>
        <Button
          variant="primary"
          :loading="coverSweep.applying.value"
          :disabled="coverSweep.applying.value || coverSweep.automatic.value || sweepKeptCount === 0"
          data-sweep-apply
          @click="applySweep"
        >
          {{ sweepApplyLabel }}
        </Button>
      </div>
    </section>

    <section v-if="showSweepReview && sweepRows.length" class="library-cover-sweep-drawer">
      <div class="flex flex-col gap-3 sm:flex-row sm:items-start sm:justify-between">
        <div>
          <div class="section-kicker">Proposed Covers</div>
          <h3 class="text-base font-semibold text-silver">Review Cover Matches</h3>
          <p class="mt-1 text-sm text-support">
            A title search is right most of the time rather than always, so nothing is stored until you
            apply. Open a row to see its poster.
          </p>
        </div>
        <span class="meta-pill">{{ sweepKeptCount }} of {{ sweepRows.length }} kept</span>
      </div>
      <div class="library-cover-sweep-list">
        <article
          v-for="row in sweepRows"
          :key="row.uuid"
          class="library-cover-sweep-row"
          :data-sweep-row="row.uuid"
        >
          <div class="min-w-0">
            <div class="flex flex-wrap items-center gap-2">
              <span class="truncate text-sm font-semibold text-silver">{{ row.name }}</span>
              <span class="control-chip">{{ sweepOutcomeLabel(row) }}</span>
              <span v-if="row.confidence !== null" class="control-chip">{{ row.confidence }}% match</span>
            </div>
            <div class="mt-1 text-xs text-storm">{{ sweepRowCopy(row) }}</div>
            <div v-if="row.postersError" class="mt-1 text-xs text-rose">{{ row.postersError }}</div>
            <div v-if="row.applyError" class="mt-1 text-xs text-rose">{{ row.applyError }}</div>
            <div v-if="row.posters.length" class="mt-2 flex flex-wrap gap-2">
              <button
                v-for="(poster, at) in row.posters"
                :key="poster.token"
                type="button"
                class="rounded border p-0.5"
                :class="row.chosenIndex === at ? 'border-aurora' : 'border-transparent'"
                :data-sweep-poster="at"
                @click="row.chosenIndex = at"
              >
                <img :src="poster.preview" :alt="row.title" class="h-24 w-16 rounded object-cover" />
              </button>
            </div>
          </div>
          <div class="flex shrink-0 items-center gap-2">
            <Button
              v-if="row.outcome === 'proposed' && !row.posters.length"
              variant="ghost"
              size="sm"
              :loading="row.postersLoading"
              :data-sweep-row-open="row.uuid"
              @click="coverSweep.loadPosters(row)"
            >
              Show Posters
            </Button>
            <label v-if="row.outcome === 'proposed'" class="flex items-center gap-1 text-xs text-storm">
              <input
                type="checkbox"
                v-model="row.keep"
                :disabled="row.applied"
                :data-sweep-keep="row.uuid"
              />
              Keep
            </label>
            <span v-if="row.applied" class="control-chip" :data-sweep-applied="row.uuid">Applied</span>
          </div>
        </article>
      </div>
    </section>
    </section>
    </div>

    <div v-if="!showEditForm && libraryTab === 'sources'" id="library-sources-tabpanel" role="tabpanel" aria-labelledby="library-tab-sources">
      <LibrarySources ref="sourcesView" :find-source="findSource || ''" @view="viewFromSources" @changed="loadApps" @imported="onSourceImported"
        @artwork="openBulk('last')" @sources-changed="reviewSources = null" />
    </div>

    <!-- Edit form -->
    <section v-if="showEditForm" class="app-editor-layout">
      <div class="app-editor-main">
        <section class="section-card app-editor-card app-editor-section">
          <div class="app-editor-section-head">
            <h2 class="section-title">Information</h2>
            <span class="data-pill">{{ editForm?.uuid ? 'Published' : 'Draft' }}</span>
          </div>
          <div class="app-editor-grid">
            <label class="app-editor-field app-editor-field-wide settings-field-label" for="appName">
              {{ $t('apps.app_name') }}
              <input type="text" class="app-editor-input" id="appName" v-model="editForm.name" />
            </label>
            <div class="app-editor-field">
              <div class="settings-field-head">
                <label for="gameCategory" class="settings-field-label">Game Category</label>
              </div>
              <select id="gameCategory" class="app-editor-input" v-model="editForm['game-category']">
                <option value="">Not Classified</option>
                <option value="fast_action">Fast Action (FPS, Racing, Fighting)</option>
                <option value="cinematic">Cinematic (RPG, Adventure, Strategy)</option>
                <option value="desktop">Desktop (Productivity, Browsing)</option>
                <option value="vr">VR (Virtual Reality)</option>
              </select>
            </div>

            <label class="app-editor-field settings-field-label" for="appPlatform">Platform (Optional)
              <input id="appPlatform" class="app-editor-input" maxlength="80" v-model="editForm['catalog-platform']" :placeholder="suggestedField('platform')" />
            </label>
            <label class="app-editor-field settings-field-label" for="appGenres">Genres (Optional)
              <input id="appGenres" class="app-editor-input" :placeholder="suggestedField('genres')" :value="metadataText(editForm.genres)" @change="editForm.genres = metadataList($event.target.value)" />
              <span class="text-xs text-storm">Separate genres with commas.</span>
            </label>
            <label class="app-editor-field settings-field-label" for="appRegion">Region (Optional)
              <input id="appRegion" class="app-editor-input" :placeholder="suggestedField('region')" maxlength="80" v-model="editForm['catalog-region']" />
            </label>
            <label class="app-editor-field settings-field-label" for="appPlayers">Players (Optional)
              <input id="appPlayers" class="app-editor-input" :placeholder="suggestedField('players')" maxlength="40" v-model="editForm['catalog-players']" />
            </label>
            <label class="app-editor-field settings-field-label" for="appTags">Tags (Optional)
              <input id="appTags" class="app-editor-input" :placeholder="suggestedField('tags')" :value="metadataText(editForm['catalog-tags'])"
                     @change="editForm['catalog-tags'] = metadataList($event.target.value)" />
              <span class="text-xs text-storm">Separate tags with commas.</span>
            </label>
            <p v-for="(field, key) in editForm.catalog_metadata" :key="key" class="text-xs text-storm">
              {{ pluginDisplayName(field) }} supplies {{ key }} · {{ metadataText(field.value) }}
            </p>
            <div class="app-editor-field app-editor-field-wide" data-completion-estimate-help>
              <span class="settings-field-label">Completion Estimate</span>
              <p class="text-xs text-storm">Nova shows how long this game takes to finish when an estimate for it is already saved on this host. Without a saved estimate, it shows none.</p>
            </div>
          </div>
        </section>
        <section class="section-card app-editor-card app-editor-section">
          <h2 class="section-title">Media</h2>
          <div class="app-editor-grid">
            <div class="app-editor-field app-editor-field-wide">
              <div class="app-editor-inline-control">
                <div class="relative shrink-0" ref="coverFinderWrapper">
                  <button class="app-editor-secondary-button whitespace-nowrap" type="button" aria-controls="coverFinder" :aria-expanded="coverFinderOpen ? 'true' : 'false'" @click="showCoverFinder">
                    {{ $t('apps.find_cover') }}
                  </button>
                  <div v-if="coverFinderOpen" id="coverFinder" class="absolute left-0 sm:left-auto sm:right-0 top-full mt-1 z-50 w-[min(24rem,calc(100vw-5rem))] overflow-hidden rounded-xl border border-storm bg-deep shadow-2xl">
                    <div class="flex justify-between items-center p-3 border-b border-storm">
                      <h4 class="text-silver font-medium">{{ $t('apps.find_cover') }}</h4>
                      <button type="button" class="text-storm hover:text-silver" :aria-label="$t('apps.find_cover_close')" @click="closeCoverFinder">
                        <svg class="w-5 h-5" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18L18 6M6 6l12 12"/></svg>
                      </button>
                    </div>
                    <form class="flex gap-2 p-3 border-b border-storm" data-cover-search @submit.prevent="searchCovers">
                      <label for="coverQuery" class="sr-only">{{ $t('apps.find_cover_query_label') }}</label>
                      <input id="coverQuery" v-model="coverQuery" type="search" class="app-editor-input" :placeholder="$t('apps.find_cover_placeholder')" autocomplete="off" />
                      <button type="submit" class="app-editor-secondary-button" :disabled="coverSearching || !coverQuery.trim()">{{ $t('apps.find_cover_search') }}</button>
                    </form>
                    <div class="p-3 max-h-96 overflow-y-auto" :class="{ 'opacity-50 pointer-events-none': coverFinderBusy }" aria-live="polite">
                      <div v-if="coverSearching && !coverGame" class="flex items-center gap-2 text-sm text-support" data-cover-state="searching">
                        <div class="animate-spin rounded-full h-5 w-5 shrink-0 border-b-2 border-ice"></div>
                        <span>{{ $t('apps.find_cover_searching', { query: coverSearchedQuery }) }}</span>
                      </div>
                      <div v-if="coverError" class="mb-3 text-sm text-warning-bright" role="alert" data-cover-state="error">
                        <p>{{ coverError }}</p>
                        <!-- A saved game goes to the Marketplace key form in this tab and comes back to its poster.
                             An unsaved draft has nothing to come back to, so the key opens in a new tab and the
                             player's typing stays here. -->
                        <RouterLink v-if="coverNeedsKey && savedEditUuid" :to="artworkKeyRoute({ return: 'media', game: savedEditUuid, role: 'poster' })" class="mt-1 inline-block text-ice hover:underline" data-cover-key-link>{{ $t('apps.find_cover_key_link') }}</RouterLink>
                        <a v-else-if="coverNeedsKey" href="#/config#steamgriddb_api_key" target="_blank" rel="noopener" class="mt-1 inline-block text-ice hover:underline" data-cover-key-link>{{ $t('apps.find_cover_key_link') }}</a>
                      </div>
                      <p v-if="!coverGame && !coverSearching && !coverError && coverSearchedQuery && !coverCandidates.length" class="text-sm text-support" data-cover-state="empty">
                        {{ $t('apps.find_cover_empty', { query: coverSearchedQuery }) }}
                      </p>
                      <p v-if="!coverGame && !coverSearching && !coverError && !coverSearchedQuery" class="text-sm text-support" data-cover-state="prompt">
                        {{ $t('apps.find_cover_prompt') }}
                      </p>
                      <div v-if="!coverGame && !coverSearching && coverCandidates.length" class="grid grid-cols-3 gap-3">
                        <button v-for="cover in coverCandidates" :key="cover.token" type="button" class="min-w-0 text-left cursor-pointer hover:opacity-80 transition" :title="$t('apps.find_cover_posters_for', { title: coverLabel(cover) })" data-cover-candidate @click="openCoverGame(cover)">
                          <span class="cover-container block">
                            <img class="rounded" :src="cover.preview" :alt="coverLabel(cover)" />
                          </span>
                          <span class="block text-xs text-center text-silver truncate mt-1">{{ cover.title }}</span>
                          <span v-if="cover.release_year" class="block text-xs text-center text-storm">{{ cover.release_year }}</span>
                        </button>
                      </div>
                      <div v-if="coverGame" data-cover-game>
                        <div class="mb-3 flex items-center gap-2">
                          <button type="button" class="app-editor-secondary-button shrink-0" data-cover-back @click="closeCoverGame">{{ $t('apps.find_cover_all_matches') }}</button>
                          <p class="min-w-0 truncate text-sm text-silver" :title="coverLabel(coverGame)">{{ coverLabel(coverGame) }}</p>
                        </div>
                        <div v-if="coverChoicesLoading" class="flex items-center gap-2 text-sm text-support" data-cover-state="loading-posters">
                          <div class="animate-spin rounded-full h-5 w-5 shrink-0 border-b-2 border-ice"></div>
                          <span>{{ $t('apps.find_cover_loading_posters', { title: coverGame.title }) }}</span>
                        </div>
                        <div v-else class="grid grid-cols-3 gap-3">
                          <button v-for="(poster, index) in coverPosters" :key="poster.token" type="button" class="min-w-0 cursor-pointer hover:opacity-80 transition" :title="posterLabel(index)" data-cover-poster @click="useCover(poster)">
                            <span class="cover-container block">
                              <img class="rounded" :src="poster.preview" :alt="posterLabel(index)" />
                            </span>
                          </button>
                        </div>
                      </div>
                    </div>
                  </div>
                </div>
              </div>
            </div>

            <div class="app-editor-field app-editor-field-wide">
              <div class="settings-field-head">
                <label for="appImagePath" class="settings-field-label">{{ $t('apps.image') }}</label>
              </div>
              <input type="text" class="app-editor-input app-editor-input-mono" id="appImagePath" v-model="editForm['image-path']" />
            </div>

            <AppArtworkControls
              v-if="editForm.uuid"
              :app="editForm"
              :lookup-off="artworkLookupOff.has(editForm.uuid)"
              :disabled="actionDisabled"
              @changed="onArtworkChanged"
            />

            <CatalogArtwork v-if="editForm.uuid" :app="editForm" @metadata="editForm.catalog_metadata = $event" :lookup-off="artworkLookupOff.has(editForm.uuid)" />
          </div>
        </section>
        <section class="section-card app-editor-card app-editor-section">
          <div class="app-editor-section-head">
            <div>
              <h2 class="section-title">Launch</h2>
            </div>
            <span v-if="launchAsPinned(editForm)" class="data-pill" :class="{ 'text-warning-bright border-warning/25 bg-warning/10': !editedLaunchAs?.available }">{{ launchAsPill(editForm) }}</span>
            <span v-else class="data-pill">{{ editHasLaunchCommand ? 'Command set' : 'Needs command' }}</span>
          </div>

          <div v-if="editForm['rom-folder']" class="mt-3 mb-3 text-sm text-storm">
            <strong>Emulator Requirements</strong>
            <p>{{ editedRomFolder ? romSourceStatus(editedRomFolder) : 'Open the ROM folder in Import Games to check this emulator.' }}</p>
            <p v-for="check in editedRomFolder?.prerequisites || []" :key="check.id">{{ check.message }} {{ check.action }}</p>
          </div>
          <div class="app-editor-grid">
            <div class="app-editor-field app-editor-field-wide">
              <div class="settings-field-head">
                <label for="appCmd" class="settings-field-label">{{ $t('apps.cmd') }}</label>
              </div>
              <input type="text" class="app-editor-input app-editor-input-mono" id="appCmd" v-model="editForm.cmd" />
              <p data-command-environment-help class="mt-2 text-xs leading-5 text-storm">
                The command must start with an executable. Put assignments such as
                <code class="font-mono text-silver">DRI_PRIME=1</code> under
                <button
                  type="button"
                  class="focus-ring rounded-sm font-medium text-ice underline decoration-ice/40 underline-offset-2 transition-colors hover:text-white"
                  aria-controls="appStreamingTweaks"
                  :aria-expanded="showTweaks"
                  @click="showTweaks = true"
                >Environment &amp; Streaming Tweaks</button> instead.
              </p>
            </div>

            <Checkbox v-if="platform === 'windows'"
                      class="app-editor-field app-editor-field-wide"
                      id="appElevation"
                      label="_common.run_as"
                      desc="apps.run_as_desc"
                      v-model="editForm.elevated"
                      default="false"
            ></Checkbox>

            <div class="app-editor-field">
              <div class="settings-field-head">
                <label for="appWorkingDir" class="settings-field-label">{{ $t('apps.working_dir') }}</label>
              </div>
              <input type="text" class="app-editor-input app-editor-input-mono" id="appWorkingDir" v-model="editForm['working-dir']" />
            </div>

            <div class="app-editor-field">
              <div class="settings-field-head">
                <label for="appOutput" class="settings-field-label">{{ $t('apps.output_name') }}</label>
              </div>
              <input type="text" class="app-editor-input app-editor-input-mono" id="appOutput" v-model="editForm.output" />
            </div>
          </div>

          <fieldset v-if="platform === 'linux'" class="mt-4" data-launch-as-selector>
            <legend class="settings-field-label">{{ $t('apps.launch_as') }}</legend>
            <p class="mt-2 text-xs leading-5 text-storm">{{ $t('apps.launch_as_desc') }}</p>
            <p v-if="unknownLaunchAs" class="mt-2 text-xs leading-5 text-warning-bright" role="status">{{ $t('apps.launch_as_unknown', { value: editForm['launch-as'] }) }}</p>
            <div class="mt-3 space-y-2">
              <label v-for="choice in launchAsChoices" :key="choice.id" class="flex items-start gap-3 rounded-lg border border-storm/20 p-3" :class="{ 'opacity-60': !choice.available }">
                <input type="radio" name="launch-as" :value="choice.id" v-model="editForm['launch-as']" :disabled="!choice.available" :aria-describedby="`app-launch-as-${choice.id}-reason`" class="mt-1 accent-accent" />
                <span class="min-w-0">
                  <span class="block text-sm font-medium text-silver">{{ choice.label }}</span>
                  <span :id="`app-launch-as-${choice.id}-reason`" class="mt-1 block text-xs leading-5" :class="!choice.available && editForm['launch-as'] === choice.id ? 'text-warning-bright' : 'text-storm'">
                    <template v-if="!choice.available && editForm['launch-as'] === choice.id">{{ $t('apps.launch_as_saved_unavailable', { mode: choice.label, reason: sentence(choice.unavailableReason) }) }}</template>
                    <template v-else-if="!choice.available">{{ $t('config.av_mode_unavailable', { reason: sentence(choice.unavailableReason) }) }}</template>
                    <template v-else>{{ $t(choice.descKey) }}</template>
                  </span>
                </span>
              </label>
            </div>
          </fieldset>

          <div class="app-editor-grid">
            <div v-if="platform !== 'macos'" class="app-editor-field">
              <div class="settings-field-head">
                <label for="gamepad" class="settings-field-label">{{ $t('config.gamepad') }}</label>
              </div>
              <select id="gamepad" class="app-editor-input" v-model="editForm.gamepad">
                <option value="">{{ $t('_common.default_global') }}</option>
                <option value="disabled">{{ $t('_common.disabled') }}</option>
                <option value="auto">{{ $t('_common.auto') }}</option>
                <template v-if="platform === 'linux'">
                  <option value="ds5">{{ $t("config.gamepad_ds5") }}</option>
                  <option value="switch">{{ $t("config.gamepad_switch") }}</option>
                  <option value="xone">{{ $t("config.gamepad_xone") }}</option>
                </template>
                <template v-if="platform === 'windows'">
                  <option value="ds4">{{ $t('config.gamepad_ds4') }}</option>
                  <option value="x360">{{ $t('config.gamepad_x360') }}</option>
                </template>
              </select>
            </div>
          </div>

          <MangoHudGames v-if="platform === 'linux' && editForm.uuid" :key="editForm.uuid" :uuid="editForm.uuid" />
          <GameSaveBackups v-if="platform === 'linux' && editForm.uuid" :key="'save-backups-' + editForm.uuid" :uuid="editForm.uuid" :name="editForm.name" />
          <details class="app-editor-inline-disclosure" :open="editForm.detached.length > 0">
            <summary class="focus-ring">
              <span>{{ $t('apps.detached_cmds') }}</span>
              <span class="control-chip">{{ editForm.detached.length }}</span>
            </summary>
            <div class="app-editor-disclosure-body">
              <div class="settings-field-head">
                <span class="settings-field-label">{{ $t('apps.detached_cmds') }}</span>
              </div>
              <div v-for="(c,i) in editForm.detached" :key="i" class="app-editor-command-row">
                <input type="text" v-model="editForm.detached[i]" class="app-editor-input app-editor-input-mono">
                <button class="icon-action-button icon-action-button-danger" type="button" @click="editForm.detached.splice(i,1)" :aria-label="`Remove Detached Command ${i + 1}`">
                  <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M19 7l-.867 12.142A2 2 0 0116.138 21H7.862a2 2 0 01-1.995-1.858L5 7m5 4v6m4-6v6m1-10V4a1 1 0 00-1-1h-4a1 1 0 00-1 1v3M4 7h16"/></svg>
                </button>
                <button class="icon-action-button" type="button" @click="editForm.detached.splice(i, 0, '')" :aria-label="`Insert Detached Command before ${i + 1}`">
                  <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v16m8-8H4"/></svg>
                </button>
              </div>
              <button class="app-editor-secondary-button" type="button" @click="editForm.detached.push('');">
                + {{ $t('apps.detached_cmds_add') }}
              </button>
            </div>
          </details>

          <details id="appStreamingTweaks" class="app-editor-inline-disclosure" :open="showTweaks">
            <summary class="focus-ring" @click.prevent="showTweaks = !showTweaks">
              <span>Environment &amp; Streaming Tweaks</span>
              <span class="control-chip">{{ editEnvVars.length }}</span>
            </summary>
            <div v-if="showTweaks" class="app-editor-disclosure-body">
              <div class="settings-field-head">
                <span class="settings-field-label">Environment Variables</span>
              </div>
              <div v-for="(envVar, i) in editEnvVars" :key="i" class="app-editor-env-row">
                <input type="text" v-model="envVar.key" placeholder="KEY" class="app-editor-input app-editor-input-mono" />
                <span class="text-storm">=</span>
                <input type="text" v-model="envVar.value" placeholder="value" class="app-editor-input app-editor-input-mono" />
                <button type="button" class="icon-action-button icon-action-button-danger" @click="editEnvVars.splice(i, 1)" :aria-label="`Remove Environment Variable ${i + 1}`">
                  <svg class="w-3 h-3" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18L18 6M6 6l12 12"/></svg>
                </button>
              </div>
              <button type="button" class="app-editor-secondary-button" @click="editEnvVars.push({ key: '', value: '' })">
                + Add Variable
              </button>
            </div>
          </details>
        </section>

        <section class="section-card app-editor-card app-editor-section">
          <div class="app-editor-section-head">
            <div>
              <div class="section-kicker">Automation</div>
              <h2 class="section-title">Prep and State Commands</h2>
            </div>
            <span class="data-pill">{{ editForm['prep-cmd'].length + editForm['state-cmd'].length }} commands</span>
          </div>

          <Checkbox class="app-editor-toggle-card"
                    id="clientCommands"
                    label="apps.allow_client_commands"
                    desc="apps.allow_client_commands_desc"
                    v-model="editForm['allow-client-commands']"
                    default="true"
          ></Checkbox>

          <div class="app-editor-automation-stack">
            <details
              v-for="(commandKind, type) in editorCommandKinds"
              :key="type"
              class="app-editor-inline-disclosure"
              :open="editForm[type + '-cmd'].length > 0"
            >
              <summary class="focus-ring">
                <span>{{ $t('apps.cmd_' + type + '_name') }}</span>
                <span class="control-chip">{{ editForm[type + '-cmd'].length }}</span>
              </summary>
              <div class="app-editor-disclosure-body">
                <Checkbox class="app-editor-toggle-card"
                          :id="'excludeGlobal_' + type"
                          :label="'apps.global_' + type + '_name'"
                          :desc="'apps.global_' + type + '_desc'"
                          v-model="editForm['exclude-global-' + type + '-cmd']"
                          default="true"
                          inverse-values
                ></Checkbox>
                <div>
                  <div class="settings-field-head">
                    <span class="settings-field-label">{{ $t('apps.cmd_' + type + '_name') }}</span>
                  </div>
                  <div class="app-editor-table-wrap" v-if="editForm[type + '-cmd'].length > 0">
                    <table class="app-editor-command-table">
                      <thead>
                        <tr>
                          <th>
                            <svg class="w-4 h-4 inline mr-1" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M14.752 11.168l-3.197-2.132A1 1 0 0010 9.87v4.263a1 1 0 001.555.832l3.197-2.132a1 1 0 000-1.664z"/></svg>
                            {{ $t('_common.do_cmd') }}
                          </th>
                          <th>
                            <svg class="w-4 h-4 inline mr-1" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M3 10h10a8 8 0 018 8v2M3 10l6 6m-6-6l6-6"/></svg>
                            {{ $t('_common.undo_cmd') }}
                          </th>
                          <th v-if="platform === 'windows'">
                            {{ $t('_common.run_as') }}
                          </th>
                          <th></th>
                        </tr>
                      </thead>
                      <tbody>
                        <tr v-for="(c, i) in editForm[type + '-cmd']" :key="i">
                          <td>
                            <input type="text" class="app-editor-input app-editor-input-mono" v-model="c.do" />
                          </td>
                          <td>
                            <input type="text" class="app-editor-input app-editor-input-mono" v-model="c.undo" />
                          </td>
                          <td v-if="platform === 'windows'" class="align-middle">
                            <Checkbox :id="type + '-cmd-admin-' + i"
                                      label="_common.elevated"
                                      desc=""
                                      v-model="c.elevated"
                            ></Checkbox>
                          </td>
                          <td>
                            <div class="flex gap-1 justify-end">
                              <button class="icon-action-button icon-action-button-danger" type="button" @click="editForm[type + '-cmd'].splice(i,1)" :aria-label="`Remove ${commandKind} Command ${i + 1}`">
                                <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M19 7l-.867 12.142A2 2 0 0116.138 21H7.862a2 2 0 01-1.995-1.858L5 7m5 4v6m4-6v6m1-10V4a1 1 0 00-1-1h-4a1 1 0 00-1 1v3M4 7h16"/></svg>
                              </button>
                              <button class="icon-action-button" type="button" @click="addCmd(editForm[type + '-cmd'], i)" :aria-label="`Insert ${commandKind} Command before ${i + 1}`">
                                <svg class="w-4 h-4" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M12 4v16m8-8H4"/></svg>
                              </button>
                            </div>
                          </td>
                        </tr>
                      </tbody>
                    </table>
                  </div>
                  <button class="app-editor-secondary-button mt-3" type="button" @click="addCmd(editForm[type + '-cmd'], -1)">
                    + {{ $t('apps.add_cmds') }}
                  </button>
                </div>
              </div>
            </details>
          </div>
        </section>

        <details class="section-card app-editor-disclosure">
          <summary class="focus-ring">
            <div>
              <div class="section-kicker">Advanced</div>
              <h2 class="section-title">Runtime Behavior</h2>
            </div>
            <span class="data-pill">{{ editForm['exit-timeout'] || 5 }}s timeout</span>
          </summary>
          <div class="app-editor-disclosure-body">
            <div class="app-editor-grid">
              <Checkbox class="app-editor-toggle-card" id="autoDetach" label="apps.auto_detach" desc="apps.auto_detach_desc" v-model="editForm['auto-detach']" default="true"></Checkbox>
              <Checkbox class="app-editor-toggle-card" id="waitAll" label="apps.wait_all" desc="apps.wait_all_desc" v-model="editForm['wait-all']" default="true"></Checkbox>
              <Checkbox class="app-editor-toggle-card" id="terminateOnPause" label="apps.terminate_on_pause" desc="apps.terminate_on_pause_desc" v-model="editForm['terminate-on-pause']" default="false"></Checkbox>
              <div v-if="platform === 'linux'" class="app-editor-field">
                <label for="desktopSteamLifetime" class="settings-field-label">Steam After End Session</label>
                <select id="desktopSteamLifetime" class="app-editor-input" v-model="editForm['desktop-steam-lifetime']">
                  <option value="inherit">Use Host Default</option>
                  <option value="keep">Keep Desktop Steam Running</option>
                  <option value="close">Close Steam Started for This Stream</option>
                </select>
                <p class="text-xs text-storm">Host Virtual Display and Mirror Host Desktop only. Private streams still clean up; custom undo scripts still run.</p>
              </div>
              <Checkbox class="app-editor-toggle-card" id="closeDesktopSteamForPrivate" label="apps.close_desktop_steam_for_private" desc="apps.close_desktop_steam_for_private_desc" v-model="editForm['close-desktop-steam-for-private']" default="false"></Checkbox>
              <Checkbox class="app-editor-toggle-card" id="useAppIdentity" label="apps.use_app_identity" desc="apps.use_app_identity_desc" v-model="editForm['use-app-identity']" default="false"></Checkbox>
              <Checkbox class="app-editor-toggle-card" v-if="editForm['use-app-identity']" id="perClientAppIdentity" label="apps.per_client_app_identity" desc="apps.per_client_app_identity_desc" v-model="editForm['per-client-app-identity']" default="false"></Checkbox>
              <div class="app-editor-field">
                <div class="settings-field-head">
                  <label for="exitTimeout" class="settings-field-label">{{ $t('apps.exit_timeout') }}</label>
                </div>
                <input type="number" class="app-editor-input app-editor-input-mono" id="exitTimeout" v-model="editForm['exit-timeout']" min="0" placeholder="5" />
              </div>
              <div v-if="platform === 'windows'" class="app-editor-field">
                <div class="settings-field-head">
                  <label for="resolutionScaleFactor" class="settings-field-label">{{ $t('apps.resolution_scale_factor') }}: {{ editForm['scale-factor'] }}%</label>
                </div>
                <input type="range" step="1" min="20" max="200" class="w-full accent-ice" id="resolutionScaleFactor" v-model="editForm['scale-factor']"/>
              </div>
            </div>
          </div>
        </details>

        <details class="section-card app-editor-disclosure">
          <summary class="focus-ring">
            <div>
              <div class="section-kicker">Reference</div>
              <h2 class="section-title">{{ $t('apps.env_vars_about') }}</h2>
            </div>
            <span class="data-pill">Optional</span>
          </summary>
          <div class="app-editor-disclosure-body">
            <div class="app-editor-compat-note">
              <svg class="h-5 w-5 shrink-0" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M13 16h-1v-4h-1m1-4h.01M21 12a9 9 0 11-18 0 9 9 0 0118 0z"/></svg>
              <span>Environment Compatibility</span>
            </div>
            <div class="app-editor-table-wrap">
              <table class="env-table text-sm">
                <tbody>
                  <tr>
                    <td class="font-bold text-storm pr-4 py-1">{{ $t('apps.env_var_name') }}</td>
                    <td class="font-bold text-storm py-1"></td>
                  </tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_APP_ID</td><td class="text-storm py-1">{{ $t('apps.env_app_id') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_APP_NAME</td><td class="text-storm py-1">{{ $t('apps.env_app_name') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_APP_UUID</td><td class="text-storm py-1">{{ $t('apps.env_app_uuid') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_APP_STATUS</td><td class="text-storm py-1">{{ $t('apps.env_app_status') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_UUID</td><td class="text-storm py-1">{{ $t('apps.env_client_uuid') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_NAME</td><td class="text-storm py-1">{{ $t('apps.env_client_name') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_WIDTH</td><td class="text-storm py-1">{{ $t('apps.env_client_width') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_HEIGHT</td><td class="text-storm py-1">{{ $t('apps.env_client_height') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_FPS</td><td class="text-storm py-1">{{ $t('apps.env_client_fps') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_HDR</td><td class="text-storm py-1">{{ $t('apps.env_client_hdr') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_GCMAP</td><td class="text-storm py-1">{{ $t('apps.env_client_gcmap') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_HOST_AUDIO</td><td class="text-storm py-1">{{ $t('apps.env_client_host_audio') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_ENABLE_SOPS</td><td class="text-storm py-1">{{ $t('apps.env_client_enable_sops') }}</td></tr>
                  <tr><td class="font-mono text-silver pr-4 py-1">POLARIS_CLIENT_AUDIO_CONFIGURATION</td><td class="text-storm py-1">{{ $t('apps.env_client_audio_config') }}</td></tr>
                </tbody>
              </table>
            </div>

            <template v-if="platform === 'windows'">
              <div class="text-sm text-support"><b>{{ $t('apps.env_rtss_cli_example') }}</b>
                <pre class="mt-1 text-silver bg-void p-2 rounded">cmd /C \path\to\rtss-cli.exe limit:set %POLARIS_CLIENT_FPS%</pre>
              </div>
            </template>
            <template v-if="platform === 'linux'">
              <div class="text-sm text-support"><b>{{ $t('apps.env_xrandr_example') }}</b>
                <pre class="mt-1 text-silver bg-void p-2 rounded">sh -c "xrandr --output HDMI-1 --mode \"${POLARIS_CLIENT_WIDTH}x${POLARIS_CLIENT_HEIGHT}\" --rate ${POLARIS_CLIENT_FPS}"</pre>
              </div>
            </template>
            <template v-if="platform === 'macos'">
              <div class="text-sm text-support"><b>{{ $t('apps.env_displayplacer_example') }}</b>
                <pre class="mt-1 text-silver bg-void p-2 rounded">sh -c "displayplacer "id:&lt;screenId&gt; res:${POLARIS_CLIENT_WIDTH}x${POLARIS_CLIENT_HEIGHT} hz:${POLARIS_CLIENT_FPS} scaling:on origin:(0,0) degree:0""</pre>
              </div>
            </template>

          </div>
        </details>

        <!-- Removing a saved game is the editor's last section, away from Save, behind its own confirmation. -->
        <section v-if="editingSaved" class="section-card app-editor-card app-editor-remove" data-editor-remove aria-labelledby="editor-remove-heading">
          <h2 id="editor-remove-heading" class="section-title">Remove from Library</h2>
          <p class="text-sm text-support">{{ removeCopy.summary }}</p>
          <button ref="removeButton" type="button" class="focus-ring app-editor-delete" :disabled="actionDisabled" data-editor-delete @click="removeOpen = true">
            {{ removeCopy.action }}
          </button>
        </section>
        <ConfirmActionDialog v-model="removeOpen" :title="removeCopy.title" :message="removeCopy.message" :confirm-label="removeCopy.action"
          eyebrow="Remove from Library" impact-label="Polaris Only" pending-label="Removing…" :pending="removing" :error="removeError"
          @confirm="confirmRemove" @cancel="removeError = ''" />
      </div>

      <aside class="app-editor-rail">
        <section class="section-card app-editor-summary-card">
          <div class="section-kicker">Launcher Profile</div>
          <h2 class="section-title">{{ editForm.name || 'Untitled App' }}</h2>
          <div class="app-editor-summary-list">
            <div class="library-health-chip">
              <span>Platform</span>
              <strong>{{ platformLabel(platform) }}</strong>
            </div>
            <div class="library-health-chip">
              <span>Category</span>
              <strong>{{ formatCategory(editForm['game-category']) || 'None' }}</strong>
            </div>
            <div class="library-health-chip">
              <span>Command</span>
              <strong>{{ editHasLaunchCommand ? 'Ready' : 'Missing' }}</strong>
            </div>
            <div class="library-health-chip">
              <span>Tweaks</span>
              <strong>{{ editEnvVars.length }}</strong>
            </div>
          </div>
          <div class="app-editor-action-stack">
            <Button variant="primary" :disabled="actionDisabled || !canSaveEdit" @click="save">
              <svg class="w-4 h-4 inline mr-1" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M8 7H5a2 2 0 0 0-2 2v9a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2V9a2 2 0 0 0-2-2h-3m-1 4-3 3m0 0-3-3m3 3V4"/></svg>
              {{ $t('_common.save') }}
            </Button>
            <Button variant="outline" :disabled="!canExportEdit" @click="exportLauncherFile(editForm)">
              <svg class="w-4 h-4 inline mr-1" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M4 16v1a3 3 0 0 0 3 3h10a3 3 0 0 0 3-3v-1m-4-8-4-4m0 0L8 8m4-4v12"/></svg>
              {{ $t('apps.export_launcher_file') }}
            </Button>
            <Button variant="outline" @click="showEditForm = false">
              <svg class="w-4 h-4 inline mr-1" fill="none" stroke="currentColor" viewBox="0 0 24 24"><path stroke-linecap="round" stroke-linejoin="round" stroke-width="2" d="M6 18 18 6M6 6l12 12"/></svg>
              {{ $t('_common.cancel') }}
            </Button>
          </div>
        </section>
      </aside>
    </section>
  </div>
  <LibraryGamePage v-if="gameApp && !mediaApp && !historyApp && !bulkOpen" :key="'game-' + gameApp.uuid" :app="gameApp"
    :poster="libraryPoster(gameApp)" :source="gameSourceOf(gameApp)" :running="currentApp === gameApp.uuid"
    :current-app-available="currentAppAvailable" :action-disabled="actionDisabled" :pending-stop="pendingStopAppUuid === gameApp.uuid"
    :launch-href="launchHref(gameApp)" :pinned="isPinned(gameApp)" :can-pin="Boolean(hostUUID) && !isFavoriteApp(gameApp)"
    :missing-art="Boolean(missingArtSet?.has(gameApp.uuid))" :position="appOrderIndex(gameApp) + 1" :total="appCount" :platform="platform"
    :launch-as="launchAsPinned(gameApp) ? launchAsPill(gameApp) : ''" :art-revision="artRevision(gameApp)" @artwork-revision="rememberMediaRevision"
    :back-label="gameFromMission ? 'Back to Mission Control' : undefined"
    @back="closeGame" @launch="launchApp($event, gameApp)" @stop="requestCloseApp(gameApp)" @artwork="openMedia(gameApp)"
    @edit="editFromGame" @history="historyApp = gameApp" @pin="togglePin(gameApp, $event)" />
  <div v-if="bulkOpen && !mediaApp && !historyApp" class="page-shell operator-console library-view library-bulk-page" data-library-bulk-host>
    <LibraryBulkArtwork :games="bulkGames" :last-import="lastImportIds" :visible-ids="bulkVisibleIds" :selected-ids="selectedIdsList"
      :preferred-source="bulkSource" :initial-scope="bulkScope" @close="closeBulk" @applied="bulkApplied" @scope-change="bulkScope = $event" />
  </div>
</template>

<script setup>
import { computed, ref, inject, onMounted, onBeforeUnmount, watch, nextTick, defineAsyncComponent } from 'vue'
import { routerKey } from 'vue-router'
import Checkbox from '../Checkbox.vue'
import Button from '../components/Button.vue'
import PosterImage from '../components/PosterImage.vue'
import { notifyArtworkChanged, useLibraryArtwork } from '../composables/useLibraryArtwork.js'
import AppArtworkControls from '../components/AppArtworkControls.vue'
import MangoHudGames from '../components/MangoHudGames.vue'
import GameSaveBackups from '../components/GameSaveBackups.vue'
import LibrarySourceReview from '../components/LibrarySourceReview.vue'
import LibrarySources from '../components/LibrarySources.vue'
import LibraryViewTabs from '../components/LibraryViewTabs.vue'
import { readGamesPlace, saveGamesPlace } from '../library-games-place.js'
import { focusSelector } from '../route-motion.js'
import LibraryEmulatorRuntimes from '../components/LibraryEmulatorRuntimes.vue'
import CatalogArtwork from '../components/CatalogArtwork.vue'
import GamePlayHistory from '../components/GamePlayHistory.vue'
import GameArtworkManager from '../components/GameArtworkManager.vue'
// The collection-wide artwork and details review (the artwork lane's component).
import LibraryBulkArtwork from '../components/LibraryBulkArtwork.vue'
import LibraryGamePage from '../components/LibraryGamePage.vue'
import ConfirmActionDialog from '../components/ConfirmActionDialog.vue'
import { catalogRequest } from '../library-catalog.js'
import { artworkLookupOffSet } from '../app-artwork.js'
import { artLaunchHref, embeddedClient } from '../client-embed.js'
import { useToast } from '../composables/useToast'
import { useGameScanner } from '../composables/useGameScanner'
import { hasLaunchCommand, isFavoriteApp, isPublishedDesktop, isLaunchReadyApp, launchPriorityDetails } from '../library-launch-priority'
import {
  LAUNCHER_SHORTCUTS, SORTS, WINDOW_START, WINDOW_STEP, clearScope, collectionView, gameSource, groupRows, importReceipt, jumpBackIn,
  readLayout, readScope, sourceFacets, sourceText, windowFor, writeLayout, writeScope
} from '../library-collection'
import { artworkKeyRoute } from '../artwork-key-route.js'
import { pinStorageKey, readPins, setPinned } from '../library-pins.js'
import { epicPlatformChip, epicProviderLabel, filterImportGames, platformLabel, summarizeImportGames } from '../library-imports'
import { sourceLabel } from '../library-source-names'
import { pluginDisplayName } from '../plugin-presentation.js'
import { romInstallsPending, useRomSources } from '../composables/useRomSources'
import { useCoverSweep } from '../composables/useCoverSweep'
import { readConfigOrNull } from '../config-cache.js'
import { appPayloadForSave, launchAsOptions, sentence } from '../app-launch-as.js'
import {
  CUSTOM_EMULATOR, blankRomSourceForm, romEmulatorId, romEmulatorInstallFailure, romEmulatorInstallState, romSourceCountLabel,
  romSourceInstallLabel, romSourcePayload, romSourceReady, romSourceStatus, validateRomSourceForm
} from '../rom-sources'

const EpicSetupChecklist = defineAsyncComponent(() => import('../components/EpicSetupChecklist.vue'))
const { toast: showToast } = useToast()
const {
  scanning: gameScanning, importing: gameImporting, switching: gameSwitching,
  steamGames, lutrisGames, heroicGames, emulatorGames, epicGames, epicWarnings, librarySources,
  error: gameScanError, importedGames,
  scan: scanLibraryGames, importSelected, switchEpicProvider, toggleAll: gameToggleAll
} = useGameScanner()
function metadataText(value) { return Array.isArray(value) ? value.join(', ') : typeof value === 'string' ? value : '' }
function metadataList(value) { return [...new Set(value.split(',').map(item => item.trim()).filter(Boolean))] }
function suggestedField(key) { return metadataText(editForm.value?.catalog_metadata?.[key]?.value) }
const historyApp = ref(null)
async function closeHistory() {
  const uuid = historyApp.value.uuid
  historyApp.value = null
  await nextTick()
  const target = gameUuid.value ? document.querySelector('[data-game-page-history]')
    : document.querySelector('[data-library-more="' + CSS.escape(uuid) + '"] > summary')
  target?.focus()
}
const mediaApp = ref(null)
const mediaVersions = ref({})
const libraryArtwork = useLibraryArtwork()
// The artwork role to show first when the player returns from saving a SteamGridDB key.
const mediaInitialRole = ref('')
function openMedia(app) {
  if (!app.uuid || draggingApp.value !== -1) return
  mediaApp.value = app
}
const CARD_CONTROLS = 'a,button,input,select,label,details,summary,[role="button"]'
// A game's page: what it is, Launch, and everything else the player can do with it. It has its own address,
// /apps?game=<uuid>, so it can be bookmarked and browser Back, Forward and reload work. The collection stays
// mounted underneath, so Back returns to the same card with the filters, selection and scroll position.
const router = inject(routerKey, null)
const gameUuid = ref('')
const gameApp = computed(() => gameUuid.value ? publishedApps.value.find(app => app.uuid === gameUuid.value) || null : null)
let gameScroll = 0
let gamePushed = false
let returnToGame = ''
// A game page Mission Control's shelf opened (its history entry came from "/"): Back returns there,
// to the same poster, instead of to the collection.
const gameFromMission = ref(false)
const cameFromMission = () => window.history.state?.back === '/'
function openGame(app, { push = true } = {}) {
  if (!app?.uuid || draggingApp.value !== -1) return
  for (const menu of document.querySelectorAll('details[data-library-more][open]')) menu.open = false
  if (!gameUuid.value) gameScroll = document.querySelector('main')?.scrollTop || 0
  bulkOpen.value = false
  gameFromMission.value = !push && cameFromMission()
  gameUuid.value = app.uuid
  scrollEditorToTop()
  if (push && router && props.gameTarget !== app.uuid) {
    gamePushed = true
    router.push({ path: '/apps', query: { game: app.uuid } })
  }
}
function openCardGame(event, app, shelf = false) {
  if (event.defaultPrevented || event.target.closest(CARD_CONTROLS)) return
  openGameFromCard(app, shelf)
}
// Where the open game came from: its Jump Back In cover or its collection card. Back returns there.
let gameOpener = null
// One short move of the cover between its card and the game page, where the browser has view
// transitions and the player allows motion. Under reduced motion, or without support, the change is
// immediate. Only one element carries the shared name at a time: the card's cover on the way in is
// named just for the snapshot, and on the way back only after the collection is shown again.
function coverTransition(uuid, update, direction, shelf = false) {
  const motion = typeof window.matchMedia === 'function' && !window.matchMedia('(prefers-reduced-motion: reduce)').matches
  if (!motion || typeof document.startViewTransition !== 'function') return update()
  const cardCover = () => document.querySelector(shelf
    ? '[data-quick-launch-app="' + selectorValue(uuid) + '"] .library-shelf-cover'
    : '[data-library-uuid="' + selectorValue(uuid) + '"] .library-item-poster')
  let named = direction === 'open' ? cardCover() : null
  if (named) named.style.viewTransitionName = 'library-game-cover'
  const transition = document.startViewTransition(async () => {
    if (named) { named.style.viewTransitionName = ''; named = null }
    await update()
    await nextTick()
    if (direction === 'close') {
      named = cardCover()
      if (named) named.style.viewTransitionName = 'library-game-cover'
    }
  })
  transition.finished.finally(() => { if (named) named.style.viewTransitionName = '' })
  return transition.updateCallbackDone.catch(() => {})
}
function openGameFromCard(app, shelf = false) {
  if (!app?.uuid) return
  gameOpener = { uuid: app.uuid, shelf }
  return coverTransition(app.uuid, () => openGame(app), 'open', shelf)
}
// An attribute value for a selector; UUIDs need no escaping, but nothing else should break the query.
const selectorValue = value => (globalThis.CSS?.escape ? globalThis.CSS.escape(value) : String(value).replace(/["\\]/g, '\\$&'))
// Back on the collection: the same card, shown even if a filter or the rendered window had hidden it.
async function revealCard(uuid, restoreScroll) {
  // Opened from Jump Back In: back to that cover's title, leaving the collection's filters alone.
  const fromShelf = Boolean(uuid) && gameOpener?.uuid === uuid && gameOpener.shelf
  gameOpener = null
  const shelfOpen = () => fromShelf ? document.querySelector('[data-quick-open="' + selectorValue(uuid) + '"]') : null
  if (!shelfOpen()) {
    if (uuid && !visibleApps.value.some(app => app.uuid === uuid) && publishedApps.value.some(app => app.uuid === uuid)) clearLibraryFilters()
    const position = visibleApps.value.findIndex(app => app.uuid === uuid)
    if (position >= renderedCount.value) libraryWindow.value = position + 1
  }
  await nextTick()
  if (restoreScroll) document.querySelector('main')?.scrollTo?.({ top: gameScroll, left: 0 })
  const card = shelfOpen() || document.querySelector('[data-library-open="' + selectorValue(uuid) + '"]')
    || document.querySelector('[data-quick-launch-app="' + selectorValue(uuid) + '"] a, [data-quick-launch-app="' + selectorValue(uuid) + '"] button')
  card?.focus({ preventScroll: restoreScroll })
  if (!restoreScroll) card?.scrollIntoView?.({ block: 'center' })
}
async function closeGame() {
  if (gameFromMission.value && router && cameFromMission()) {
    router.back()
    return
  }
  const uuid = gameUuid.value
  const pushed = gamePushed
  const shelf = gameOpener?.uuid === uuid && gameOpener.shelf
  return coverTransition(uuid, async () => {
    gameUuid.value = ''
    gamePushed = false
    if (router && props.gameTarget) {
      // Opened from a card: step back in history. Opened from a link: leave the game's address behind.
      if (pushed && window.history.state?.back) router.back()
      else router.replace({ path: '/apps' })
    }
    await revealCard(uuid, pushed)
  }, 'close', shelf)
}
// The address decides which game page shows: Back and Forward, a reload or a shared link.
function syncGameRoute() {
  const target = props.gameTarget
  if (!target) {
    if (gameUuid.value && router && !returnToGame) {
      const uuid = gameUuid.value
      const pushed = gamePushed
      gameUuid.value = ''
      gamePushed = false
      revealCard(uuid, pushed)
    }
    return
  }
  // A plain ?media= link for another game keeps its own behavior, and an open editor stays open.
  if ((props.mediaTarget && props.mediaTarget !== target) || showEditForm.value || returnToGame) return
  if (gameUuid.value === target) return
  const app = publishedApps.value.find(entry => entry.uuid === target)
  if (app) openGame(app, { push: false })
}
// Edit from the game page returns to it after Save or Cancel, if the game is still saved.
function editFromGame() {
  const app = gameApp.value
  if (!app) return
  returnToGame = app.uuid
  gameUuid.value = ''
  editApp(app)
}
// While selecting, a click anywhere else on a game's card selects it, the way its checkbox does.
function toggleCardSelection(event, app) {
  if (event.defaultPrevented || event.target.closest(CARD_CONTROLS)) return
  toggleSelected(app.uuid, !selectedSet.value.has(app.uuid))
}
async function closeMedia() {
  const id = mediaApp.value.uuid
  mediaApp.value = null
  mediaInitialRole.value = ''
  await nextTick()
  // Restore focus to the game page or the collection card that opened the editor.
  if (gameUuid.value) {
    if (router && props.gameTarget && props.mediaTarget) router.replace({ path: '/apps', query: { game: props.gameTarget } })
    document.querySelector('[data-game-page-artwork]')?.focus()
    return
  }
  document.querySelector('[data-library-open="' + selectorValue(id) + '"]')?.focus()
}
function mediaSaved({ uuid, role, field, revision }) {
  if (role) rememberMediaRevision(uuid, revision)
  if (role) notifyArtworkChanged()
  if (field || role) loadApps()
}
function rememberMediaRevision(uuid, revision) {
  if (uuid && revision && revision !== mediaVersions.value[uuid]) {
    mediaVersions.value = { ...mediaVersions.value, [uuid]: revision }
  }
}
function artRevision(app) {
  return [libraryArtwork.revision(app.uuid), mediaVersions.value[app.uuid]].filter(Boolean).join('-')
}
const batchReview = ref(false)
const scanGames = scanLibraryGames
async function openBatchReview() {
  batchReview.value = true
  await scanGames()
}
function libraryPoster(app) {
  return libraryArtwork.poster(app, artRevision(app))
}
const props = defineProps({ emulatorManagement: Boolean, setupIntent: String, libraryImport: String, setupSource: String, setupTarget: String, artworkSource: String, mediaTarget: String, mediaRole: String, libraryGroup: String, gameTarget: String, libraryView: String, findSource: String })
// Library's Add a Source opens the Marketplace on game sources; its Review Games link returns here.
const addSourceRoute = { path: '/plugins', query: { filter: 'source', from: 'library' } }
// Both review routes show only the named source, and only while it is connected with access.
const reviewingSource = computed(() => props.setupIntent === 'review' || props.libraryImport === 'review')
const sourceReview = ref(null)
const setupAppsRead = ref(false), setupDesktopAllowed = ref(true)
const selectedSetupDesktop = computed(() => props.setupIntent === 'desktop' && setupDesktopAllowed.value ? apps.value.find(app => app.uuid === props.setupTarget && isPublishedDesktop(app)) : null)
const showImport = ref(false)
const showImportReview = ref(false)
const importWithCovers = ref(false)
const importTab = ref('steam')
const importSearch = ref('')
const importStatus = ref('new')
const {
  presets: romPresets, sources: romSources, saving: romSourceSaving,
  error: romSourceRequestError, load: loadRomSources, add: addRomSource, remove: removeRomSourceById,
  installRequests: romInstallRequests, install: installRomEmulatorById, onInstallFinished: onRomEmulatorInstallFinished
} = useRomSources()
// Flatpak's own reason when it gave one, else the console's.
function romInstallFailure(entry) {
  return romEmulatorInstallFailure(entry, i18n.t('apps.flathub_install_failed'))
}
const showRomSourceForm = ref(false)
const romSourceFormError = ref('')
const romSourceForm = ref(blankRomSourceForm())
const romSourceIsCustom = computed(() => romSourceForm.value.emulator === CUSTOM_EMULATOR)
const selectedRomPreset = computed(() => romPresets.value.find((preset) => preset.id === romSourceForm.value.emulator) || null)
// An emulator file typed into the form wins over a Flatpak, so no install is offered then.
const selectedRomPresetInstall = computed(() => (
  selectedRomPreset.value ? romEmulatorInstallState({ ...selectedRomPreset.value, launcher: romSourceForm.value.launcher }) : ''
))
const romSourceReadyCount = computed(() => romSourceCards.value.filter((source) => romSourceReady(source)).length)
const romSourceError = computed(() => romSourceFormError.value || romSourceRequestError.value || '')
// The registered folders, with what the last scan learned about each (games found, warnings).
// Where the emulator is and its install job come from the folder list, which is read
// again while an install runs; the scan's copy of them is only as new as the last scan.
const romSourceCards = computed(() => romSources.value.map((source) => {
  const scanned = librarySources.value.find((entry) => entry.id === source.id)
  return scanned ? { ...source, ...scanned, install: source.install, installable: source.installable, install_job: source.install_job } : source
}))

function openRomSourceForm() {
  romSourceFormError.value = ''
  romSourceForm.value = blankRomSourceForm(romPresets.value)
  showRomSourceForm.value = true
}

function closeRomSourceForm() {
  showRomSourceForm.value = false
  romSourceFormError.value = ''
}

async function submitRomSource() {
  romSourceFormError.value = validateRomSourceForm(romSourceForm.value, romPresets.value)
  if (romSourceFormError.value) return
  if (!(await addRomSource(romSourcePayload(romSourceForm.value)))) return
  closeRomSourceForm()
  showToast('ROM folder added', 'success')
  await scanGames()
}

async function installRomEmulator(entry) {
  const emulator = romEmulatorId(entry)
  if (await installRomEmulatorById(emulator)) {
    showToast(i18n.t('apps.flathub_install_started', { name: entry.label || emulator }), 'info')
  }
}

onRomEmulatorInstallFinished(({ job }) => {
  if (job?.state === 'installed') {
    showToast(job.message || i18n.t('apps.flathub_installed'), 'success')
    // Rescan so each folder shows what the emulator still needs, such as Eden's keys.
    scanGames()
    return
  }
  showToast(job?.message || i18n.t('apps.flathub_install_failed'), 'error', 8000)
})

async function removeRomSource(source) {
  if (!(await removeRomSourceById(source.id))) return
  showToast('ROM folder removed', 'success')
  await scanGames()
}

watch(showImport, open => {
  if (open && !reviewingSource.value) loadRomSources()
  else batchReview.value = false
})
// An install that was running when the player left the page is read again at once, so its
// finish is reported now rather than the next time Import Games opens.
if (romInstallsPending()) loadRomSources()
async function doImport() {
  const addCovers = importWithCovers.value
  const count = await importSelected()
  if (count > 0) {
    showToast(`Imported ${count} game${count > 1 ? 's' : ''}`, 'success')
    showImportReview.value = true
    await loadApps()
    // The staged import creates every game it returns; its receipt names each one by UUID.
    rememberImport(importedGames.value.map(game => ({ uuid: game.uuid, isNew: true })))
    if (lastImportIds.value.length) {
      await nextTick()
      lastImportPanel.value?.focus({ preventScroll: true })
      lastImportPanel.value?.scrollIntoView?.({ block: 'nearest' })
    }
    if (addCovers && importedGames.value.length) {
      const uuids = importedGames.value.map((game) => game.uuid).filter(Boolean)
      showSweepReview.value = true
      await coverSweep.start({ uuids, automaticApply: true })
    }
  }
}
const i18n = inject('i18n')

const newAppTemplate = {
  "name": "New App",
  "output": "",
  "cmd": "",
  "exclude-global-prep-cmd": false,
  "exclude-global-state-cmd": false,
  "elevated": false,
  "auto-detach": true,
  "wait-all": true,
  "exit-timeout": 5,
  "prep-cmd": [],
  "state-cmd": [],
  "detached": [],
  "image-path": "",
  "scale-factor": 100,
  "use-app-identity": false,
  "per-client-app-identity": false,
  "allow-client-commands": true,
  // Written explicitly so every entry records its choice. The apps.json
  // migrations infer mirroring for a keyless entry that looks like the legacy
  // bundled Desktop, and one already had to run twice.
  "launch-as": "host_default",
  "close-desktop-steam-for-private": false,
  "desktop-steam-lifetime": "inherit",
  "terminate-on-pause": false,
  "gamepad": "",
  "game-category": ""
}

// Template ref
const coverFinderWrapper = ref(null)
const showTweaks = ref(false)
const editEnvVars = ref([])

// Reactive state
const apps = ref([])
// Entries whose automatic artwork lookup is off, from GET /api/apps.
const artworkLookupOff = ref(new Set())
const showEditForm = ref(false)
const actionDisabled = ref(false)
const pendingStopAppUuid = ref("")
const editForm = ref(null)
const editedRomFolder = computed(() => romSourceCards.value.find(source => source.id === editForm.value?.['rom-folder']))
// Find Cover asks the host, which runs Nova's SteamGridDB search and serves the
// previews itself: the console's CSP loads no images from anywhere else.
const coverSearching = ref(false)
const coverFinderBusy = ref(false)
const coverFinderOpen = ref(false)
const coverCandidates = ref([])
const coverQuery = ref("")
const coverSearchedQuery = ref("")
const coverError = ref("")
const coverErrorCode = ref("")
const coverNeedsKey = computed(() => ['steamgriddb_key_missing', 'steamgriddb_unauthorized'].includes(coverErrorCode.value))
// A game picked from the matches lists its posters, as Nova's Artwork Studio does. Its search
// poster stands in when the list comes back empty or fails, so there is always one to pick.
const coverGame = ref(null)
const coverChoices = ref([])
const coverChoicesLoading = ref(false)
const coverPosters = computed(() => {
  if (coverChoices.value.length) return coverChoices.value
  return coverGame.value ? [coverGame.value] : []
})
let coverChoicesSequence = 0
let coverPickSequence = 0
// Launcher entries such as Heroic and Lutris start through a detached command.
const editHasLaunchCommand = computed(() => hasLaunchCommand(editForm.value))
let coverSearchUuid = ""
let coverSearchSequence = 0
const platform = ref("")
const launchAsCatalog = ref(null)
const hostDefaultLabel = ref("")
const launchAsChoices = computed(() => launchAsOptions(launchAsCatalog.value,
  hostDefaultLabel.value ? i18n.t('apps.launch_as_host_default_now', { mode: hostDefaultLabel.value }) : i18n.t('apps.launch_as_host_default')))
const editedLaunchAs = computed(() => launchAsChoice(editForm.value))
const unknownLaunchAs = computed(() => editForm.value && !editedLaunchAs.value)

function launchAsChoice(entry) {
  return launchAsChoices.value.find((choice) => choice.id === entry?.['launch-as'])
}
function launchAsPinned(entry) {
  return platform.value === 'linux' && typeof entry?.['launch-as'] === 'string' && entry['launch-as'] !== 'host_default'
}
function launchAsPill(entry) {
  return i18n.t('apps.launch_as_pill', { mode: launchAsChoice(entry)?.label || entry?.['launch-as'] })
}
const currentApp = ref("")
const currentAppAvailable = ref(false)
const draggingApp = ref(-1)
const hostName = ref("")
// Inside Nova's Host Console the guide link is hidden: Nova opens outside pages in the browser.
const inNova = embeddedClient() === 'nova'
const hostUUID = ref("")
const listReordered = ref(false)
const reorderStatus = ref('')
const librarySearch = ref("")
// The collection view. None of these changes the order paired devices see or any saved game.
const librarySource = ref('all')
const libraryState = ref('all')
const librarySort = ref('client')
const libraryLayout = ref(readLayout())
const libraryWindow = ref(WINDOW_START)
const selecting = ref(false)
const selectedSet = ref(new Set())
// The games the last finished import saved, from the host's receipts. isNew is known only where the
// receipt says so: confirm-import and the staged import create games; link and platform saves do not.
const lastImportIds = ref([])
const lastImportNewIds = ref([])
// Saved games without a current poster, when the host reports them; null means unknown.
const missingArtSet = libraryArtwork.missingPosters
const arranging = ref(false)
let arrangeSnapshot = null
const arrangeHeading = ref(null)
const sourceFilter = ref(null)
const lastImportPanel = ref(null)
// Phones get the filters behind one disclosure so the first games show on the first screen.
const phoneQuery = typeof window !== 'undefined' && typeof window.matchMedia === 'function' ? window.matchMedia('(max-width: 40rem)') : null
const isPhone = ref(Boolean(phoneQuery?.matches))
const filtersPanel = ref(null)
const filterDisclosure = ref(null)
const filtersOpen = computed({
  get: () => filterDisclosure.value ?? !isPhone.value,
  set: open => { filterDisclosure.value = open },
})
function onPhoneChange(event) {
  if (event.matches && filtersPanel.value?.contains(document.activeElement)) filtersOpen.value = true
  isPhone.value = event.matches
}
onMounted(() => phoneQuery?.addEventListener?.('change', onPhoneChange))
onBeforeUnmount(() => phoneQuery?.removeEventListener?.('change', onPhoneChange))
const viewOpen = ref(false)
// Add games: open for a Library with no games yet, folded behind its button once there are some.
const addOpen = ref(false)
const addToggle = ref(null)
const sourcesHeading = ref(null)
const emulatorManagementRoute = computed(() => ({ path: '/apps', query: { ...router?.currentRoute?.value?.query, view: 'emulators' } }))
let reviewAfterSources = false
function leaveSources(review = false) {
  if (!router) return
  reviewAfterSources = review
  const query = { ...router.currentRoute.value.query }
  delete query.view
  const destination = { path: '/apps', query }
  if (window.history.state?.back === router.resolve(destination).fullPath) router.back()
  else router.replace(destination)
}
watch(() => props.emulatorManagement, async (open, wasOpen) => {
  if (open) {
    await nextTick()
    sourcesHeading.value?.focus()
  } else if (wasOpen) {
    if (reviewAfterSources) {
      reviewAfterSources = false
      await openSourceReview()
    } else if (!props.setupIntent && !props.libraryImport && !props.gameTarget && !props.mediaTarget) {
      addOpen.value = true
      await nextTick()
      document.querySelector('[data-library-open-sources]')?.focus()
    }
  }
}, { immediate: true })
let addOpenedForEmpty = false
// The connected game sources, read when Add games opens, so Review Games can say where its games come from.
const reviewSources = ref(null)
watch(addOpen, async open => {
  if (!open || reviewSources.value) return
  try {
    const sources = await catalogRequest({ action: 'library-sources' })
    reviewSources.value = (Array.isArray(sources?.connected) ? sources.connected : []).map(source => pluginDisplayName(source)).filter(Boolean)
  } catch { reviewSources.value = [] }
})
const reviewChoiceText = computed(() => {
  const names = reviewSources.value || []
  if (!names.length) return 'From sources you have connected.'
  return `From ${names.length < 3 ? names.join(' and ') : `${names.slice(0, 2).join(', ')} and ${names.length - 2} more`}.`
})
// On Sources, Add games returns to Games with its choices open.
async function toggleAdd() {
  if (libraryTab.value === 'sources') {
    await showGames()
    addOpen.value = true
    return
  }
  addOpen.value = !addOpen.value
}
// Review Games opens the connected sources' review here, where its own Review Games reads a source on request.
async function openSourceReview() {
  addOpen.value = false
  showImport.value = true
  await nextTick()
  const heading = document.getElementById('import-source-heading')
  heading?.setAttribute('tabindex', '-1')
  heading?.scrollIntoView?.({ block: 'start' })
  heading?.focus({ preventScroll: true })
}
async function closeSourceReview() {
  showImport.value = false
  await nextTick()
  ;(addToggle.value?.$el || document.querySelector('[data-library-add]'))?.focus()
}
const bulkOpen = ref(false)
const bulkScope = ref('all')
const bulkSource = ref('')
const bulkVisibleIds = ref([])
let bulkOpener = null

// Jump Back In pins: this browser's, for this host, by game UUID (library-pins.js). Pinning never saves
// the entry or the published order.
const pinnedUuids = ref([])
const pinnedSet = computed(() => new Set(pinnedUuids.value))
const pinStatus = ref('')
watch(hostUUID, host => { pinnedUuids.value = readPins(host) }, { immediate: true })
function onPinStorage(event) {
  if (hostUUID.value && event.key === pinStorageKey(hostUUID.value)) pinnedUuids.value = readPins(hostUUID.value)
}
onMounted(() => window.addEventListener('storage', onPinStorage))
onBeforeUnmount(() => window.removeEventListener('storage', onPinStorage))
function isPinned(app) { return pinnedSet.value.has(app.uuid) }
function togglePin(app, event) {
  if (!hostUUID.value || !app.uuid) return
  const pin = !isPinned(app)
  pinnedUuids.value = setPinned(hostUUID.value, app.uuid, pin)
  pinStatus.value = pin ? `Pinned ${app.name} to Jump Back In.` : `Unpinned ${app.name} from Jump Back In.`
  closeLibraryMore(event, true)
}

// View in Library from the import review: the game the host saved, found by the UUID it returned, so a
// manual game with the same name is never chosen. Filters that would hide it are cleared first.
const libraryFocusUuid = ref('')
async function viewInLibrary(uuid) {
  if (typeof uuid !== 'string' || !uuid) return
  await loadApps()
  if (!apps.value.some(app => app.uuid === uuid)) {
    showToast('That game is not in the published list. It may be hidden; check Library Visibility.', 'info', 6000)
    return
  }
  if (!visibleApps.value.some(app => app.uuid === uuid)) clearLibraryFilters()
  // The game may sit past the rendered window; grow it to include the game rather than guess a page.
  const position = visibleApps.value.findIndex(app => app.uuid === uuid)
  if (position >= renderedCount.value) libraryWindow.value = position + 1
  libraryFocusUuid.value = uuid
  await nextTick()
  const row = Array.from(document.querySelectorAll('[data-library-uuid]')).find(el => el.dataset.libraryUuid === uuid)
  row?.scrollIntoView?.({ block: 'center' })
  row?.focus({ preventScroll: true })
}

// Games and Sources (#758). Sources has its own address, /apps?view=sources, and mounts only while shown, so each
// visit reads the catalog again. Games stays mounted behind it, and its place is also written into its own
// history entry before Sources opens, so Back restores it after a trip through the Marketplace as well.
const libraryTab = computed(() => props.libraryView === 'sources' ? 'sources' : 'games')
const sourcesView = ref(null)
const libraryMain = () => document.getElementById('polaris-main') || document.querySelector('main')
let gamesFocus = null, gamesPlaceMemory = null, gamesPlaceRead = false
function noteGamesFocus(event) { gamesFocus = event.target }
// A keyboard press on the tabs comes back to the Games tab; otherwise to the last control used in Games.
function gamesPlace(fromTabs) {
  const anchor = fromTabs ? '#library-tab-games' : gamesFocus?.isConnected ? focusSelector(gamesFocus) : ''
  return { search: librarySearch.value, source: librarySource.value, state: libraryState.value, sort: librarySort.value, layout: libraryLayout.value,
    selecting: selecting.value, selected: selectedIdsList.value, window: libraryWindow.value, filters: filtersOpen.value, scroll: libraryMain()?.scrollTop || 0, focus: anchor }
}
async function selectView(id, event) {
  if (id === libraryTab.value) return
  if (id === 'sources') await openSources(event)
  else await showGames()
}
async function openSources(event, { focusHeading = false } = {}) {
  if (libraryTab.value === 'games') {
    gamesPlaceMemory = gamesPlace(event?.detail === 0 && !!event?.currentTarget?.closest?.('[role="tablist"]'))
    saveGamesPlace(gamesPlaceMemory)
  }
  addOpen.value = false
  if (router) await router.push({ path: '/apps', query: { view: 'sources' } })
  if (!focusHeading) return
  await nextTick()
  sourcesView.value?.focusHeading()
}
async function showGames() {
  if (router) await router.push({ path: '/apps' })
}
// Games' place comes back from its history entry (after the Library was unmounted) or from this visit. Filters
// and selection are applied from the saved entry only; games the host no longer lists are left out. Scroll and
// focus wait for the games to draw, unless the player scrolls, types or clicks first. Reaching the tabs usually
// scrolls the page up, so the last control used in Games is the anchor: the saved scroll is kept when that
// control is in view there, and otherwise the control is brought into view.
async function restoreGamesPlace() {
  const saved = readGamesPlace()
  const place = saved || gamesPlaceMemory
  if (!place) return
  if (saved) {
    const known = new Set(publishedApps.value.map(app => app.uuid))
    librarySearch.value = saved.search
    librarySource.value = saved.source
    libraryState.value = saved.state
    if (saved.sort) librarySort.value = saved.sort
    if (saved.layout) libraryLayout.value = saved.layout
    selectedSet.value = new Set(saved.selected.filter(uuid => known.has(uuid)))
    selecting.value = saved.selecting
    filtersOpen.value = saved.filters
    if (saved.window) libraryWindow.value = Math.max(libraryWindow.value, saved.window)
  }
  let moved = false
  const stop = () => { moved = true }
  const events = ['wheel', 'touchstart', 'keydown', 'pointerdown']
  for (const type of events) window.addEventListener(type, stop, { capture: true, passive: true, once: true })
  const started = Date.now()
  await nextTick()
  await new Promise(resolve => {
    const step = () => {
      const main = libraryMain()
      const target = place.focus ? document.querySelector(place.focus) : null
      const tall = !main || main.scrollHeight - main.clientHeight >= place.scroll
      if (!moved && ((tall && (target || !place.focus)) || Date.now() - started > 1500)) {
        if (main) main.scrollTop = place.scroll
        if (target && main && !inView(target, main)) target.scrollIntoView?.({ block: 'center' })
        const active = document.activeElement
        if (!active || active === document.body || active === main || !active.isConnected) (target || document.getElementById('library-tab-games'))?.focus({ preventScroll: true })
        return resolve()
      }
      if (moved) return resolve()
      requestAnimationFrame(step)
    }
    requestAnimationFrame(step)
  })
  for (const type of events) window.removeEventListener(type, stop, { capture: true })
}
function inView(el, main) {
  const box = el.getBoundingClientRect(), frame = main.getBoundingClientRect()
  return box.bottom > frame.top && box.top < frame.bottom
}
watch(libraryTab, async tab => {
  if (tab === 'sources') {
    await nextTick()
    const main = libraryMain()
    if (main) main.scrollTop = 0
    return
  }
  if (!setupAppsRead.value) return
  await restoreGamesPlace()
})
// View in Library from a source's review: Games, at the saved game.
async function viewFromSources(uuid) {
  gamesPlaceMemory = null
  await showGames()
  await viewInLibrary(uuid)
}

const publishedApps = computed(() => apps.value.filter((app) => app.uuid))
const presetPlatform = id => romPresets.value.find(preset => preset.id === id)?.platform || ''
const gameSourceOf = app => gameSource(app, presetPlatform)
// Each well-known source keeps the colour its badge had; any other source reads in the default text colour.
const SOURCE_TONES = { steam: 'text-info', lutris: 'text-warning', heroic: 'text-accent-bright', 'rom-folders': 'text-success', epic_launcher: 'text-ice' }
const sourceTone = key => SOURCE_TONES[key] || ''
const lastImportSet = computed(() => new Set(lastImportIds.value))
const collectionRows = computed(() => collectionView(apps.value, {
  query: librarySearch.value, source: librarySource.value, state: libraryState.value, sort: librarySort.value,
  currentApp: currentApp.value, pinned: pinnedSet.value, lastImport: lastImportSet.value, missingArt: missingArtSet.value,
}, presetPlatform))
const visibleApps = computed(() => collectionRows.value.map(row => row.app))
const visibleIds = computed(() => visibleApps.value.map(app => app.uuid))
const renderedCount = computed(() => windowFor(collectionRows.value.length, libraryWindow.value))
// Group totals count every matching game, not only the rendered ones.
const renderedGroups = computed(() => {
  const totals = new Map(groupRows(collectionRows.value, librarySort.value).map(group => [group.key, group.rows.length]))
  return groupRows(collectionRows.value.slice(0, renderedCount.value), librarySort.value)
    .map(group => ({ ...group, total: totals.get(group.key) || group.rows.length }))
})
const sourceFacetList = computed(() => sourceFacets(apps.value, presetPlatform))
const quickLaunchRailApps = computed(() => jumpBackIn(apps.value, { currentApp: currentApp.value, pinned: pinnedSet.value }))
const appCount = computed(() => publishedApps.value.length)
const libraryViewFiltered = computed(() => Boolean(librarySearch.value.trim()) || librarySource.value !== 'all' || libraryState.value !== 'all')
// What needs attention, as filters with real counts. A filter the player chose stays visible at zero.
const stateFacets = computed(() => {
  const count = state => collectionView(apps.value, { state, currentApp: currentApp.value, pinned: pinnedSet.value,
    lastImport: lastImportSet.value, missingArt: missingArtSet.value }).length
  return [
    { key: 'all', label: 'All Games', count: appCount.value },
    ...(missingArtSet.value ? [{ key: 'missing-art', label: 'Missing Artwork', count: count('missing-art') }] : []),
    ...(lastImportIds.value.length ? [{ key: 'last-import', label: 'Last Import', count: count('last-import') }] : []),
    { key: 'running', label: 'Running', count: count('running') },
    { key: 'pinned', label: 'Pinned', count: count('pinned') },
    { key: 'recent', label: 'Recently Played', count: count('recent') },
    { key: 'needs-fix', label: 'Needs Fix', count: count('needs-fix') },
  ].filter(facet => facet.key === 'all' || facet.count > 0 || facet.key === libraryState.value)
})
const plural = (count, word) => `${count} ${word}${count === 1 ? '' : 's'}`
const collectionSummary = computed(() => {
  if (!appCount.value) return 'Import games from a source or add one yourself.'
  const parts = [plural(appCount.value, 'game'), plural(sourceFacetList.value.length, 'source')]
  if (currentApp.value && apps.value.some(app => app.uuid === currentApp.value)) parts.push('1 running')
  const missing = missingArtSet.value ? publishedApps.value.filter(app => missingArtSet.value.has(app.uuid)).length : 0
  if (missing) parts.push(`${missing} missing artwork`)
  return parts.join(' · ')
})
const libraryFilterActive = computed(() => librarySource.value !== 'all' || libraryState.value !== 'all')
// What the Filters button says is applied, so an active filter is never hidden.
const activeFilterSummary = computed(() => {
  const parts = []
  if (librarySource.value !== 'all') parts.push(sourceFacetList.value.find(facet => facet.key === librarySource.value)?.label || librarySource.value)
  if (libraryState.value !== 'all') parts.push(stateFacets.value.find(facet => facet.key === libraryState.value)?.label || libraryState.value)
  return parts.length ? parts.join(' · ') : 'All Games'
})
const resultsStatus = computed(() => libraryViewFiltered.value ? `Showing ${visibleApps.value.length} of ${plural(appCount.value, 'game')}.` : '')
const selectedIdsList = computed(() => publishedApps.value.map(app => app.uuid).filter(uuid => selectedSet.value.has(uuid)))
const selectedCount = computed(() => selectedIdsList.value.length)
const defaultBulkScope = computed(() => selectedCount.value ? 'selected' : lastImportIds.value.length ? 'last'
  : libraryViewFiltered.value ? 'filtered' : 'all')
const lastImportTitle = computed(() => `${plural(lastImportIds.value.length, 'Game')} Imported`)
const lastImportCopy = computed(() => {
  const total = lastImportIds.value.length, fresh = lastImportNewIds.value.length, owned = total - fresh
  if (!owned) return `${total === 1 ? 'It is' : 'They are'} new in your Library. Add artwork and details to ${total === 1 ? 'it' : 'them'} together.`
  if (!fresh) return `${total === 1 ? 'It was' : 'They were'} already in your Library and ${total === 1 ? 'is' : 'are'} now linked to the source.`
  return `${fresh} new, ${owned} already in your Library and now linked to the source.`
})
const savedEditUuid = computed(() => {
  const uuid = editForm.value?.uuid
  return typeof uuid === 'string' && COVER_UUID.test(uuid) && apps.value.some(app => app.uuid === uuid) ? uuid : ''
})
const importPools = computed(() => ({
  steam: steamGames.value,
  lutris: lutrisGames.value,
  heroic: heroicGames.value,
  emulator: emulatorGames.value,
  epic: epicGames.value,
}))
const importSources = computed(() => ([
  {
    key: 'steam',
    label: 'Steam',
    ...summarizeImportGames(steamGames.value),
    activeClass: 'border-ice/30 bg-ice/10 text-ice',
  },
  {
    key: 'lutris',
    label: 'Lutris',
    ...summarizeImportGames(lutrisGames.value),
    activeClass: 'border-warning/30 bg-warning/10 text-warning',
  },
  {
    key: 'heroic',
    label: 'Heroic',
    ...summarizeImportGames(heroicGames.value),
    activeClass: 'border-accent/30 bg-accent/10 text-accent-bright',
  },
  {
    key: 'emulator',
    label: 'ROM Folders',
    ...summarizeImportGames(emulatorGames.value),
    activeClass: 'border-success/30 bg-success/10 text-success',
  },
  {
    key: 'epic',
    label: 'Epic (Preview)',
    ...summarizeImportGames(epicGames.value),
    activeClass: 'border-ice/30 bg-ice/10 text-ice',
  },
]).filter((source) => importPools.value[source.key]?.length > 0))
const hasImportSources = computed(() => importSources.value.length > 0)
const allImportGames = computed(() => [...steamGames.value, ...lutrisGames.value, ...heroicGames.value, ...emulatorGames.value, ...epicGames.value])
const availableImportCount = computed(() => allImportGames.value.filter((game) => !game.already_imported).length)
const selectedImportCount = computed(() => allImportGames.value.filter((game) => game.selected && !game.already_imported).length)
const importedImportCount = computed(() => allImportGames.value.filter((game) => game.already_imported).length)
const stagedImportSources = computed(() => importSources.value.filter((source) => source.selected > 0))
const reviewImportGames = computed(() => allImportGames.value.filter((game) => game.selected || game.already_imported))
const stagedImportSummaryTitle = computed(() => {
  if (selectedImportCount.value === 0) return 'No games staged'
  return `${selectedImportCount.value} game${selectedImportCount.value === 1 ? '' : 's'} staged`
})
const stagedImportSummaryCopy = computed(() => {
  if (selectedImportCount.value === 0 && importedImportCount.value > 0) return 'Nothing queued. Already-imported entries remain visible in review so you can confirm state.'
  if (selectedImportCount.value === 0) return 'Select candidates from any source to build one import queue.'
  return 'Review the cross-source queue, remove anything you do not want, then import everything in one pass.'
})
const activeImportSource = computed(() => importSources.value.find((source) => source.key === importTab.value) || importSources.value[0] || null)
const activeImportSourceKey = computed(() => activeImportSource.value?.key || importTab.value)
const activeImportGames = computed(() => importPools.value[activeImportSourceKey.value] || [])
const activeImportSummary = computed(() => summarizeImportGames(activeImportGames.value))
const activeImportSelectedCount = computed(() => activeImportSummary.value.selected)
const editorCommandKinds = { prep: 'Prep', state: 'State' }
const importSelectedButtonLabel = computed(() => selectedImportCount.value > 0 ? `Import ${selectedImportCount.value} Staged Game${selectedImportCount.value === 1 ? '' : 's'}` : 'Import Staged Games')
const visibleImportGames = computed(() => filterImportGames(activeImportGames.value, {
  query: importSearch.value,
  status: importStatus.value,
}))
const visibleImportSelectableCount = computed(() => visibleImportGames.value.filter((game) => !game.already_imported).length)
const importStatusFilters = computed(() => ([
  { key: 'new', label: 'New', count: activeImportSummary.value.available },
  { key: 'selected', label: 'Selected', count: activeImportSummary.value.selected },
  { key: 'imported', label: 'Imported', count: activeImportSummary.value.imported },
  { key: 'all', label: 'All', count: activeImportSummary.value.total },
]).filter((filter) => filter.key === 'new' || filter.key === 'all' || filter.count > 0))
const importViewFiltered = computed(() => Boolean(importSearch.value.trim()) || importStatus.value !== 'new')
const canSaveEdit = computed(() => Boolean(editForm.value?.name?.trim()))
const canExportEdit = computed(() => Boolean(editForm.value?.uuid))


function formatCategory(category = '') {
  return String(category || '').replaceAll('_', ' ')
}


function quickLaunchDetails(app) {
  return launchPriorityDetails(app, { currentApp: currentApp.value, pinned: pinnedSet.value })
}

// One word for why a game is on the shelf, or what it needs: the status line under its cover.
function quickLaunchState(app) {
  if (!currentAppAvailable.value) return 'checking'
  const details = quickLaunchDetails(app)
  if (details.running) return 'live'
  if (!details.launchReady) return 'fix'
  if (details.pinned) return 'pinned'
  if (details.favorite) return 'favorite'
  return 'recent'
}
const QUICK_REASONS = { checking: 'Checking Status', live: 'Live', fix: 'Needs Fix', pinned: 'Pinned', favorite: 'Favorite', recent: 'Recent' }
function quickLaunchReason(app) { return QUICK_REASONS[quickLaunchState(app)] }
// The source after the reason: shown beside it on wider screens; on a phone it is read out and shown on
// hover, and the game's page names it in full.
function quickLaunchSource(app) {
  const launcher = LAUNCHER_SHORTCUTS[gameSourceOf(app).launcher]
  if (launcher) return `${launcher.name} Launcher Shortcut`
  return app.source && app.source !== 'manual' ? sourceLabel(app.source) : ''
}
function quickLaunchMeta(app) { return [quickLaunchReason(app), quickLaunchSource(app)].filter(Boolean).join(' · ') }
// The same accessible name as the collection card's Play.
function quickLaunchLabel(app) { return cardLaunchLabel({ app, source: gameSourceOf(app) }) }

function importSourceChip(game) {
  return game.emulator_label || epicProviderLabel(game.provider) || sourceLabel(game.source)
}

function importGameKey(game) {
  // Official Epic entries have no appid/slug; their exact triple keeps the key unique.
  return game.appid || game.slug || game.rom_path || game.artifact_id || game.item_id || game.name
}

// Explicit, confirmed Epic launch-provider switch from an already-imported candidate.
// Never automatic: a two-step confirm, and the host preserves the existing entry.
const providerSwitchKey = ref('')
function otherEpicProvider(game) {
  return game.provider === 'official' ? 'heroic' : 'official'
}
function epicProviderSwitchLabel(game) {
  return otherEpicProvider(game) === 'official' ? 'Use Epic Launcher' : 'Use Heroic'
}
function canSwitchEpicProvider(game) {
  return game.source === 'epic_launcher' && game.already_imported && Boolean(game.existing_uuid) &&
    Array.isArray(game.providers) && game.providers.includes(otherEpicProvider(game))
}
function beginEpicProviderSwitch(game) { providerSwitchKey.value = importGameKey(game) }
function cancelEpicProviderSwitch() { providerSwitchKey.value = '' }
async function confirmEpicProviderSwitch(game) {
  const ok = await switchEpicProvider(game.existing_uuid, {
    provider: otherEpicProvider(game),
    namespace: game.namespace,
    item_id: game.item_id,
    artifact_id: game.artifact_id,
  })
  if (ok) providerSwitchKey.value = ''
}

function importGameStateLabel(game) {
  if (game.already_imported) return 'Already imported'
  if (game.selected) return 'Staged'
  return 'New'
}

function importGameStateCopy(game) {
  if (game.already_imported) return 'Already in Polaris; it will not be imported again.'
  if (game.selected) return 'Queued for the next import pass.'
  return 'Available to stage from its source list.'
}

function appOrderIndex(app) {
  return apps.value.findIndex((item) => item.uuid === app?.uuid)
}

function clearLibraryFilters() {
  librarySearch.value = ''
  librarySource.value = 'all'
  libraryState.value = 'all'
}

// Collection view controls. Each starts the incremental window again from the top.
watch([librarySearch, librarySource, libraryState, librarySort], () => { libraryWindow.value = WINDOW_START })
function setLibrarySource(key) { librarySource.value = key }
function setLibraryState(key) { libraryState.value = libraryState.value === key && key !== 'all' ? 'all' : key }
function setLayout(layout) {
  libraryLayout.value = layout
  writeLayout(layout)
}
function showMoreGames() { libraryWindow.value = renderedCount.value + WINDOW_STEP }
// Focus stays where the player was: on the first newly shown game for Show More, else on the list.
async function showAllGames() {
  const first = renderedCount.value
  libraryWindow.value = visibleApps.value.length
  await nextTick()
  document.querySelectorAll('[data-library-uuid]')[first]?.querySelector('a,button')?.focus()
}
function gameName(row) { return `${row.app.name || 'Untitled App'} (${sourceText(row.source)})` }
function cardLaunchLabel(row) {
  const launcher = LAUNCHER_SHORTCUTS[row.source.launcher]
  if (!launcher) return `Launch ${row.app.name}`
  return row.source.launcher === 'steam' ? 'Open Steam Big Picture' : `Open ${launcher.name} Launcher`
}
function toggleSelecting() {
  selecting.value = !selecting.value
  if (!selecting.value) selectedSet.value = new Set()
}
function toggleSelected(uuid, checked) {
  const next = new Set(selectedSet.value)
  if (checked) next.add(uuid)
  else next.delete(uuid)
  selectedSet.value = next
}
function selectShown() { selectedSet.value = new Set([...selectedSet.value, ...visibleIds.value]) }
function clearSelection() { selectedSet.value = new Set() }

// The last import, from receipts only. A new import replaces it; Dismiss forgets it.
function rememberImport(saved) {
  const receipt = importReceipt(saved)
  if (!receipt.uuids.length) return
  lastImportIds.value = receipt.uuids
  lastImportNewIds.value = receipt.newIds
}
async function onSourceImported(saved) {
  await loadApps()
  rememberImport(saved)
}
async function showLastImport() {
  librarySearch.value = ''
  librarySource.value = 'all'
  libraryState.value = 'last-import'
  await nextTick()
  document.getElementById('library-collection-heading')?.scrollIntoView?.({ block: 'start' })
}
async function dismissLastImport() {
  lastImportIds.value = []
  lastImportNewIds.value = []
  if (libraryState.value === 'last-import') libraryState.value = 'all'
  await nextTick()
  document.querySelector('[data-library-artwork-open]')?.focus()
}

// Collection-wide artwork and details review. It opens as its own page, like Artwork / Media, and
// returns focus to the control that opened it.
let bulkScroll = 0
const bulkGames = computed(() => publishedApps.value)
function openBulk(scope, source = '', event = null, visible = visibleIds.value) {
  bulkVisibleIds.value = [...visible]
  bulkOpener = event?.currentTarget || (document.activeElement instanceof HTMLElement ? document.activeElement : null)
  bulkScope.value = ['selected', 'last', 'filtered', 'all'].includes(scope) ? scope : 'all'
  bulkSource.value = source || props.artworkSource || ''
  bulkScroll = document.querySelector('main')?.scrollTop || 0
  bulkOpen.value = true
  scrollEditorToTop()
}
async function closeBulk() {
  bulkOpen.value = false
  await nextTick()
  document.querySelector('main')?.scrollTo?.({ top: bulkScroll, left: 0 })
  const target = bulkOpener?.isConnected ? bulkOpener : document.querySelector('[data-library-artwork-open]')
  target?.focus?.({ preventScroll: true })
  bulkOpener = null
}
// The review stays open on its current rows; only the saved games are read again.
function bulkApplied() {
  notifyArtworkChanged()
  return loadApps()
}

// Same-tab scope for a trip to the Marketplace and back (library-collection.js): UUIDs and fixed keys only.
const bulkEntrySource = computed(() => props.gameTarget || props.mediaTarget ? '' : props.artworkSource)
let scopeRead = false
watch([hostUUID, selectedSet, lastImportIds, librarySource, libraryState, librarySort, libraryLayout, bulkOpen, bulkScope], () => {
  if (!hostUUID.value || !scopeRead) return
  if (!bulkOpen.value && !lastImportIds.value.length) { clearScope(hostUUID.value); return }
  writeScope(hostUUID.value, { scope: bulkScope.value, selectedIds: selectedIdsList.value, filteredIds: bulkVisibleIds.value, lastImport: lastImportIds.value,
    lastImportNew: lastImportNewIds.value, filter: { source: librarySource.value, state: libraryState.value },
    sort: librarySort.value, view: libraryLayout.value, bulk: bulkOpen.value })
})
function restoreScope() {
  if (scopeRead || !hostUUID.value) return
  scopeRead = true
  const saved = readScope(hostUUID.value)
  const known = new Set(publishedApps.value.map(app => app.uuid))
  if (saved) {
    lastImportIds.value = saved.lastImport.filter(uuid => known.has(uuid))
    lastImportNewIds.value = saved.lastImportNew.filter(uuid => lastImportIds.value.includes(uuid))
    // The review reopens only on the way back from the Marketplace, which names the provider; a later
    // plain visit to the Library keeps the last import and starts the view fresh.
    if (saved.bulk && bulkEntrySource.value) {
      selectedSet.value = new Set(saved.selectedIds.filter(uuid => known.has(uuid)))
      selecting.value = selectedSet.value.size > 0
      librarySource.value = saved.filter.source
      libraryState.value = saved.filter.state === 'last-import' && !lastImportIds.value.length ? 'all' : saved.filter.state
      librarySort.value = saved.sort
      libraryLayout.value = saved.view
      openBulk(saved.scope, bulkEntrySource.value, null, saved.filteredIds ?? visibleIds.value)
    }
  }
  // Arriving from a Marketplace artwork card opens the review for that provider, unless a game's own
  // Artwork / Media page was asked for, which keeps its saved role.
  if (bulkEntrySource.value && !bulkOpen.value) openBulk(defaultBulkScope.value, bulkEntrySource.value)
  if (props.libraryGroup === 'source') showSourceGroups()
}
watch(bulkEntrySource, source => {
  if (source && scopeRead && !bulkOpen.value) openBulk(defaultBulkScope.value, source)
})
watch(() => props.libraryGroup, group => { if (group === 'source' && scopeRead) showSourceGroups() })
// Library by Source lands here: games grouped under their sources, with the Source filter focused.
async function showSourceGroups() {
  librarySort.value = 'source'
  filtersOpen.value = true
  await nextTick()
  sourceFilter.value?.scrollIntoView?.({ block: 'start' })
  sourceFilter.value?.focus({ preventScroll: true })
}

// Arrange for Devices: the one place that writes the published order. Moves are local until Save Order.
async function startArrange() {
  if (actionDisabled.value || appCount.value < 2) return
  arrangeSnapshot = apps.value.filter(app => app.uuid).map(app => app.uuid)
  listReordered.value = false
  reorderStatus.value = ''
  selecting.value = false
  showImport.value = false
  arranging.value = true
  await nextTick()
  arrangeHeading.value?.focus()
}
async function finishArrange(message) {
  arranging.value = false
  arrangeSnapshot = null
  reorderStatus.value = message
  await nextTick()
  document.querySelector('[data-library-arrange-open]')?.focus()
}
function cancelArrange() {
  if (arrangeSnapshot) {
    const position = new Map(arrangeSnapshot.map((uuid, index) => [uuid, index]))
    apps.value = [...apps.value].sort((a, b) => (position.get(a.uuid) ?? Infinity) - (position.get(b.uuid) ?? Infinity))
  }
  listReordered.value = false
  return finishArrange('Order unchanged.')
}
async function saveArrange() {
  if (!listReordered.value) return finishArrange('Order unchanged.')
  const saved = await saveOrder()
  if (saved) return finishArrange('Order saved for paired devices.')
}
async function moveLibraryAppToEdge(app, edge, event) {
  const direction = edge === 'top' ? -1 : 1
  if (!canMoveLibraryApp(app, direction)) return
  const control = event?.currentTarget
  const updated = apps.value.filter(entry => entry !== app)
  if (edge === 'top') updated.unshift(app)
  else updated.push(app)
  apps.value = updated
  listReordered.value = true
  reorderStatus.value = app.name + ' moved to position ' + (edge === 'top' ? 1 : appCount.value) + ' of ' + appCount.value + '. Save order to apply.'
  await nextTick()
  // The pressed edge button is now disabled; keep focus on this game's row.
  const row = control?.closest('[data-library-app]')
  const next = row?.querySelector('button[data-move-direction]:not(:disabled)')
  next?.focus({ preventScroll: true })
  row?.scrollIntoView?.({ block: 'nearest' })
}

function clearImportFilters() {
  importSearch.value = ''
  importStatus.value = 'new'
}

function selectImportSource(sourceKey) {
  importTab.value = sourceKey
  clearImportFilters()
}

function selectVisibleImportGames(selected) {
  visibleImportGames.value.forEach((game) => {
    if (!game.already_imported) game.selected = selected
  })
}

function clearActiveImportSource() {
  gameToggleAll(false, activeImportSourceKey.value)
}

function clearAllImportStaging() {
  gameToggleAll(false)
}

function unstageImportGame(game) {
  if (!game?.already_imported) game.selected = false
}

function launchHref(app) {
  return artLaunchHref({ hostUuid: hostUUID.value, hostName: hostName.value, app })
}

function scrollEditorToTop() {
  requestAnimationFrame(() => {
    document.querySelector('main')?.scrollTo({ top: 0, left: 0 })
  })
}

// Methods
// Work with canonical published order, never the filtered display or an active drag sentinel.
function canMoveLibraryApp(app, direction) {
  if (!app?.uuid || ![-1, 1].includes(direction) || actionDisabled.value || showEditForm.value ||
      !arranging.value || draggingApp.value >= 0) return false
  const index = appOrderIndex(app)
  return index >= 0 && index + direction >= 0 && index + direction < apps.value.length
}

async function moveLibraryApp(app, direction, event) {
  if (!canMoveLibraryApp(app, direction)) return
  const control = event?.currentTarget
  const index = appOrderIndex(app)
  const updated = [...apps.value]
  ;[updated[index], updated[index + direction]] = [updated[index + direction], updated[index]]
  apps.value = updated
  listReordered.value = true
  reorderStatus.value = app.name + ' moved to position ' + (index + direction + 1) + ' of ' + appCount.value + '. Save order to apply.'
  await nextTick()
  // Moving a keyed DOM node can drop focus even away from an end boundary.
  // Keep it on this app; if the clicked control became disabled, use its neighbor.
  const nextControl = control?.disabled ? control.closest('[data-library-app]')?.querySelector('button[data-move-direction]:not(:disabled)') : control
  nextControl?.focus({ preventScroll: true })
  nextControl?.scrollIntoView?.({ block: 'nearest' })
}

function closeLibraryMore(event, returnFocus = false) {
  const root = event.currentTarget?.closest('.library-view')
  if (!root) return
  const menus = root.querySelectorAll('details[data-library-more][open]')
  for (const menu of menus) {
    menu.open = false
    if (returnFocus && menu.contains(event.target)) menu.querySelector('summary')?.focus()
  }
  if (returnFocus && menus.length) event.preventDefault()
}

function dismissLibraryMore(event) {
  if (!event.target.closest('[data-library-more]')) closeLibraryMore(event)
}

function onLibraryMoreToggle(event) {
  const menu = event.target
  if (!menu.open) return
  for (const other of menu.closest('.library-view')?.querySelectorAll('details[data-library-more][open]') || []) {
    if (other !== menu) other.open = false
  }
}

function onLibraryDragStart(e, app) {
  if (!arranging.value) {
    e.preventDefault()
    return
  }

  const index = appOrderIndex(app)
  if (index < 0) {
    e.preventDefault()
    return
  }

  onDragStart(e, index)
}

function onDragStart(e, idx) {
  if (showEditForm.value) {
    e.preventDefault()
    return
  }
  draggingApp.value = idx
  apps.value.push({})
}

function onDragEnter(e, app) {
  if (draggingApp.value < 0) return
  e.preventDefault()
  e.dataTransfer.dropEffect = "move"
  app.dragover = true
}

function onDragOver(e) {
  if (draggingApp.value < 0) return
  e.preventDefault()
  e.dataTransfer.dropEffect = "move"
}

function onDragLeave(app) {
  app.dragover = false
}

function onDragEnd() {
  draggingApp.value = -1
  apps.value.pop()
}

function onDrop(e, app, idx) {
  app.dragover = false
  if (draggingApp.value < 0) return
  e.preventDefault()
  if (idx === draggingApp.value || idx - 1 === draggingApp.value) return
  const draggedApp = apps.value[draggingApp.value]
  apps.value.splice(draggingApp.value, 1)
  if (idx > draggingApp.value) idx -= 1
  apps.value.splice(idx, 0, draggedApp)
  listReordered.value = true
}

function onLibraryDrop(e, app) {
  onDrop(e, app, appOrderIndex(app))
}

function alphabetizeApps() {
  let orderStat = 0
  apps.value.sort((a, b) => {
    const result = a.name.localeCompare(b.name)
    orderStat += result
    return result
  })
  listReordered.value = orderStat !== apps.value.length - 1
  if (!listReordered.value) {
    showToast(i18n.t('apps.already_ordered'), 'info')
  }
}

// Resolves true when the host saved the order. A refusal keeps Arrange open with the local order.
function saveOrder() {
  actionDisabled.value = true
  const reorderedUUIDs = apps.value.reduce((reordered, i) => {
    if (i.uuid) reordered.push(i.uuid)
    return reordered
  }, [])
  let saved = false
  return fetch("./api/apps/reorder", {
    credentials: 'include',
    headers: { 'Content-Type': 'application/json' },
    method: 'POST',
    body: JSON.stringify({ order: reorderedUUIDs })
  })
  .then(r => r.json())
  .then((r) => {
    saved = Boolean(r.status)
    if (!r.status) showToast(i18n.t("apps.reorder_failed") + r.error, 'error')
  })
  .catch(() => showToast(i18n.t("apps.reorder_failed"), 'error'))
  .then(() => saved ? loadApps() : undefined)
  .finally(() => { actionDisabled.value = false })
  .then(() => saved)
}

let appsRequestRevision = 0
function loadApps() {
  const revision = ++appsRequestRevision
  return fetch("./api/apps", { credentials: 'include' })
  .then(r => {
    if (r.ok === false) throw new Error(`HTTP ${r.status}`)
    return r.json()
  })
  .then(r => {
    if (revision !== appsRequestRevision) return
    setupAppsRead.value = true
    setupDesktopAllowed.value = r.desktop_allowed !== false
    const loaded = r.apps.filter(i => i.uuid).map(i => ({ ...i, launching: false, dragover: false }))
    // While arranging, a read keeps the player's unsaved local order for the games it still has.
    if (arranging.value && listReordered.value) {
      const local = new Map(apps.value.filter(app => app.uuid).map((app, index) => [app.uuid, index]))
      loaded.sort((a, b) => (local.get(a.uuid) ?? Infinity) - (local.get(b.uuid) ?? Infinity))
    }
    apps.value = loaded
    artworkLookupOff.value = artworkLookupOffSet(r)
    libraryArtwork.accept(r)
    pendingStopAppUuid.value = ""
    currentAppAvailable.value = r.current_app_available !== false && typeof r.current_app === 'string'
    currentApp.value = currentAppAvailable.value ? r.current_app : ''
    hostName.value = r.host_name
    hostUUID.value = r.host_uuid
    if (!arranging.value) listReordered.value = false
    if (!addOpenedForEmpty && !loaded.length) { addOpenedForEmpty = true; addOpen.value = true }
    restoreScope()
    // A Library opened by Back to a Games entry that saved its place.
    if (!gamesPlaceRead) {
      gamesPlaceRead = true
      if (libraryTab.value === 'games' && readGamesPlace()) nextTick(restoreGamesPlace)
    }
  })
  .catch(() => {
    if (revision !== appsRequestRevision) return
    setupAppsRead.value = true
    setupDesktopAllowed.value = false
    currentAppAvailable.value = false
    currentApp.value = ''
    pendingStopAppUuid.value = ''
  })
}

function onArtworkChanged({ uuid, lookupOff }) {
  notifyArtworkChanged()
  void loadApps()
  const next = new Set(artworkLookupOff.value)
  if (lookupOff) next.add(uuid)
  else next.delete(uuid)
  artworkLookupOff.value = next
}

function newApp() {
  resetCoverFinder()
  editForm.value = Object.assign({}, newAppTemplate)
  editEnvVars.value = []
  showTweaks.value = false
  showEditForm.value = true
  scrollEditorToTop()
}

function launchApp(event, app) {
  if (!currentAppAvailable.value || actionDisabled.value) return
  const isLocalHost = ['localhost', '127.0.0.1', '[::1]'].indexOf(location.hostname) >= 0
  if (!isLocalHost && confirm(i18n.t('apps.launch_local_client'))) {
    const link = document.createElement('a')
    link.href = event?.currentTarget?.href || event?.target?.closest?.('a')?.href || launchHref(app)
    link.click()
    return
  }
  if (confirm(i18n.t('apps.launch_warning'))) {
    actionDisabled.value = true
    fetch("./api/apps/launch", {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify({ uuid: app.uuid })
    })
    .then(r => r.json())
    .then(r => {
      if (!r.status) showToast(i18n.t('apps.launch_failed') + r.error, 'error')
    })
    .finally(() => {
      actionDisabled.value = false
      loadApps()
    })
  }
}

function requestCloseApp(app) {
  if (!currentAppAvailable.value || actionDisabled.value) return
  if (pendingStopAppUuid.value !== app.uuid) {
    pendingStopAppUuid.value = app.uuid
    return
  }
  closeApp({ confirmFirst: false })
}

function closeApp(options = {}) {
  if (!currentAppAvailable.value || actionDisabled.value) return
  const confirmFirst = options.confirmFirst !== false
  if (confirmFirst && !confirm(i18n.t("apps.close_warning"))) {
    return
  }
  actionDisabled.value = true
  fetch("./api/apps/close", {
    credentials: "include",
    headers: { "Content-Type": "application/json" },
    method: "POST",
  })
  .then((r) => r.json())
  .then((r) => { if (!r.status) showToast("Failed to close app", "error") })
  .finally(() => { actionDisabled.value = false; pendingStopAppUuid.value = ""; loadApps() })
}

function editApp(app) {
  if (app['rom-folder']) loadRomSources()
  resetCoverFinder()
  editForm.value = Object.assign({}, newAppTemplate, JSON.parse(JSON.stringify(app)))
  // Populate env vars editor from the app's env object
  const envObj = app.env || {}
  editEnvVars.value = Object.entries(envObj)
    .map(([key, value]) => ({ key, value }))
  showTweaks.value = editEnvVars.value.length > 0
  showEditForm.value = true
  scrollEditorToTop()
}

function exportLauncherFile(app) {
  const link = document.createElement('a')
  const fileContent = `# Polaris app entry
# Exported by Polaris
# https://github.com/papi-ux/polaris

[host_uuid] ${hostUUID.value}
[host_name] ${hostName.value}
[app_uuid] ${app.uuid}
[app_name] ${app.name}
`
  link.href = `data:text/plain;charset=utf-8,${encodeURIComponent(fileContent)}`
  link.download = `${app.name}.art`
  link.click()
}

// Removing a saved game: only from its editor, behind a confirmation that says what goes (its Polaris entry and
// play history) and what stays (the installed game, or the launcher behind a shortcut). Cancel has focus first.
const removeOpen = ref(false), removing = ref(false), removeError = ref(''), removeButton = ref(null)
const editingSaved = computed(() => Boolean(editForm.value?.uuid) && publishedApps.value.some(app => app.uuid === editForm.value.uuid))
const removeCopy = computed(() => {
  const app = editForm.value || {}
  const name = app.name || 'Untitled App'
  const launcher = LAUNCHER_SHORTCUTS[gameSourceOf(app).launcher]
  if (launcher) return { title: `Remove the ${launcher.name} shortcut?`, action: 'Remove Shortcut',
    summary: `Removes this shortcut and its play history from Polaris. ${launcher.sourceName} stays installed.`,
    message: `This removes the shortcut and its play history from Polaris. ${launcher.sourceName} and its games stay installed.` }
  return { title: `Delete ${name}?`, action: 'Delete Game',
    summary: 'Removes this game and its play history from Polaris. The installed game stays.',
    message: 'This removes the game and its play history from Polaris. The game stays installed, and its source can offer it again.' }
})
watch(showEditForm, open => { if (!open) { removeOpen.value = false; removeError.value = '' } })
async function confirmRemove() {
  const uuid = editForm.value?.uuid
  if (!uuid || removing.value) return
  const name = editForm.value.name || 'Untitled App'
  const shortcut = removeCopy.value.action === 'Remove Shortcut'
  removing.value = true
  removeError.value = ''
  actionDisabled.value = true
  try {
    const response = await fetch('./api/apps/delete', {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify({ uuid, clear_play_history: true }),
    })
    let result = null
    try { result = await response.json() } catch { /* A proxy or sign-in failure may have no JSON body. */ }
    if (!response.ok || result?.status !== true) throw new Error(typeof result?.error === 'string' && result.error ? result.error : `HTTP ${response.status}`)
  } catch (error) {
    removeError.value = `Polaris kept ${name}: ${error.message}`
    removing.value = false
    actionDisabled.value = false
    return
  }
  removing.value = false
  actionDisabled.value = false
  removeOpen.value = false
  // The game is gone: the editor closes onto the collection, never back onto its page.
  returnToGame = ''
  if (router && props.gameTarget) await router.replace({ path: '/apps' })
  showEditForm.value = false
  await loadApps()
  showToast(shortcut ? `Removed the ${name} shortcut.` : `Deleted ${name}.`, 'success')
  await nextTick()
  document.getElementById('library-collection-heading')?.focus()
}

function addCmd(cmdArr, idx) {
  const template = { do: "", undo: "" }
  if (platform.value === 'windows') template.elevated = false
  if (idx < 0) cmdArr.push(template)
  else cmdArr.splice(idx, 0, template)
}

const COVER_UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/i

function newCoverUuid() {
  if (typeof globalThis.crypto?.randomUUID === 'function') return globalThis.crypto.randomUUID()
  const bytes = globalThis.crypto.getRandomValues(new Uint8Array(16))
  bytes[6] = (bytes[6] & 0x0f) | 0x40
  bytes[8] = (bytes[8] & 0x3f) | 0x80
  const hex = [...bytes].map(byte => byte.toString(16).padStart(2, '0')).join('')
  return `${hex.slice(0, 8)}-${hex.slice(8, 12)}-${hex.slice(12, 16)}-${hex.slice(16, 20)}-${hex.slice(20)}`
}

// Previews and the picked file belong to the entry's uuid. A draft has none yet,
// so it borrows a temporary one until the editor opens something else.
function coverScopeUuid() {
  if (!coverSearchUuid) {
    const uuid = editForm.value?.uuid
    coverSearchUuid = typeof uuid === 'string' && COVER_UUID.test(uuid) ? uuid : newCoverUuid()
  }
  return coverSearchUuid
}

function resetCoverFinder() {
  coverSearchSequence += 1
  coverChoicesSequence += 1
  coverPickSequence += 1
  coverGame.value = null
  coverChoices.value = []
  coverChoicesLoading.value = false
  coverFinderOpen.value = false
  coverSearching.value = false
  coverFinderBusy.value = false
  coverCandidates.value = []
  coverQuery.value = ""
  coverSearchedQuery.value = ""
  coverError.value = ""
  coverErrorCode.value = ""
  coverSearchUuid = ""
}

function coverLabel(cover) {
  return cover.release_year ? `${cover.title} (${cover.release_year})` : cover.title
}

function posterLabel(index) {
  return coverGame.value
    ? i18n.t('apps.find_cover_poster_for', { number: index + 1, title: coverLabel(coverGame.value) })
    : i18n.t('apps.find_cover_poster', { number: index + 1 })
}

function showCoverFinder() {
  coverFinderOpen.value = true
  coverQuery.value = (editForm.value?.name || "").toString().trim()
  if (coverQuery.value) searchCovers()
}

// The host's own sentence when it gave one. A bare status code means nothing to a player, so it
// only goes to the browser console. An expired sign-in comes first: the host's answer to it is
// the single word "Unauthorized".
function showCoverFailure(response, body, fallbackKey) {
  coverErrorCode.value = typeof body?.code === 'string' ? body.code : ""
  if (response.status === 401) {
    coverError.value = i18n.t('apps.find_cover_signed_out')
    return
  }
  if (typeof body?.error === 'string' && body.error) {
    coverError.value = body.error
    return
  }
  console.warn(`Find Cover: HTTP ${response.status} without an error message`)
  coverError.value = i18n.t(fallbackKey)
}

async function searchCovers() {
  const query = coverQuery.value.trim()
  if (!query) return
  closeCoverGame()
  const sequence = ++coverSearchSequence
  coverSearching.value = true
  coverSearchedQuery.value = query
  coverCandidates.value = []
  coverError.value = ""
  coverErrorCode.value = ""
  try {
    const params = new URLSearchParams({ name: query, uuid: coverScopeUuid() })
    const response = await fetch(`./api/covers/search?${params}`, { credentials: 'include' })
    const body = await response.json().catch(() => null)
    if (sequence !== coverSearchSequence) return
    if (!response.ok || body?.status !== true) {
      showCoverFailure(response, body, 'apps.find_cover_search_failed')
      return
    }
    const candidates = Array.isArray(body.candidates) ? body.candidates : []
    coverCandidates.value = candidates.filter(cover => cover?.token && cover?.preview && cover?.title)
  } catch {
    if (sequence !== coverSearchSequence) return
    coverErrorCode.value = ""
    coverError.value = i18n.t('apps.find_cover_search_unreachable')
  } finally {
    if (sequence === coverSearchSequence) coverSearching.value = false
  }
}

function closeCoverFinder() {
  coverFinderOpen.value = false
}

function closeCoverGame() {
  coverChoicesSequence += 1
  coverGame.value = null
  coverChoices.value = []
  coverChoicesLoading.value = false
  coverError.value = ""
  coverErrorCode.value = ""
}

async function openCoverGame(game) {
  if (coverFinderBusy.value) return
  const uuid = coverScopeUuid()
  const sequence = ++coverChoicesSequence
  coverGame.value = game
  coverChoices.value = []
  coverChoicesLoading.value = true
  coverError.value = ""
  coverErrorCode.value = ""
  try {
    const request = { uuid, provider_game_id: game.provider_game_id, title: game.title }
    if (game.steam_appid) request.steam_appid = game.steam_appid
    const response = await fetch("./api/covers/choices", {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify(request),
    })
    const body = await response.json().catch(() => null)
    if (sequence !== coverChoicesSequence) return
    if (!response.ok || body?.status !== true) {
      showCoverFailure(response, body, 'apps.find_cover_posters_failed')
      return
    }
    const choices = Array.isArray(body.choices) ? body.choices : []
    coverChoices.value = choices.filter(choice => choice?.token && choice?.preview)
  } catch {
    if (sequence !== coverChoicesSequence) return
    coverErrorCode.value = ""
    coverError.value = i18n.t('apps.find_cover_posters_unreachable')
  } finally {
    if (sequence === coverChoicesSequence) coverChoicesLoading.value = false
  }
}

async function useCover(cover) {
  if (coverFinderBusy.value) return
  const uuid = coverScopeUuid()
  const sequence = ++coverPickSequence
  coverFinderBusy.value = true
  coverError.value = ""
  coverErrorCode.value = ""
  try {
    const response = await fetch("./api/covers/select", {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify({ uuid, token: cover.token }),
    })
    const body = await response.json().catch(() => null)
    // The editor moved on to another entry while the pick was saving.
    if (uuid !== coverSearchUuid) return
    if (!response.ok || body?.status !== true || !body.path) {
      showCoverFailure(response, body, 'apps.find_cover_use_failed')
      return
    }
    // The pick lands in the form; the entry changes when the player saves it.
    editForm.value["image-path"] = body.path
    closeCoverFinder()
  } catch {
    if (uuid !== coverSearchUuid) return
    coverError.value = i18n.t('apps.find_cover_use_unreachable')
  } finally {
    // Only the newest pick clears the panel, so an answer for an entry the editor has left
    // cannot let a second pick start while this one is still saving.
    if (sequence === coverPickSequence) coverFinderBusy.value = false
  }
}

// --- Covers for the games that have none -----------------------------------------------------------
const coverSweep = useCoverSweep({ onApplied: bulkApplied })
const showSweepReview = ref(false)

const sweepRows = computed(() => coverSweep.rows.value)
const sweepSearching = computed(() => coverSweep.sweep.value?.state === 'searching')
const sweepKeptCount = computed(
  () => sweepRows.value.filter((row) => row.keep && !row.applied && row.outcome === 'proposed').length,
)

const sweepTitle = computed(() => {
  const sweep = coverSweep.sweep.value
  if (coverSweep.nothingToDo.value) return 'No covers to add'
  if (!sweep || !sweep.total) return 'Find Covers for Games without One'
  if (sweep.state === 'searching') return `Looking up ${sweep.total} games`
  return sweep.message || 'Cover search finished'
})

const sweepCopy = computed(() => {
  const sweep = coverSweep.sweep.value
  if (coverSweep.applying.value) return `Storing covers, ${coverSweep.applied.value} so far.`
  if (coverSweep.nothingToDo.value) {
    return 'The selected games already have covers, or have artwork lookup turned off.'
  }
  if (!sweep || !sweep.total) {
    return 'One pass over every game with no cover. Nothing is stored until you apply it.'
  }
  if (sweep.state === 'searching') return `${sweep.looked_at} looked up, ${sweep.proposed} with a cover.`
  if (coverSweep.applied.value) return `${coverSweep.applied.value} stored.`
  return `${sweep.proposed} of ${sweep.total} have a cover to keep.`
})

const sweepApplyLabel = computed(() =>
  sweepKeptCount.value ? `Apply ${sweepKeptCount.value}` : 'Apply',
)

function sweepOutcomeLabel(row) {
  if (row.applied) return 'Applied'
  if (row.outcome === 'proposed') return row.title || 'Match'
  if (row.outcome === 'no_poster') return 'No Poster'
  if (row.outcome === 'no_match') return 'No match'
  if (row.outcome === 'refused') return 'Refused'
  return 'Not looked up'
}

function sweepRowCopy(row) {
  if (row.outcome === 'proposed') {
    const year = row.releaseYear ? ` (${row.releaseYear})` : ''
    return `Proposed: ${row.title}${year}`
  }
  return row.note || 'This game was not looked up.'
}

/**
 * Point an entry at a stored cover.
 *
 * The apply loop hands over a uuid and the path the host wrote, and the entry is saved the way the
 * editor saves one, because that is the only route that writes apps.json.
 */
async function saveSweepCover(uuid, path) {
  const app = apps.value.find((candidate) => candidate.uuid === uuid)
  if (!app) return false
  const payload = appPayloadForSave({ ...app, 'image-path': path })
  delete payload.id
  delete payload.launching
  delete payload.dragover
  try {
    const res = await fetch('./api/apps', {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify(payload),
    })
    const body = await res.json()
    return body?.status ? true : body?.error || false
  } catch (e) {
    return false
  }
}

// A run started before this page loaded, or in another tab, is still going. Read it once so the
// panel shows it and starts polling rather than offering to start a second one and being refused.
onMounted(() => {
  coverSweep.load()
  applySetupIntent()
})
watch(() => [props.setupIntent, props.libraryImport, props.setupSource, props.setupTarget], applySetupIntent)
// Open each linked game's artwork once, including when the player follows another link in the same tab.
const MEDIA_ROLES = ['poster', 'hero', 'logo', 'icon']
let mediaTargetOpened = ''
watch(() => [props.mediaTarget, apps.value], () => {
  const target = props.mediaTarget
  if (!target) {
    if (mediaApp.value?.uuid === mediaTargetOpened) {
      mediaApp.value = null
      mediaInitialRole.value = ''
    }
    mediaTargetOpened = ''
    return
  }
  if (target === mediaTargetOpened) return
  const app = apps.value.find(entry => entry.uuid === target)
  if (!app) {
    mediaApp.value = null
    mediaInitialRole.value = ''
    mediaTargetOpened = ''
    return
  }
  mediaTargetOpened = target
  mediaInitialRole.value = MEDIA_ROLES.includes(props.mediaRole) ? props.mediaRole : ''
  openMedia(app)
})
watch(() => [props.gameTarget, props.mediaTarget, apps.value], syncGameRoute)
watch(showEditForm, open => {
  if (open || !returnToGame) return
  const uuid = returnToGame
  returnToGame = ''
  if (publishedApps.value.some(app => app.uuid === uuid)) gameUuid.value = uuid
})
// A deleted game's page closes onto the collection and leaves its address.
watch(gameApp, async (app, previous) => {
  if (app || !previous || !gameUuid.value) return
  gameUuid.value = ''
  gamePushed = false
  if (router && props.gameTarget) router.replace({ path: '/apps' })
  await nextTick()
  document.getElementById('library-collection-heading')?.focus?.()
})
watch(() => selectedSetupDesktop.value?.uuid, async uuid => {
  if (!uuid) return
  await nextTick()
  document.querySelector('[data-setup-desktop-target]')?.focus()
})
function applySetupIntent() {
  if (props.setupIntent === 'manual') newApp()
  if (props.setupIntent === 'review') { showEditForm.value = false; showImport.value = true }
  else if (props.libraryImport === 'review') {
    showEditForm.value = false
    showImport.value = true
    // Opening the review reads the connected sources only; finding games still waits for Review Games.
    nextTick(() => sourceReview.value?.$el?.scrollIntoView?.({ block: 'start' }))
  }
}

async function applySweep() {
  showSweepReview.value = true
  await coverSweep.apply(saveSweepCover)
  // The tiles come from apps.json, so they only change once it has been read again.
  loadApps()
}

function save() {
  editForm.value.name = editForm.value.name.trim()
  if (!editForm.value.name) return
  editForm.value["exit-timeout"] = parseInt(editForm.value["exit-timeout"]) || 5
  editForm.value["scale-factor"] = parseInt(editForm.value["scale-factor"]) || 100
  editForm.value["image-path"] = editForm.value["image-path"].toString().trim().replace(/"/g, '')
  // These are the player's saved values, including any manual overlay settings.
  const env = {}
  for (const v of editEnvVars.value) {
    if (v.key.trim()) env[v.key.trim()] = v.value
  }
  editForm.value.env = Object.keys(env).length > 0 ? env : undefined
  delete editForm.value.id
  delete editForm.value.launching
  delete editForm.value.dragover
  fetch("./api/apps", {
    credentials: 'include',
    headers: { 'Content-Type': 'application/json' },
    method: 'POST',
    body: JSON.stringify(appPayloadForSave(editForm.value)),
  }).then((r) => r.json())
  .then((r) => {
    if (!r.status) {
      showToast(i18n.t('apps.save_failed') + r.error, 'error')
      throw new Error(`App save failed: ${r.error}`)
    }
  })
  .then(() => {
    showEditForm.value = false
    notifyArtworkChanged()
    loadApps()
  })
}

// created() logic
loadApps()

fetch("./api/config", { credentials: 'include' })
  .then(readConfigOrNull)
  .then(r => {
    if (!r) return
    platform.value = r.platform
    launchAsCatalog.value = r.stream_display_mode_options
    hostDefaultLabel.value = r.host_default_stream_path_label || ''
  })
</script>

<style scoped>
.library-collection-items {
  container-type: inline-size;
}
/* The title row: Library, its guide, and Add games at the far end, on a phone too (the approved sketch). */
.library-page-header { flex-direction: column; align-items: stretch; }
.library-head-row { display: flex; flex-wrap: wrap; align-items: center; gap: .25rem .5rem; min-width: 0; }
.library-head-row .page-title { margin: 0; }
.library-add-toggle { margin-inline-start: auto; min-height: 2.75rem; height: auto; padding-inline: 1rem; }
.library-add-panel { display: flex; flex-direction: column; gap: .75rem; }
.library-add-choices { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 14rem), 1fr)); gap: .5rem; margin: 0; padding: 0; list-style: none; }
.library-add-choice {
  display: flex; width: 100%; height: 100%; min-height: 2.75rem; flex-direction: column; align-items: flex-start; gap: .125rem; padding: .625rem .875rem;
  border-radius: .625rem; border: 1px solid var(--edge-raised); background: var(--surface-chip); color: var(--color-silver); text-align: start;
}
.library-add-choice:hover:not(:disabled) { border-color: var(--edge-raised-hover); }
.library-add-choice:disabled { opacity: .5; cursor: not-allowed; }
.library-add-choice-title { font-size: .9375rem; font-weight: 600; color: var(--color-ice); }
.library-add-choice-text { font-size: .8125rem; color: var(--color-support); overflow-wrap: anywhere; }
.library-review-bar { display: flex; justify-content: flex-end; }
/* On a phone the Games and Sources tabs take the title's place in its row (the top bar names the page), so the
   first row of games still fits the first screen. The title stays the page's heading for assistive technology. */
@media (max-width: 40rem) {
  .library-page-header { container: library-header / inline-size; }
  .library-head-row .library-title { flex-basis: 100%; }
  /* With enlarged text the shell breadcrumb can truncate. Give the full title
     its own line when the header has fewer than 16 rem of usable width. */
  @container library-header (min-width: 16rem) {
    .library-head-row .library-title { position: absolute; width: 1px; height: 1px; margin: -1px; overflow: hidden; clip: rect(0 0 0 0); white-space: nowrap; }
  }
}

/* Toolbar controls: one height, a 44px target, and a chevron on the two that fold a panel open. */
.library-tool {
  display: inline-flex; min-height: 2.75rem; min-width: 2.75rem; align-items: center; justify-content: center; gap: .375rem; padding: 0 .75rem;
  border-radius: .5rem; border: 1px solid var(--edge-raised); background: transparent; color: var(--color-silver); font-size: .875rem; font-weight: 500;
}
.library-tool:hover:not(:disabled) { border-color: var(--edge-raised-hover); color: var(--color-ice); }
.library-tool:disabled { opacity: .5; cursor: not-allowed; }
.library-tool[aria-pressed="true"] { border-color: var(--color-ice); color: var(--color-ice); }
.library-text-tool { border-color: transparent; padding-inline: .5rem; }
.library-disclosure::after {
  content: ''; width: .4rem; height: .4rem; margin-top: -.2rem; border: solid currentColor; border-width: 0 1.5px 1.5px 0; transform: rotate(45deg);
}
.library-disclosure[aria-expanded="true"]::after { margin-top: .2rem; transform: rotate(225deg); }
.library-disclosure .library-facet-count { max-width: 9rem; overflow: hidden; white-space: nowrap; text-overflow: ellipsis; }
.library-games-count { margin-inline-start: .375rem; font-size: .875rem; font-weight: 500; color: var(--color-support); font-variant-numeric: tabular-nums; }
.library-collection-actions { display: flex; flex-wrap: wrap; align-items: center; gap: .125rem; margin-inline-start: auto; }
.library-view-controls { display: inline-flex; flex-wrap: wrap; align-items: center; gap: .5rem; }
.library-view-panel { display: flex; flex-wrap: wrap; align-items: center; gap: .5rem .75rem; margin-top: .75rem; font-size: .875rem; color: var(--color-storm); }
.library-view-panel .library-sort select { max-width: none; }

/* Removing a saved game: the editor's last section, in the danger colour, never beside Save. */
.app-editor-remove { display: flex; flex-direction: column; align-items: flex-start; gap: .75rem; }
.app-editor-delete {
  display: inline-flex; min-height: 2.75rem; align-items: center; padding: 0 1rem; border-radius: .5rem; font-size: .875rem; font-weight: 600;
  color: var(--color-danger-bright, #f87171); border: 1px solid color-mix(in srgb, var(--color-danger-bright, #f87171) 40%, transparent);
}
.app-editor-delete:hover:not(:disabled) { background: color-mix(in srgb, var(--color-danger-bright, #f87171) 10%, transparent); }
.app-editor-delete:disabled { opacity: .5; cursor: not-allowed; }
@media (forced-colors: active) { .library-tool, .library-add-choice, .app-editor-delete { border-color: CanvasText; } }

/* The collection and each game have their own stacking context. Keep an open More menu, including the
   last game's, above the next section. */
.library-collection:has([data-library-more][open]) {
  position: relative;
  z-index: 30;
}
.library-row:has(details[open]) { z-index: 20; }
/* The game View in Library brought into view keeps a visible mark until focus moves on. */
.library-row[data-library-focus-target] { outline: 2px solid var(--color-accent); outline-offset: 2px; }
@media (forced-colors: active) { .library-row[data-library-focus-target] { outline-color: Highlight; } }

.library-collection-head { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: .5rem .75rem; }
.library-last-import { display: flex; flex-wrap: wrap; align-items: center; justify-content: space-between; gap: 1rem; border-inline-start: 2px solid var(--color-accent); }
.library-last-import:focus-visible { outline: 2px solid var(--color-accent); outline-offset: 2px; }
.library-last-import-actions { display: flex; flex-wrap: wrap; gap: .5rem; }

.library-facets { display: flex; flex-wrap: wrap; align-items: center; gap: .5rem; margin-top: 1rem; }
.library-facets:focus-visible { outline: 2px solid var(--color-accent); outline-offset: 4px; border-radius: .5rem; }
.library-facets-label { margin-inline-end: .25rem; font-size: .75rem; font-weight: 600; letter-spacing: .08em; text-transform: uppercase; color: var(--color-storm); }
.library-facet, .library-layout-button {
  display: inline-flex; min-height: 2.75rem; align-items: center; gap: .5rem; padding: 0 .75rem; border-radius: .5rem;
  border: 1px solid var(--edge-raised); color: var(--color-silver); font-size: .8125rem; background: transparent;
}
.library-facet:hover, .library-layout-button:hover:not(:disabled) { border-color: var(--edge-raised-hover); }
.library-facet[aria-pressed="true"], .library-layout-button[aria-pressed="true"] {
  border-color: var(--color-ice); color: var(--color-ice); background: color-mix(in srgb, var(--color-ice) 10%, transparent);
}
.library-layout-button:disabled { opacity: .5; cursor: not-allowed; }
.library-facet-count { color: var(--color-storm); font-variant-numeric: tabular-nums; }
.library-facet[aria-pressed="true"] .library-facet-count { color: inherit; }

.library-collection-toolbar { display: flex; flex-wrap: wrap; align-items: center; gap: .5rem; margin-top: 1rem; }
/* The search field is a whole 44px target: the input fills its frame, not just the line of text. */
.library-collection-toolbar .library-search { min-height: 2.75rem; padding-block: 0; }
.library-collection-toolbar .library-search-input { align-self: stretch; min-height: 2.75rem; }
.library-collection-toolbar .library-search { flex: 1 1 14rem; min-width: 0; }
.library-sort { display: inline-flex; align-items: center; gap: .5rem; font-size: .875rem; color: var(--color-storm); }
.library-sort select { width: auto; min-height: 2.75rem; }
.library-layout-toggle { display: inline-flex; gap: .25rem; }
.library-selection-bar {
  position: sticky; top: .5rem; z-index: 5; display: flex; flex-wrap: wrap; align-items: center; gap: .5rem;
  margin-top: .75rem; padding: .5rem .75rem; border-radius: .5rem; border: 1px solid var(--edge-raised); background: var(--surface-chip);
}

.library-group-heading { display: flex; align-items: baseline; gap: .5rem; margin-top: 1.25rem; font-size: .875rem; font-weight: 600; color: var(--color-silver); }
.library-collection-items { list-style: none; margin: 1rem 0 0; padding: 0; }
.library-collection-items.is-grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(min(100%, 9.5rem), 1fr)); gap: .75rem; }
.library-collection-items.is-list { display: flex; flex-direction: column; gap: .5rem; }

.library-item {
  position: relative; display: flex; min-width: 0; gap: .75rem; padding: .625rem; border-radius: .75rem; overflow-wrap: anywhere;
  border: 1px solid var(--edge-raised); background: color-mix(in srgb, var(--color-deep) 35%, transparent);
  transition: border-color .2s ease;
}
.library-item:hover { border-color: var(--edge-raised-hover); }
/* A quiet lift of the cover on hover, only when motion is welcome. */
@media (prefers-reduced-motion: no-preference) {
  .is-grid .library-item-poster :deep(img) { transition: opacity .3s ease-out, transform .25s ease-out; }
  .is-grid > .library-item:hover .library-item-poster :deep(img.is-loaded) { transform: scale(1.03); }
  :is(.is-grid, .library-shelf) .library-item-play { transition: opacity .12s ease, background-color .2s ease; }
}
.library-item[data-selected] { border-color: var(--color-ice); }
/* A grid card is its cover first: Play rides the cover's corner (always shown on touch, on hover or
   keyboard focus otherwise, like Mission Control's shelf), the title and a quiet More sit below, then
   the source and any status. The list keeps its rows. */
.is-grid > .library-item {
  display: grid; grid-template-columns: minmax(0, 1fr) auto; grid-template-areas: "cover cover" "title more" "source source" "status status";
  align-items: start; gap: 0; padding: 0 0 .625rem;
}
.is-grid > .library-item > .library-item-body, .is-grid > .library-item > .library-item-actions { display: contents; }
.is-grid .library-item-poster { grid-area: cover; overflow: hidden; border-radius: calc(.75rem - 1px) calc(.75rem - 1px) 0 0; }
.is-grid .library-item-poster :deep(.poster-image) { border-radius: 0; }
.is-grid .library-item-title { grid-area: title; min-width: 0; padding: .375rem 0 0 .625rem; }
.is-grid .library-item-source { grid-area: source; padding: 0 .625rem; }
.is-grid .library-item-status { grid-area: status; padding: .25rem .625rem 0; }
/* Play and Stop are a small tab tucked into the cover's lower corner: theme ink on the theme's own dark,
   translucent and softly blurred, one rounded corner and no ring, so it reads as part of the cover.
   Jump Back In's shelf uses the same tab. */
:is(.is-grid, .library-shelf) .library-item-play {
  grid-area: cover; align-self: end; justify-self: end; z-index: 1; width: 2.75rem; min-width: 0; margin: 0; padding: 0;
  border: 0; border-radius: .875rem 0 0 0; color: var(--color-ice);
  background: color-mix(in srgb, var(--color-void) 72%, transparent); backdrop-filter: blur(8px); -webkit-backdrop-filter: blur(8px);
  opacity: var(--play, 0); pointer-events: var(--play-hit, none);
}
:is(.is-grid, .library-shelf) .library-item-play:hover { background: color-mix(in srgb, var(--color-void) 88%, transparent); }
:is(.is-grid, .library-shelf) .library-item-play.is-stop { --play: 1; --play-hit: auto; color: var(--color-ice); background: color-mix(in srgb, var(--color-void) 72%, transparent); }
:is(.is-grid, .library-shelf) .library-item-play[aria-disabled="true"], :is(.is-grid, .library-shelf) .library-item-play:disabled { opacity: calc(var(--play, 0) * .5); }
.is-grid > .library-item:is(:hover, :focus-within) { --play: 1; --play-hit: auto; }
@media (hover: none), (any-pointer: coarse) { .library-collection-items.is-grid { --play: 1; --play-hit: auto; } }
.is-grid details[data-library-more] { grid-area: more; align-self: start; margin: .125rem .25rem 0 0; }
.is-grid .library-item-more { border-color: transparent; color: var(--color-storm); }
.is-grid .library-item-more:is(:hover, :focus-visible) { border-color: var(--edge-raised-hover); color: var(--color-silver); }
.is-grid .library-more-menu { bottom: auto; }
/* A list row is poster, details, then actions; the actions take their own line when the list is narrow. */
.is-list > .library-item { display: grid; grid-template-columns: 3rem minmax(0, 1fr); align-items: center; column-gap: .75rem; row-gap: .5rem; }
.is-list > .library-item:has(> .library-item-select) { grid-template-columns: 2.75rem 3rem minmax(0, 1fr); }
.library-item-select { display: flex; min-width: 2.75rem; min-height: 2.75rem; align-items: center; justify-content: center; cursor: pointer; }
.is-grid .library-item-select { position: absolute; z-index: 2; top: .75rem; left: .75rem; border-radius: .5rem; background: var(--surface-chip); }
.library-item-select input { width: 1.25rem; height: 1.25rem; accent-color: var(--color-accent); }
.library-item-poster { position: relative; flex-shrink: 0; }
.is-grid .library-item-poster { width: 100%; }
.is-list .library-item-poster { width: 3rem; }
.library-item-poster :deep(.poster-image) { width: 100%; }
.library-item-live {
  position: absolute; bottom: .25rem; left: .25rem; padding: .125rem .375rem; border-radius: .25rem; font-size: .75rem; font-weight: 600;
  color: var(--color-success); background: color-mix(in srgb, var(--color-success) 20%, var(--color-deep));
}
.library-item-body { display: flex; min-width: 0; flex: 1 1 auto; flex-direction: column; gap: .125rem; }
.library-item-title { font-size: .9375rem; font-weight: 600; line-height: 1.3; color: var(--color-silver); }
/* The title is the card's one keyboard stop for the game page; two lines at most, the full name on hover. */
.library-item-open {
  display: -webkit-box; -webkit-line-clamp: 2; -webkit-box-orient: vertical; overflow: hidden; min-height: 2.75rem; width: 100%;
  padding: .125rem 0; text-align: start; color: inherit; font: inherit; overflow-wrap: anywhere; border-radius: .25rem;
}
.library-item-open:hover { color: var(--color-ice); }
.library-item { cursor: pointer; }
.library-item-play, .library-item-more {
  display: inline-flex; width: 2.75rem; height: 2.75rem; flex: none; align-items: center; justify-content: center; border-radius: 999px; cursor: pointer;
  border: 1px solid var(--edge-raised); color: var(--color-silver); list-style: none;
}
.library-item-more::-webkit-details-marker { display: none; }
.library-item-play { color: var(--color-ice); background: var(--surface-chip); }
.library-item-play:hover { border-color: var(--edge-raised-hover); }
.library-item-play[aria-disabled="true"], .library-item-play:disabled { opacity: .5; cursor: not-allowed; }
.library-item-play.is-stop { border-color: color-mix(in srgb, var(--color-warning-bright, #fbbf24) 40%, transparent); color: var(--color-warning-bright, #fbbf24); background: transparent; }
.library-item-more:hover, .library-item-more:focus-visible { border-color: var(--edge-raised-hover); }
.library-item-source { font-size: .75rem; color: var(--color-support); }
.library-item-status { display: flex; min-width: 0; flex: 1 1 auto; flex-wrap: wrap; align-items: center; gap: .375rem; font-size: .75rem; color: var(--color-storm); }
.library-item-status:empty { display: none; }
.library-item-actions { display: flex; flex-wrap: wrap; align-items: center; justify-content: flex-end; gap: .375rem; }
.is-grid .library-item-actions { margin-top: auto; }
.is-list .library-item-actions { grid-column: 1 / -1; justify-content: flex-end; }
@container (min-width: 38rem) {
  .is-list > .library-item { grid-template-columns: 3rem minmax(0, 1fr) auto; }
  .is-list > .library-item:has(> .library-item-select) { grid-template-columns: 2.75rem 3rem minmax(0, 1fr) auto; }
  .is-list .library-item-actions { grid-column: auto; }
}
.library-filters { margin-top: .25rem; }

/* A phone shows the games on its first screen: the filters fold into one disclosure whose summary names
   what is applied, the filter rows scroll sideways, and the toolbar keeps short labels with full names. */
@media (max-width: 40rem) {
  /* Two equal columns in whatever width the shell leaves, down to a 320px phone; with very large text
     the 7rem minimum grows with it, so a card falls back to one readable column. */
  .library-collection-items.is-grid { grid-template-columns: repeat(auto-fill, minmax(min(100%, 7rem), 1fr)); gap: .5rem; }
  .library-item { padding: .5rem; gap: .5rem; }
  .library-facets { flex-wrap: nowrap; overflow-x: auto; scrollbar-width: thin; padding: .25rem; margin-inline: -.25rem; }
  .library-facets > * { flex: none; }
  .library-wide-only { display: none; }
  .library-sort-label { position: absolute; width: 1px; height: 1px; overflow: hidden; clip: rect(0 0 0 0); white-space: nowrap; }
  .library-sort select { max-width: 9rem; }
  /* Search, Filters and View share one row (the sketch); enlarged text wraps them. */
  .library-collection-toolbar .library-search { flex: 1 1 8rem; }
  .library-collection-toolbar .library-tool { flex: none; }
  .library-collection-actions .library-text-tool svg { display: none; }
  /* The collection sits on the page like Jump Back In, under a rule, rather than in a framed card. */
  .library-collection.section-card { padding: 1rem 0 0; border-width: 1px 0 0; border-radius: 0; background: none; box-shadow: none; backdrop-filter: none; }
}

.library-window { display: flex; flex-wrap: wrap; align-items: center; justify-content: center; gap: .5rem; margin-top: 1rem; }

.library-arrange-list { list-style: none; margin: 1rem 0 0; padding: 0; display: flex; flex-direction: column; gap: .375rem; }
.library-arrange-row {
  display: flex; flex-wrap: wrap; align-items: center; gap: .5rem .75rem; padding: .375rem .5rem .375rem .75rem; border-radius: .625rem;
  border: 1px solid var(--edge-raised); background: color-mix(in srgb, var(--color-deep) 35%, transparent);
}
.library-arrange-row.is-dragover { border-color: var(--color-ice); }
.library-arrange-row > .min-w-0 { flex: 1 1 12rem; }
.library-arrange-position { min-width: 2rem; font-variant-numeric: tabular-nums; font-size: .875rem; color: var(--color-storm); }
.library-arrange-controls { display: flex; gap: .25rem; margin-inline-start: auto; }
.library-arrange-button {
  display: inline-flex; width: 2.75rem; height: 2.75rem; align-items: center; justify-content: center; border-radius: .5rem;
  border: 1px solid var(--edge-raised); color: var(--color-silver);
}
.library-arrange-button:disabled { opacity: .4; cursor: not-allowed; }
.library-arrange-footer {
  position: sticky; bottom: 0; z-index: 5; display: flex; flex-wrap: wrap; justify-content: flex-end; gap: .5rem;
  margin-top: 1rem; padding: .75rem 0; border-top: 1px solid var(--edge-raised); background: var(--color-deep);
}

/* Jump Back In: a band on the page, like Mission Control's shelf: a small heading, then one scrolling
   row of covers with the next one peeking in, short enough that the collection's first covers still
   start on a phone's first screen. Play, Stop or Fix is always shown here, in the cover's corner. The
   title is the keyboard stop and its hit area is the whole cover; one line says why the game is here,
   or what it needs. */
.library-quick-launch-rail { min-width: 0; }
.library-shelf-head { display: flex; flex-wrap: wrap; align-items: baseline; gap: 0 .75rem; padding-inline: .25rem; }
.library-shelf-heading { font-size: 1rem; font-weight: 600; line-height: 1.5; color: var(--color-silver); }
.library-shelf-scope { font-size: .75rem; color: var(--color-storm); }
.library-shelf {
  --play: 1; --play-hit: auto;
  display: grid; grid-auto-flow: column; grid-auto-columns: 5rem; gap: .75rem;
  margin-top: .375rem; padding: .25rem; overflow-x: auto; overscroll-behavior-x: contain;
  scroll-snap-type: x proximity; scroll-padding-inline: .25rem; scrollbar-width: thin;
}
@media (min-width: 48rem) { .library-shelf { grid-auto-columns: 7rem; gap: 1rem; } }
.library-quick-card {
  position: relative; display: grid; min-width: 0; grid-template-columns: minmax(0, 1fr); grid-template-areas: "cover" "title" "meta";
  align-content: start; scroll-snap-align: start; cursor: pointer;
}
.library-shelf-cover {
  --poster-bottom-padding: 3rem;
  grid-area: cover; overflow: hidden; border-radius: .5rem;
}
.library-shelf-cover :deep(.poster-image) { width: 100%; border-radius: 0; }
.library-shelf .library-item-play { border-radius: .875rem 0 .5rem 0; }
.library-shelf .library-item-play.is-confirm {
  justify-self: stretch; width: auto; border-radius: 0 0 .5rem .5rem; font-size: .75rem; font-weight: 600; color: var(--color-warning-bright, #fbbf24);
}
.library-shelf-title { grid-area: title; min-width: 0; margin-top: .25rem; font-size: .8125rem; font-weight: 600; line-height: 1.35; color: var(--color-silver); }
/* One line here; the full name is the button's text and its title. Its ::after covers the whole tile,
   so a tap anywhere on the cover opens the game, and Play stays above it. */
.library-shelf-title .library-item-open { display: block; min-height: 0; padding: 0; overflow: hidden; white-space: nowrap; text-overflow: ellipsis; }
.library-shelf-title .library-item-open::after { content: ''; position: absolute; inset: 0; border-radius: .5rem; }
.library-quick-card .quick-entry-meta {
  grid-area: meta; min-width: 0; overflow: hidden; white-space: nowrap; text-overflow: ellipsis; font-size: .6875rem; line-height: 1.4; color: var(--color-support);
}
@media (min-width: 48rem) {
  .library-shelf-source { border-inline-start: 1px solid var(--color-storm); margin-inline-start: .375rem; padding-inline-start: .375rem; }
}
/* A phone's 5rem cover has room for the reason only; the source stays for screen readers. */
@media (max-width: 47.99rem) {
  .library-shelf-source { position: absolute; width: 1px; height: 1px; overflow: hidden; clip-path: inset(50%); white-space: nowrap; }
}
.quick-entry-meta .is-live { font-weight: 600; color: var(--color-success); }
.quick-entry-meta .is-fix { font-weight: 600; color: var(--color-warning-bright, #fbbf24); }
.quick-entry-meta .is-pinned, .quick-entry-meta .is-favorite { color: var(--color-ice); }
@media (prefers-reduced-motion: no-preference) {
  .library-shelf { scroll-behavior: smooth; }
  .library-quick-card:hover .library-shelf-cover :deep(img.is-loaded) { transform: scale(1.03); }
  .library-shelf-cover :deep(img) { transition: opacity .3s ease-out, transform .25s ease-out; }
}

@media (forced-colors: active) {
  .library-item, .library-arrange-row, .library-facet, .library-layout-button, .library-arrange-button, .library-selection-bar { border-color: CanvasText; }
  .library-facet[aria-pressed="true"], .library-layout-button[aria-pressed="true"], .library-item[data-selected] { border-color: Highlight; }
  /* The cover tab turns solid, with a system edge, so its glyph never sits on the bare art. */
  :is(.is-grid, .library-shelf) .library-item-play, :is(.is-grid, .library-shelf) .library-item-play:hover, :is(.is-grid, .library-shelf) .library-item-play.is-stop { background: Canvas; border: 1px solid CanvasText; }
}
@media (prefers-reduced-motion: reduce) { .library-item { transition: none; } }

.cover-container {
  padding-top: 133.33%;
  position: relative;
}

.cover-container img {
  display: block;
  position: absolute;
  top: 0;
  width: 100%;
  height: 100%;
  object-fit: cover;
  border-radius: 0.25rem;
}

.env-table td {
  padding: 0.25em;
  border-bottom: rgba(104, 123, 129, 0.25) 1px solid;
  vertical-align: top;
}
</style>
