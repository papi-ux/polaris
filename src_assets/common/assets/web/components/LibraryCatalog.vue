<template>
  <section :class="[setupMode || firstRun || sources ? '' : 'section-card market-page', 'space-y-5']" :aria-label="setupMode ? 'Optional Plugins' : undefined" :aria-labelledby="setupMode || firstRun || sources ? undefined : 'library-sources-title'">
    <header v-if="!setupMode && !firstRun && !sources" class="market-hero">
      <h1 id="library-sources-title" class="page-title market-hero-title" tabindex="-1">Marketplace</h1>
      <p class="market-hero-text">Add game sources, artwork and tools to your Library.</p>
      <div v-if="!sourceSetup" class="market-hero-links">
        <RouterLink data-marketplace-library class="focus-ring market-hero-link" to="/apps">{{ libraryFlow ? 'Back to Library' : 'Open Library' }}</RouterLink>
        <button v-if="Array.isArray(catalog.repositories)" ref="repositoryButton" type="button" class="focus-ring market-hero-link" data-repository-manager
          :aria-expanded="showRepositories" :aria-controls="showRepositories ? 'market-repositories' : undefined" :disabled="busy" @click="toggleRepositories">Plugin Repositories</button>
      </div>
      <span class="polaris-mascot market-mascot" aria-hidden="true"></span>
    </header>
    <p v-else-if="setupMode" class="text-sm text-silver">Choose an artwork or metadata provider, add a game source, or continue without plugins. You can change these later in the Marketplace.</p>
    <RouterLink v-if="sourceSetup" data-setup-return class="focus-ring inline-flex min-h-11 items-center text-ice underline" to="/setup">{{ $t('guided.return_setup') }}</RouterLink>
    <!-- Inside Guided Setup a catalog that can't be read only takes the suggestion away; the step's own choices remain. -->
    <p v-if="(error || catalog.error) && !(firstRun && !firstRunRows.length) && !cardError" class="text-sm text-warning-bright" role="alert">{{ error || catalog.error }}</p>
    <p v-if="firstRun && !loading && !firstRunRows.length && (error || catalog.error || repositoryError)" class="text-sm text-support" role="status" data-first-run-unavailable>
      Suggestions are unavailable because Polaris could not read its plugin catalog. You can still browse all sources, add a game manually or finish setup.</p>
    <p v-if="loading" class="text-sm text-storm" role="status">Reading host catalog…</p>
    <template v-else>
      <MarketplaceRepositories v-if="showRepositories && !setupMode && !sourceSetup && !firstRun" id="market-repositories"
        :repositories="catalog.repositories || []" :revision="catalog.revision" :disabled="busy || !!unknown"
        :accept-browse="readOffers" :reload-catalog="reread" @busy-change="folderWorking" @close="toggleRepositories" />
      <!-- First run (#743): the launchers the host found explain a suggestion. Each card shows the exact access before its
           only write, Connect, and Review Games then waits in the Library for the player. -->
      <section v-if="firstRunRows.length" class="market-first-run" :aria-labelledby="`${statusId}-first-run`" data-first-run-suggestions>
        <!-- Inside Guided Setup the step's own heading is the h2, so this section and its cards sit one level below it. -->
        <component :is="firstRun ? 'h3' : 'h2'" :id="`${statusId}-first-run`" class="market-first-run-title">{{ shownSuggestions.length ? 'Suggested for This PC' : 'Your Game Sources' }}</component>
        <p v-if="shownSuggestions.length" class="text-sm text-support" data-suggestion-intro>{{ suggestionIntro }}</p>
        <div ref="suggestionList" class="market-first-run-list">
          <article v-for="row in shownSuggestions" :key="'suggest-' + row.id" class="market-suggestion" :data-suggestion="row.id" :data-launcher-presence="row.launcher_presence"
            :aria-labelledby="`${statusId}-suggest-${row.id}`">
            <header class="market-card-head">
              <PluginMark :id="row.id" kind="source"/>
              <div class="min-w-0">
                <component :is="firstRun ? 'h4' : 'h3'" :id="`${statusId}-suggest-${row.id}`" class="market-card-title">{{ displayName(row) }}</component>
                <p class="market-purpose">{{ purposes.source }}</p>
              </div>
            </header>
            <p :id="`${statusId}-reason-${row.id}`" class="market-suggestion-reason" data-suggestion-reason>{{ presenceMark(row) }}</p>
            <div :id="`${statusId}-access-${row.id}`" class="market-access" data-suggestion-access>
              <p class="market-access-label">Access You Approve</p>
              <p v-if="row.default_access">{{ row.default_access }}</p>
              <p>{{ row.access }}</p>
            </div>
            <p class="market-meta" data-plugin-meta>{{ row.publisher }} · v{{ row.version }}<template v-if="trustText(row)"> · {{ trustText(row) }}</template></p>
            <div class="market-actions">
              <Button type="button" size="lg" :disabled="busy" :aria-describedby="`${statusId}-reason-${row.id} ${statusId}-access-${row.id}`" data-suggestion-connect
                @click="connectSuggestion(row)">Connect {{ launcherSourceName(row) || displayName(row) }} games</Button>
              <button type="button" class="focus-ring market-reset" :disabled="busy" data-suggestion-dismiss @click="dismissSuggestion(row)">Not Now</button>
            </div>
            <details class="market-details" data-suggestion-details>
              <summary class="focus-ring">Details</summary>
              <!-- The capability line repeats much of the access above, so on a suggestion it waits here. -->
              <p v-if="purposeLine(row)" class="market-capability pb-2" data-suggestion-capability>{{ purposeLine(row) }}</p>
              <dl class="market-facts">
                <div><dt>Package ID</dt><dd class="market-mono">{{ row.id }}</dd></div>
                <div><dt>Version</dt><dd>{{ row.version }}</dd></div>
                <div><dt>Publisher</dt><dd>{{ row.publisher }}</dd></div>
                <div><dt>Catalog</dt><dd>{{ originText(row) }}</dd></div>
                <div v-if="row.installations?.length"><dt>Installation Types</dt><dd>{{ installationLabels(row).join(', ') }}</dd></div>
                <div><dt>SHA-256</dt><dd class="market-mono">{{ row.digest }}</dd></div>
              </dl>
            </details>
          </article>
          <article v-for="row in connectedRows" :key="'connected-' + row.id" class="market-suggestion" :data-suggestion-connected="row.id"
            :aria-labelledby="`${statusId}-connected-${row.id}`">
            <header class="market-card-head">
              <PluginMark :id="row.id" kind="source"/>
              <div class="min-w-0">
                <component :is="firstRun ? 'h4' : 'h3'" :id="`${statusId}-connected-${row.id}`" class="market-card-title">{{ activeSource(row) ? connectionTitle(row) : displayName(row) }}</component>
                <p v-if="!activeSource(row)" class="market-status">{{ statusText(row) }}</p>
              </div>
            </header>
            <p v-if="activeSource(row)" class="text-sm text-silver">Access granted. Choose which games to import.</p>
            <div class="market-actions">
              <RouterLink v-if="nextAction(row).startsWith('review')" data-suggestion-review class="focus-ring market-primary-link no-underline"
                :to="{ path: '/apps', query: nextAction(row) === 'review-setup' ? { setup: 'review', source: row.id } : { import: 'review', source: row.id } }">Review {{ displayName(row) }} Games</RouterLink>
              <Button v-else-if="nextAction(row) === 'grant'" type="button" size="lg" :disabled="busy" @click="change('grant', row.id, $event)">Grant Access</Button>
              <Button v-else-if="nextAction(row) === 'enable'" type="button" size="lg" :disabled="busy" @click="change('enable', row.id, $event)">Connect Source</Button>
            </div>
          </article>
        </div>
      </section>
      <!-- The Library's Sources view (#758): every game source in one place. The launchers the host found and the
           sources that need none show the package, its access and its catalog before Connect, their only write.
           An installed source shows its own state; Find runs that source's discovery once, in the Library. -->
      <div v-if="sources && !unknown" ref="sourceList" class="space-y-6" data-source-list>
        <div v-if="repositoryError" role="group" aria-label="Plugin Catalog Availability" class="market-notice surface-subtle" data-source-offline>
          <div role="status" class="min-w-0 flex-1 basis-48 space-y-1">
            <p class="text-sm font-semibold text-ice">Plugin catalog unavailable</p>
            <p class="text-sm text-silver">Your connected sources still work. Try again to see the sources you can add.</p>
          </div>
          <Button type="button" variant="outline" size="lg" :disabled="busy" data-source-retry @click="refresh">Try Again</Button>
        </div>
        <!-- A refused change leaves the index unconfirmed: the next Connect waits for a fresh, read-only browse. -->
        <div v-if="recheck" ref="notice" role="group" aria-label="Plugin Check" class="market-notice surface-subtle" data-source-recheck>
          <div role="status" class="min-w-0 flex-1 basis-48 space-y-1">
            <p class="text-sm font-semibold text-ice">Plugin check incomplete</p>
            <p class="text-sm text-silver">Browse again before you connect or update a source.</p>
          </div>
          <Button type="button" variant="outline" size="lg" :disabled="busy" @click="refresh">Browse Again</Button>
        </div>
        <p v-if="!repositoryError && noLauncher" class="text-sm text-support" data-source-none>Polaris didn’t find Steam, Heroic or Lutris on this PC. You can still connect ROM folders or your Linux game shortcuts, or browse all sources.</p>
        <section v-for="group in sourceGroups" :key="group.key" class="market-first-run" :aria-labelledby="`${statusId}-group-${group.key}`" :data-source-group="group.key">
          <h3 :id="`${statusId}-group-${group.key}`" class="market-first-run-title">{{ group.title }}</h3>
          <div class="market-first-run-list market-source-list">
            <article v-for="row in group.rows" :key="'source-' + row.id" class="market-suggestion" :class="{ 'market-source-off': row.installed && !activeSource(row) }"
              :data-source-card="row.id" :data-source-state="sourceState(row)" :data-launcher-presence="launcherHint(row) || undefined" :aria-labelledby="`${statusId}-source-${row.id}`">
              <header class="market-card-head">
                <PluginMark :id="row.id" kind="source"/>
                <div class="min-w-0">
                  <h4 :id="`${statusId}-source-${row.id}`" class="market-card-title">{{ displayName(row) }}</h4>
                  <p v-if="row.installed" class="market-status" data-source-status>{{ statusText(row) }}</p>
                  <p v-else class="market-purpose">{{ purposes.source }}</p>
                </div>
              </header>
              <template v-if="!row.installed">
                <p :id="`${statusId}-why-${row.id}`" class="market-suggestion-reason" data-source-reason>{{ presenceMark(row) || purposeLine(row) }}</p>
                <div :id="`${statusId}-allow-${row.id}`" class="market-access" data-source-access>
                  <p class="market-access-label">Access You Approve</p>
                  <p v-if="row.default_access">{{ row.default_access }}</p>
                  <p>{{ row.access }}</p>
                </div>
                <p class="market-meta" data-plugin-meta>{{ row.publisher }} · v{{ row.version }}<template v-if="trustText(row)"> · {{ trustText(row) }}</template> · Compatible</p>
                <div class="market-actions">
                  <Button type="button" size="lg" :disabled="busy" :aria-describedby="`${statusId}-why-${row.id} ${statusId}-allow-${row.id}`" :data-source-connect="row.id"
                    @click="connectSource(row, $event)">{{ connectLabel(row) }}</Button>
                </div>
                <details class="market-details" data-source-details>
                  <summary class="focus-ring">Details</summary>
                  <p v-if="presenceMark(row) && purposeLine(row)" class="market-capability pb-2">{{ purposeLine(row) }}</p>
                  <dl class="market-facts">
                    <div><dt>Package ID</dt><dd class="market-mono">{{ row.id }}</dd></div>
                    <div><dt>Version</dt><dd>{{ row.version }}</dd></div>
                    <div><dt>Publisher</dt><dd>{{ row.publisher }}</dd></div>
                    <div><dt>Catalog</dt><dd>{{ originText(row) }}</dd></div>
                    <div><dt>Compatibility</dt><dd>Catalog API {{ row.api }}. This host supports {{ catalog.host_api }}.</dd></div>
                    <div v-if="row.installations?.length"><dt>Installation Types</dt><dd>{{ installationLabels(row).join(', ') }}</dd></div>
                    <div><dt>SHA-256</dt><dd class="market-mono">{{ row.digest }}</dd></div>
                  </dl>
                </details>
              </template>
              <template v-else>
                <p v-if="row.id === 'rom-folders' && activeSource(row) && romFolders !== null" class="text-sm text-silver" data-source-rom-folders>{{ romFolders ? `${romFolders} ${romFolders === 1 ? 'folder' : 'folders'}` : 'No folders yet' }}</p>
                <p v-if="hasUpdate(row)" class="market-update" data-plugin-update>Update Available · v{{ offeredVersion(row) }}</p>
                <div class="market-actions">
                  <Button v-if="sourceNext(row) === 'add-folder'" type="button" size="lg" :disabled="busy" data-source-rom-add @click="emit('find', row.id, { heading: sourceReviewTitle(row), folders: true })">Add a ROM Folder</Button>
                  <Button v-else-if="sourceNext(row) === 'find'" type="button" size="lg" :disabled="busy" :data-source-find="row.id" @click="emit('find', row.id, { heading: sourceReviewTitle(row) })">{{ findLabel(row) }}</Button>
                  <Button v-else-if="sourceNext(row) === 'grant'" type="button" size="lg" :disabled="busy" :data-source-grant="row.id" @click="changeSource('grant', row, $event)">Grant Access</Button>
                  <Button v-else-if="sourceNext(row) === 'enable'" type="button" size="lg" :disabled="busy" :data-source-enable="row.id" @click="changeSource('enable', row, $event)">Connect Source</Button>
                  <button v-if="sourceNext(row) === 'find' && row.id === 'rom-folders'" type="button" class="focus-ring market-reset" :disabled="busy" data-source-rom-manage
                    @click="emit('find', row.id, { heading: sourceReviewTitle(row), folders: true })">Manage ROM Folders</button>
                  <RouterLink v-if="hasUpdate(row)" class="focus-ring market-secondary-link no-underline" :data-source-update="row.id" :to="manageRoute(row)">Review Update</RouterLink>
                  <RouterLink class="focus-ring market-secondary-link no-underline" :data-source-manage="row.id" :to="manageRoute(row)" :aria-describedby="`${statusId}-source-${row.id}`">Manage</RouterLink>
                </div>
              </template>
              <p v-if="cardError && errorFor === row.id" class="text-sm text-warning-bright" role="alert" :data-source-error="row.id">{{ error }}</p>
            </article>
          </div>
        </section>
        <slot name="after-sources" />
        <section class="market-first-run" :aria-labelledby="`${statusId}-artwork`" data-source-artwork>
          <h3 :id="`${statusId}-artwork`" class="market-first-run-title">Art &amp; Metadata</h3>
          <template v-if="artworkOrder.length">
            <p class="text-sm text-support">Polaris checks these artwork sources in this order. Your saved choices come first.</p>
            <ol class="market-artwork-order" data-source-artwork-order>
              <li v-for="(row, index) in artworkOrder" :key="row.id" :data-source-artwork="row.id">
                <span class="market-artwork-rank" aria-hidden="true">{{ index + 1 }}</span>
                <span class="min-w-0"><span class="market-artwork-name">{{ displayName(row) }}</span><span v-if="!(row.enabled && row.granted)" class="text-sm text-support"> · Access off</span></span>
              </li>
            </ol>
          </template>
          <p v-else class="text-sm text-support" data-source-artwork-none>No artwork sources are installed.</p>
          <RouterLink class="focus-ring market-secondary-link no-underline self-start" data-source-artwork-edit :to="{ path: '/plugins', query: { filter: 'artwork', from: 'library' } }">{{ artworkOrder.length > 1 ? 'Change Order' : 'Browse Art & Metadata' }}</RouterLink>
        </section>
      </div>
      <template v-if="!firstRun && !sources">
      <ArtworkAutofill v-if="filter === 'artwork' && !setupMode && !sourceSetup && !unknown && catalog.host_api >= 13"
        ref="automaticPanel" :revision="catalog.revision" :key-ready="artworkKey === true" :disabled="busy"
        @working="folderWorking" @saved="overlaySaved" />
      <div class="market-toolbar">
        <div ref="filterBar" class="market-filters" role="group" aria-label="Filter Plugins">
          <button v-for="(label, key) in filters" :key="key" type="button" class="focus-ring market-filter" :data-filter="key" :aria-label="label" :aria-description="key === 'installed' && !unknown ? `${catalog.packages.length} installed ${catalog.packages.length === 1 ? 'plugin' : 'plugins'}` : undefined" :aria-pressed="filter === key" @click="filter = key">{{ label }}<span v-if="key === 'installed' && !setupMode && !sourceSetup && !unknown" class="market-filter-count" aria-hidden="true">({{ catalog.packages.length }})</span></button>
        </div>
        <div class="market-search-field">
          <svg class="market-search-icon" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true"><path stroke-linecap="round" d="m21 21-4.4-4.4M17 10.5a6.5 6.5 0 1 1-13 0 6.5 6.5 0 0 1 13 0Z"/></svg>
          <input ref="searchField" v-model.trim="query" type="search" class="app-editor-input market-search" aria-label="Search Plugins" placeholder="Search plugins" />
          <button v-if="query" type="button" class="focus-ring market-clear" data-market-clear @click="clearSearch">Clear Search</button>
        </div>
      </div>
      </template>
      <div v-if="unknown" ref="notice" role="group" aria-label="Plugin Status" class="market-notice surface-subtle">
        <div role="status" class="min-w-0 flex-1 basis-48 space-y-1">
          <p class="text-sm font-semibold text-ice">Plugin status unknown</p>
          <p class="text-sm text-silver">Your last change may have been saved, but the host could not confirm it. Refresh status before changing plugins.</p>
        </div>
        <Button type="button" variant="outline" size="lg" :disabled="busy" @click="refresh">Refresh Status</Button>
      </div>
      <div v-else-if="repositoryError && !firstRun && !sources" ref="notice" role="group" aria-label="Plugin Catalog Availability" class="market-notice surface-subtle">
        <div role="status" class="min-w-0 flex-1 basis-48 space-y-1">
          <p class="text-sm font-semibold text-ice">Plugin catalog unavailable</p>
          <p v-if="inventory.some(row => row.origin === 'bundled' && row.included)" class="text-sm text-silver">Plugins included with Polaris are available offline.</p>
          <p v-else-if="setupMode" class="text-sm text-silver">Skip this step and add plugins later.</p>
          <p v-else-if="catalog.packages.length" class="text-sm text-silver">You can still manage your installed plugins.</p>
          <p v-else class="text-sm text-silver">Try again to see which plugins are available.</p>
        </div>
        <Button type="button" variant="outline" size="lg" :disabled="busy" @click="refresh">Try Again</Button>
      </div>
      <div v-else-if="recheck && !sources" ref="notice" role="group" aria-label="Plugin Check" class="market-notice surface-subtle">
        <div role="status" class="min-w-0 flex-1 basis-48 space-y-1">
          <p class="text-sm font-semibold text-ice">Plugin check incomplete</p>
          <p class="text-sm text-silver">Some plugins could not be checked against the current repository. Browse again before you install or update.</p>
        </div>
        <Button type="button" variant="outline" size="lg" :disabled="busy" @click="refresh">Browse Again</Button>
      </div>
      <template v-if="!firstRun && !sources">
      <p v-if="filter !== 'builtin'" class="market-expectation" data-market-expectation>{{ inventory.some(row => row.origin === 'community') ? 'Review community plugins before granting access.' : 'Adding a plugin grants the access shown on its card.' }} You choose which games to import in your Library.</p>
      <div v-if="!cards.length && !builtInCards.length && (!repositoryError || filter === 'installed')" class="market-empty" data-market-empty>
        <p class="text-sm text-support">{{ filter === 'installed' ? 'No installed plugins match.' : 'No plugins match this view.' }}</p>
        <div v-if="query || filter !== initialView" class="flex flex-wrap gap-2">
          <button v-if="query" type="button" class="focus-ring market-reset" @click="clearSearch">Clear Search</button>
          <button v-if="filter !== 'all'" type="button" class="focus-ring market-reset" data-market-show-all @click="showAll">Show All Plugins</button>
        </div>
      </div>
      <div ref="shelf" class="market-shelf">
        <template v-for="group in cardGroups" :key="group.key">
        <h2 v-if="group.title" class="market-group-title" :data-plugin-group="group.key">{{ group.title }}</h2>
        <article v-for="row in group.rows" :key="cardKey(row)" class="market-card" :class="`market-card-${row.kind}`" tabindex="-1" :data-plugin="row.id" :data-source-id="row.source_id" :data-kind="row.kind" :data-installed="row.installed && !unknown ? 'true' : undefined"
          :aria-label="displayName(row)" :aria-describedby="row.installed || unknown ? `${statusId}-${cardKey(row)}` : undefined">
          <header class="market-card-head">
            <PluginMark :id="row.id" :kind="row.kind"/>
            <div class="min-w-0">
              <div class="market-title-line">
                <h3 class="market-card-title" data-plugin-title>{{ displayName(row) }}</h3>
                <span v-if="row.installed && !unknown" class="market-installed" data-installed-mark><span aria-hidden="true">✓</span> {{ row.kind === 'source' ? 'Source Installed' : 'Installed' }}</span>
              </div>
              <p class="market-purpose" data-plugin-purpose>{{ purposes[row.kind] }}<span v-if="row.included" data-included> · Included with Polaris</span></p>
            </div>
          </header>
          <p v-if="!row.installed && row.installable && presenceMark(row)" class="market-presence" data-launcher-presence-mark>{{ presenceMark(row) }}</p>
          <p v-if="purposeLine(row)" class="market-capability" data-plugin-capability>{{ purposeLine(row) }}</p>
          <p v-if="row.origin === 'community'" class="market-meta" data-community-origin>Community Repository · {{ row.repository_url }}</p>
          <div class="market-access" data-plugin-access>
            <p class="market-access-label">Access</p>
            <p v-if="row.default_access">{{ row.default_access }}</p>
            <p>{{ row.access || (row.origin === 'community' ? 'Review this plugin to see the access it requests.' : 'The host could not verify this package’s requested access.') }}</p>
          </div>
          <p v-if="row.publisher" class="market-meta" data-plugin-meta>{{ row.publisher }} · v{{ row.version }}<template v-if="trustText(row)"> · {{ trustText(row) }}</template></p>
          <p v-if="row.installed || unknown" :id="`${statusId}-${cardKey(row)}`" class="market-status">{{ statusText(row) }}</p>
          <p v-else-if="installedElsewhere(row)" class="text-sm text-support">A plugin with this ID is installed from another source.</p>
          <p v-else-if="!row.installable && !(row.origin === 'community' && row.compatible)" class="text-xs text-warning-bright">{{ row.unchecked ? 'Could not check this plugin.' : row.compatible === false ? 'Incompatible with this host.' : 'Not available to install.' }}</p>
          <p v-if="!setupMode && row.installed && !quietInstall(row) && hasUpdate(row)" class="market-update" data-plugin-update>Update Available · v{{ offeredVersion(row) }}</p>
          <p v-for="line in (!setupMode && row.installed && !quietInstall(row) && hasUpdate(row) ? storeChangeLines(row, offeredRow(row)) : [])" :key="line" class="text-sm text-silver" data-store-changes>{{ line }}</p>
          <p v-if="keyState(row)" class="text-sm text-support" data-artwork-key-state>{{ keyState(row) }}</p>
          <p v-if="diagnostics[row.id]" class="text-sm text-support">{{ inputs[diagnostics[row.id]] }}</p>
          <SteamLibraryFolders v-if="!setupMode && !unknown && row.installed && row.enabled && row.granted && row.library_folders"
            :revision="catalog.revision" :disabled="busy" :refresh-catalog="load" @working="folderWorking" />
          <SteamArtworkAccounts v-if="!setupMode && !unknown && row.steam_account_artwork && row.installed && row.enabled && row.granted"
            :revision="catalog.revision" :disabled="busy" :refresh-catalog="load" @working="folderWorking" />
          <div v-if="!unknown" class="market-actions">
            <Button v-if="!row.installed && installedElsewhere(row)" variant="outline" type="button" size="lg" @click="showInstalled(row.id)">View Installed Plugin</Button>
            <Button v-else-if="!row.installed && row.origin === 'community'" type="button" size="lg" :disabled="busy || !row.compatible" data-community-review @click="openReview(row, $event)">Review Plugin</Button>
            <Button v-else-if="!row.installed" type="button" size="lg" :disabled="busy || !row.installable" @click="installRepository(row, $event)">{{ installLabel(row) }}</Button>
            <template v-else>
              <Button v-if="nextAction(row) === 'update'" data-review-update type="button" size="lg" :disabled="busy" @click="openReview(row, $event)">Review Update</Button>
              <Button v-else-if="nextAction(row) === 'grant'" type="button" size="lg" :disabled="busy" @click="change('grant', row.id, $event)">Grant Access</Button>
              <Button v-else-if="nextAction(row) === 'enable'" type="button" size="lg" :disabled="busy" @click="change('enable', row.id, $event)">{{ row.kind === 'source' ? 'Connect Source' : 'Enable' }}</Button>
              <RouterLink v-else-if="nextAction(row) === 'review-setup'" data-setup-review
                class="focus-ring market-primary-link no-underline" :to="{path:'/apps', query:{setup:'review',source:row.id}}">{{ reviewLabel(row, $t('guided.review')) }}</RouterLink>
              <RouterLink v-else-if="nextAction(row) === 'review-library'" data-library-review
                class="focus-ring market-primary-link no-underline" :to="{path:'/apps', query:{import:'review',source:row.id}}">{{ reviewLabel(row) }}</RouterLink>
              <MangoHudGames v-else-if="nextAction(row) === 'overlay'" @saved="overlaySaved" />
              <RouterLink v-else-if="nextAction(row) === 'save-backups'" data-save-backups-open class="focus-ring market-primary-link no-underline"
                to="/apps">Choose a Game in Library</RouterLink>
              <Button v-else-if="nextAction(row) === 'summary'" type="button" size="lg" :disabled="busy || row.state !== 'enabled'" @click="run(row.id, $event)">Show Summary</Button>
              <Button v-else-if="nextAction(row) === 'artwork-key' && keyEditor !== row.id" data-artwork-key-setup type="button" size="lg"
                :disabled="busy" @click="openKey(row.id)">Set Up Artwork Key</Button>
              <RouterLink v-else-if="nextAction(row) === 'artwork-batch'" data-art-import-open-library class="focus-ring market-primary-link" :to="artworkRoute(row)">{{ needsArtworkKey(row) ? 'Import Artwork' : 'Import Artwork & Details' }}</RouterLink>
              <RouterLink v-else-if="nextAction(row) === 'group-sources'" data-library-by-source class="focus-ring market-primary-link" :to="{path:'/apps', query:{group:'source'}}">Browse Library by Source</RouterLink>
              <RouterLink v-if="alsoAction(row) === 'review-setup'" data-setup-review
                class="focus-ring market-secondary-link no-underline" :to="{path:'/apps', query:{setup:'review',source:row.id}}">{{ reviewLabel(row, $t('guided.review')) }}</RouterLink>
              <RouterLink v-else-if="alsoAction(row) === 'review-library'" data-library-review
                class="focus-ring market-secondary-link no-underline" :to="{path:'/apps', query:{import:'review',source:row.id}}">{{ reviewLabel(row) }}</RouterLink>
              <Button v-else-if="alsoAction(row) === 'update'" data-review-update type="button" variant="outline" size="lg" :disabled="busy" @click="openReview(row, $event)">Review Update</Button>
              <RouterLink v-else-if="nextAction(row) === 'update' && canImportArt(row)" data-art-import-open-library class="focus-ring market-secondary-link" :to="artworkRoute(row)">Import Artwork</RouterLink>
            </template>
          </div>
          <ArtworkKeyEditor v-if="keyEditor === row.id && needsArtworkKey(row)" @saved="finishKey(row.id, $event)" @cancel="finishKey(row.id)" />
          <details v-if="!unknown && row.installed" class="market-manage" data-plugin-manage>
            <summary class="focus-ring">Manage Plugin</summary>
            <div class="market-manage-actions">
              <Button v-if="!setupMode && quietInstall(row) && hasUpdate(row)" data-review-update type="button" variant="outline" :disabled="busy" @click="openReview(row, $event)">Review Update</Button>
              <Button v-if="nextAction(row) !== 'enable'" type="button" variant="outline" :disabled="busy" @click="change(row.enabled ? 'disable' : 'enable', row.id, $event)">{{ row.kind === 'source' ? (row.enabled ? 'Disconnect Source' : 'Connect Source') : (row.enabled ? 'Disable' : 'Enable') }}</Button>
              <Button v-if="nextAction(row) !== 'grant'" type="button" variant="outline" :disabled="busy" @click="change(row.granted ? 'revoke' : 'grant', row.id, $event)">{{ row.granted ? 'Revoke Access' : 'Grant Access' }}</Button>
              <Button v-if="!setupMode && row.kind === 'source' && row.enabled && row.granted" type="button" variant="outline" :disabled="busy" @click="diagnose(row.id, $event)">Check Source Files</Button>
              <Button v-if="row.kind === 'artwork' && catalog.order.indexOf(row.id) > 0" type="button" variant="outline" :disabled="busy" @click="change('priority', row.id, $event)">Move Up</Button>
              <Button v-if="row.kind === 'artwork' && row.api === 13 && !setupMode && !sourceSetup" type="button" variant="outline"
                :disabled="busy" data-open-artwork-autofill @click="openAutomaticArtwork">Automatic Artwork</Button>
              <Button v-if="needsArtworkKey(row) && !setupMode && keyEditor !== row.id && (artworkKey || nextAction(row) !== 'artwork-key')" data-artwork-key-change
                type="button" variant="outline" :disabled="busy" @click="openKey(row.id)">{{ artworkKey ? 'Change Artwork Key' : 'Set Up Artwork Key' }}</Button>
              <MangoHudGames v-if="!setupMode && row.tool === 'per-game-mangohud' && row.state === 'enabled' && nextAction(row) !== 'overlay'" @saved="overlaySaved" />
              <Button v-else-if="!setupMode && row.kind === 'tool' && !row.tool && nextAction(row) !== 'summary'" type="button" variant="outline" :disabled="busy || row.state !== 'enabled'" @click="run(row.id, $event)">Show Summary</Button>
              <Button type="button" variant="outline" class="market-uninstall" :disabled="busy" @click="change('remove', row.id, $event)">Uninstall</Button>
            </div>
          </details>
          <dl v-if="row.installed && results[row.id]" class="text-sm text-silver" aria-live="polite">
            <div v-for="(count, group) in results[row.id].groups" :key="group" class="flex gap-3"><dt>{{ group }}</dt><dd>{{ count }}</dd></div>
            <div class="flex gap-3 font-semibold"><dt>Total Published</dt><dd>{{ results[row.id].total }}</dd></div>
          </dl>
          <details class="market-details" data-plugin-details>
            <summary class="focus-ring">Details</summary>
            <dl class="market-facts">
              <div v-if="row.name !== displayName(row)"><dt>Package Name</dt><dd>{{ row.name }}</dd></div>
              <div v-if="declaredStores(row).length"><dt>Stores</dt><dd>{{ declaredStores(row).map(storeLabel).join(', ') }}</dd></div>
              <div v-if="row.installations?.length"><dt>Installation Types</dt><dd>{{ installationLabels(row).join(', ') }}</dd></div>
              <div><dt>Package ID</dt><dd class="market-mono">{{ row.id }}</dd></div>
              <div v-if="row.digest"><dt>SHA-256</dt><dd class="market-mono">{{ row.digest }}</dd></div>
            </dl>
          </details>
        </article>
        </template>
      </div>
      <section v-if="setupKey && !loading && !hasSteamGridCard" class="surface-subtle space-y-2 p-4" data-key-fallback>
        <h2 class="section-title">SteamGridDB</h2>
        <ArtworkKeyEditor v-if="keyEditor === 'steamgriddb'" @saved="finishKey('steamgriddb', $event)" @cancel="finishKey('steamgriddb')" />
        <Button v-else ref="fallbackKeyButton" type="button" variant="outline" data-artwork-key-setup @click="openKey('steamgriddb')">{{ artworkKey ? 'Change Artwork Key' : 'Set Up Artwork Key' }}</Button>
      </section>
      <p v-if="filter !== 'builtin' && cards.some(priorityText)" class="text-sm text-support">Polaris checks connected artwork sources in priority order. Open Artwork &amp; Details on a game to review pictures and game information. Your saved choices come first.</p>
      <section v-if="builtInCards.length" class="market-built-ins" aria-labelledby="built-in-heading" data-built-in-features>
        <h2 id="built-in-heading" class="section-title">{{ $t('guided.built_in') }}</h2>
        <p class="text-sm text-support">Included with Polaris. Nothing to install.</p>
        <div class="market-shelf">
          <div v-for="item in builtInCards" :key="item.id" class="market-card market-card-builtin" :data-built-in="item.id">
            <header class="market-card-head">
              <PluginMark :id="item.id" kind="builtin"/>
              <div class="min-w-0">
                <h3 class="market-card-title">{{ item.title }}</h3>
                <p class="market-purpose">Built-In</p>
              </div>
            </header>
            <p class="market-capability">{{ item.text }}</p>
            <p v-if="item.note" class="text-sm text-support">{{ $t(item.note) }}</p>
            <div class="market-actions"><RouterLink class="focus-ring settings-action-button settings-action-button-secondary no-underline" :to="item.to">{{ $t(item.action) }}</RouterLink></div>
          </div>
        </div>
      </section>
      <details v-if="!setupMode && filter !== 'builtin'" class="market-file surface-subtle space-y-3 p-4">
        <summary class="focus-ring cursor-pointer text-sm font-semibold text-silver">Install or Update from a JSON File</summary>
        <label class="block text-sm text-silver">Local Package
          <input type="file" accept=".json,application/json" class="app-editor-input mt-1" :disabled="busy" @change="selectFile" />
        </label>
        <label class="block text-sm text-silver">SHA-256 from an Independent Source
          <input v-model.trim="pin" maxlength="64" class="app-editor-input app-editor-input-mono mt-1" :disabled="busy" @input="pending = null" />
        </label>
        <Button variant="outline" size="sm" :disabled="busy || !file" @click="openReview(null, $event)">Review Package</Button>
      </details>
      <section v-if="pending" class="surface-subtle space-y-3 border border-ice/40 p-4" aria-live="polite" data-package-review>
        <h3 ref="reviewHeading" tabindex="-1" class="w-fit scroll-mt-4 font-semibold text-silver focus:outline-none">{{ updating ? 'Review Update' : 'Review Install' }} · {{ displayName(pending.info) }}</h3>
        <p v-if="pending.info.origin === 'community'" class="market-meta" data-review-repository>Community Repository · {{ pending.info.repository_url }}<br>{{ pending.info.publisher }} · v{{ pending.info.version }}</p>
        <template v-if="updating && installedPending">
          <p class="text-sm text-silver" data-update-versions>{{ displayName(installedPending) }} {{ installedPending.version }} → {{ pending.info.version }}</p>
          <dl v-if="sourceCapability(installedPending) || sourceCapability(pending.info)" class="market-compare" data-update-compare>
            <div><dt>Finds Now</dt><dd>{{ sourceCapability(installedPending) }}</dd></div>
            <div><dt>Finds After Update</dt><dd>{{ sourceCapability(pending.info) }}</dd></div>
          </dl>
          <p v-for="line in storeChangeLines(installedPending, pending.info)" :key="line" class="text-sm text-silver" data-store-changes>{{ line }}</p>
        </template>
        <p v-else-if="sourceCapability(pending.info)" class="text-sm text-silver">{{ sourceCapability(pending.info) }}</p>
        <!-- What the player decides comes first: the access asked for, and what happens to the access granted now. -->
        <div class="market-access" data-update-access>
          <p class="market-access-label">Access</p>
          <dl v-if="updating && installedPending" class="market-compare">
            <div><dt>Current Access</dt><dd><span v-if="installedPending.default_access" class="block">{{ installedPending.default_access }}</span>{{ installedPending.access }}</dd></div>
            <div><dt>Requested Access</dt><dd><span v-if="pending.info.default_access" class="block">{{ pending.info.default_access }}</span>{{ pending.info.access }}</dd></div>
          </dl>
          <template v-else>
            <p v-if="pending.info.default_access">{{ pending.info.default_access }}</p>
            <p>Requested Access · {{ pending.info.access }}</p>
          </template>
          <p v-if="updating" data-update-grant>Updating turns this package’s access off. Grant access again separately when you’re ready. Cancel keeps the current version and access.</p>
          <p v-else>Choose whether to grant access after installation.</p>
        </div>
        <p v-if="!pending.info.compatible" class="text-sm text-warning-bright" data-package-blocker>Requires Catalog API {{ pending.info.api }}. This host supports {{ catalog.host_api }}.</p>
        <p v-else-if="pending.info.trust === 'unreviewed'" class="text-sm text-warning-bright" data-package-blocker>This package is unreviewed, so it can’t be installed. Supply its SHA-256 from an independent source.</p>
        <details class="market-details" data-update-package-details>
          <summary class="focus-ring">Package Details</summary>
          <div class="market-facts space-y-1">
            <p class="text-sm text-silver" data-package-provenance>{{ pending.info.publisher }} · v{{ pending.info.version }} · {{ originText(pending.info) }}<template v-if="trustText(pending.info) !== originText(pending.info)"> · {{ trustText(pending.info) }}</template></p>
            <p v-if="pending.info.compatible" class="text-sm text-silver">Requires Catalog API {{ pending.info.api }}. This host supports {{ catalog.host_api }}.</p>
            <p class="break-all text-xs text-storm">SHA-256 {{ pending.info.digest }}</p>
          </div>
        </details>
        <div class="flex gap-2">
          <Button variant="primary" size="sm" :disabled="busy || !!unknown || !pending.info.compatible || pending.info.trust === 'unreviewed'" @click="apply">{{ updating ? 'Update Package' : 'Install Package' }}</Button>
          <Button variant="ghost" size="sm" :disabled="busy" @click="cancelReview">Cancel</Button>
        </div>
      </section>
      </template>
    </template>
  </section>
</template>

<script setup>
import { computed, inject, nextTick, onBeforeUnmount, onMounted, ref, useId, watch } from 'vue'
import { routerKey } from 'vue-router'
import Button from './Button.vue'
import { readSetupFact } from '../guided-setup.js'
import PluginMark from './PluginMark.vue'
import SteamLibraryFolders from './SteamLibraryFolders.vue'
import SteamArtworkAccounts from './SteamArtworkAccounts.vue'
import MangoHudGames from './MangoHudGames.vue'
import ArtworkKeyEditor from './ArtworkKeyEditor.vue'
import ArtworkAutofill from './ArtworkAutofill.vue'
import MarketplaceRepositories from './MarketplaceRepositories.vue'
import { useToast } from '../composables/useToast.js'
import { catalogRequest, notifyPluginChange, packageBytes, trustLabels, watchPluginChanges } from '../library-catalog.js'
import { pluginDisplayName } from '../plugin-presentation.js'
import { CATEGORIES, PURPOSES, declaredStores, installationLabels, launcherSourceName, purposeLine, searchText, sourceCapability, storeLabel } from '../marketplace-capability.js'
import { declineSuggestion, declinedSuggestions, launcherHint, polarisCatalog, presenceKey, presenceMark } from '../marketplace-suggestions.js'
import { storeChangeLines } from '../marketplace-store-changes.js'
import { readConfigOrNull } from '../config-cache.js'

const purposes = PURPOSES
const displayName = row => pluginDisplayName(row || {})
// libraryFlow: opened from Library's Add a Source. initialFilter: a category named in the link.
// focusPlugin: the card to bring into view on arrival, such as SteamGridDB after its key was saved.
// firstRun: only the suggestions and connected sources, inside Guided Setup's Choose What to Play.
// sources: the Library's Sources view (#758), the game sources only, with Find in place of Review Games.
const props = defineProps({ setupMode: Boolean, sourceSetup: Boolean, libraryFlow: Boolean, artworkFlow: Boolean, firstRun: Boolean, sources: Boolean, initialFilter: { type: String, default: '' }, focusPlugin: { type: String, default: '' }, setupKey: Boolean, keyReturn: Object })
// shown: the IDs in the first-run section right now, suggested or connected. dismissed: Not Now left no suggestion to focus.
// find: (id, { heading, folders }) the player asked to find a connected source's games, or to add a ROM folder.
// changed: a source's install, access or connection changed here.
const emit = defineEmits(['busy-change', 'shown', 'dismissed', 'find', 'changed'])
const { toast } = useToast()
const router = inject(routerKey, null)
let onPage = true
onBeforeUnmount(() => { onPage = false })
const filters = computed(() => ({ all: 'All Plugins', installed: 'Installed', ...CATEGORIES,
  ...(props.setupMode || props.sourceSetup ? {} : { builtin: 'Built-In' }) }))
const filterBar = ref(null), searchField = ref(null), statusId = useId()
const repositoryButton = ref(null), showRepositories = ref(false)
async function toggleRepositories() {
  showRepositories.value = !showRepositories.value
  if (!showRepositories.value) {
    await nextTick()
    repositoryButton.value?.focus()
  }
}
const startingFilter = () => props.sourceSetup || props.firstRun ? 'source' : props.setupMode ? 'artwork' : filters.value[props.initialFilter] ? props.initialFilter : 'all'
const initialView = computed(startingFilter)
const filter = ref(startingFilter()), query = ref('')
const automaticPanel = ref(null)
async function openAutomaticArtwork() {
  filter.value = 'artwork'
  await nextTick()
  automaticPanel.value?.focus()
}
const hostPlatform = ref('')
const browserNotBuilt = ref(false)
watch(() => [props.sourceSetup, props.initialFilter], () => { filter.value = startingFilter(); query.value = '' })
// Resetting a view is read-only: it changes what the page shows, never what the host has installed.
function clearSearch() {
  query.value = ''
  nextTick(() => searchField.value?.focus())
}
function showAll() {
  filter.value = 'all'
  nextTick(() => filterBar.value?.querySelector('button[aria-pressed="true"]')?.focus())
}
const activeSource = row => row.kind === 'source' && row.installed && row.enabled && row.granted && row.state === 'enabled'
const connected = row => activeSource(row) && !busy.value && !unknown.value
function connectionTitle(row) {
  const name = launcherSourceName(row)
  return name ? `${name} games connected` : `${displayName(row)} connected`
}
function reviewLabel(row, fallback = 'Review Games') {
  const name = launcherSourceName(row)
  return name ? `Review ${name} Games` : fallback
}
// Only an install or update the player started here can leave an unfinished access step.
const pendingAccess = ref(null)
function quietInstall(row) {
  if (!row.installed || (row.enabled && row.granted)) return false
  const step = pendingAccess.value
  return !row.enabled || !step || step.id !== row.id || step.digest !== row.digest || step.revision !== catalog.value.revision
}
// Where Review Games goes for a connected source: back to Guided Setup's review, or to the Library's.
const reviewKind = row => !connected(row) || props.setupMode ? '' : props.sourceSetup || props.firstRun ? 'review-setup' : 'review-library'
// One prominent next step per installed card; everything else is under Manage Plugin. An offered update
// never takes away the source the player already uses: Review Games stays beside it, and leads when the
// player came from Library or Guided Setup to review games.
function nextAction(row) {
  if (!row.installed || unknown.value || quietInstall(row)) return ''
  const update = !props.setupMode && hasUpdate(row)
  if (update && reviewKind(row) && (props.sourceSetup || props.libraryFlow || props.firstRun)) return reviewKind(row)
  if (update) return 'update'
  if (['incompatible', 'unreviewed'].includes(row.state)) return ''
  if (!row.granted) return 'grant'
  if (!row.enabled) return 'enable'
  if (!props.setupMode && needsArtworkKey(row) && artworkKey.value !== true) return 'artwork-key'
  if (canImportArt(row)) return 'artwork-batch'
  if (reviewKind(row)) return reviewKind(row)
  if (!props.setupMode && row.id === 'library-summary' && row.group_by === 'source') return 'group-sources'
  if (row.kind === 'tool' && !props.setupMode) return row.tool === 'per-game-mangohud' ? 'overlay' : row.tool === 'ludusavi-save-backups' ? 'save-backups' : 'summary'
  return ''
}
// The step shown beside the primary one: Review Games beside Review Update, or Review Update beside Review Games.
function alsoAction(row) {
  const next = nextAction(row)
  if (next === 'update') return reviewKind(row)
  if (next.startsWith('review') && !props.setupMode && hasUpdate(row)) return 'update'
  return ''
}
const inputs = { available: 'Launcher metadata found.', missing: 'Launcher metadata is missing.', denied: 'The host cannot read the launcher metadata.', unavailable: 'Launcher metadata could not be inspected.' }
const catalog = ref({ packages: [], available: [], order: [], sources: {} })
const loading = ref(true), busy = ref(false), error = ref('')
function folderWorking(value) {
  busy.value = value
  emit('busy-change', value)
}
const file = ref(null), pin = ref(''), pending = ref(null), results = ref({})
const reviewHeading = ref(null)
const updating = computed(() => catalog.value.packages.some(p => p.id === pending.value?.info.id))
const installedPending = computed(() => catalog.value.packages.find(p => p.id === pending.value?.info.id) || null)
// Community IDs are unique within their repository. Installed copies keep their original source.
const cardKey = row => row.origin === 'community' ? `${row.source_id}/${row.id}` : row.id
const offeredRow = row => inventory.value.find(offer => cardKey(offer) === cardKey(row)) || null
const offeredVersion = row => offeredRow(row)?.version || ''
function installedElsewhere(row) {
  return !row.installed && catalog.value.packages.some(p => p.id === row.id && cardKey(p) !== cardKey(row))
}
const artworkKey = ref(null)
const keyEditor = ref('')
const fallbackKeyButton = ref(null)
const needsArtworkKey = row => row?.kind === 'artwork' && row.provider === 'steamgriddb'
const canImportArt = row => !props.setupMode && row.installed && row.enabled && row.granted && (row.import_source || (needsArtworkKey(row) && artworkKey.value === true))
const installToReview = row => props.artworkFlow && row.kind === 'artwork' && (needsArtworkKey(row) || !!row.import_source)
const keyReviewSource = ref('')
const artworkRoute = row => ({ path: '/apps', query: { artworkSource: needsArtworkKey(row) ? 'steamgriddb' : row.id } })
function keyState(row) {
  if (!needsArtworkKey(row) || artworkKey.value === null || quietInstall(row)) return ''
  if (artworkKey.value) return 'A SteamGridDB key is saved on this host.'
  return row.installed ? 'Needs Key · Add a key to search for artwork.' : 'Requires a free SteamGridDB API key. Add it here after installation.'
}
function openKey(id) { keyEditor.value = id }
async function finishKey(id, hasKey) {
  keyEditor.value = ''
  const returnToReview = keyReviewSource.value === id && hasKey === true
  keyReviewSource.value = ''
  if (typeof hasKey === 'boolean') {
    artworkKey.value = hasKey
    toast(hasKey ? 'Artwork key verified and saved.' : 'Artwork key removed.', 'success')
  }
  if (returnToReview && router) {
    await router.push(artworkRoute({ id, kind: 'artwork', provider: 'steamgriddb' }))
    return
  }
  if (props.keyReturn && router) { await router.push(props.keyReturn); return }
  await nextTick()
  const card = cardFor(id)
  const next = card?.querySelector('[data-art-import-open-library], [data-artwork-key-setup]') || card || fallbackKeyButton.value?.$el || searchField.value
  next?.focus()
}
async function readArtworkKey() {
  try {
    const config = await readConfigOrNull(await fetch('./api/config', { credentials: 'include', cache: 'no-store' }))
    hostPlatform.value = config?.platform || ''
    artworkKey.value = typeof config?.has_steamgriddb_api_key === 'boolean' ? config.has_steamgriddb_api_key : null
  } catch { artworkKey.value = null }
}
const inventory = ref([]), indexPin = ref(''), repositoryError = ref(''), diagnostics = ref({})
const hasSteamGridCard = computed(() => [...catalog.value.packages, ...inventory.value].some(row => row.id === 'steamgriddb' && needsArtworkKey(row)))
// Set when a change failed and its readback failed too: the host may have saved it, so no shown state is current.
const unknown = ref(null), notice = ref(null), shelf = ref(null)
// Set when the host rejected the index this page holds, or a card could not be checked: browsing again is read-only.
const recheck = ref(null)
function cardFor(id, sourceId) {
  const matches = Array.from(shelf.value?.querySelectorAll('article[data-plugin]') || []).filter(el => el.dataset.plugin === id)
  if (sourceId) return matches.find(el => el.dataset.sourceId === sourceId)
  return matches.find(el => el.dataset.installed === 'true') || matches[0]
}
async function showInstalled(id) {
  filter.value = 'installed'
  query.value = ''
  await nextTick()
  const card = cardFor(id)
  card?.focus()
}
const cards = computed(() => {
  const byId = new Map(inventory.value.map(row => [cardKey(row), row]))
  for (const row of catalog.value.packages) byId.set(cardKey(row), row)
  const needle = query.value.toLocaleLowerCase()
  if (filter.value === 'builtin') return []
  return Array.from(byId.values()).filter(row => (filter.value === 'all' || (filter.value === 'installed' ? row.installed : row.kind === filter.value)) &&
    (searchText(row).includes(needle) || (row.repository_url || '').toLocaleLowerCase().includes(needle)))
})
const cardGroups = computed(() => {
  if (props.setupMode || props.sourceSetup || unknown.value) return [{ key: 'all', rows: cards.value }]
  const available = cards.value.filter(row => !row.installed)
  const installed = cards.value.filter(row => row.installed)
  return [
    { key: 'discover', title: 'Discover', rows: available },
    { key: 'installed', title: 'Installed', rows: installed },
  ].filter(group => group.rows.length)
})
// First run (#743). A verified Polaris Catalog source the host found, not installed under any source, and not
// declined in this browser. An ordinary visit shows them only until the player has a game source of their own.
const declined = ref(declinedSuggestions())
const connectedHere = ref([]), suggestionList = ref(null)
const suggestible = row => !!launcherHint(row) && row.installable === true && !catalog.value.packages.some(p => p.id === row.id) && !declined.value.has(row.id)
const firstRunPlace = computed(() => !props.setupMode && !props.sources && !unknown.value && !loading.value && (props.firstRun || props.sourceSetup || props.libraryFlow ||
  connectedHere.value.length > 0 || !catalog.value.packages.some(p => p.kind === 'source')))
const firstRunVisible = computed(() => firstRunPlace.value && (props.firstRun || (['all', 'source'].includes(filter.value) && !query.value)))
const shownSuggestions = computed(() => firstRunVisible.value ? inventory.value.filter(suggestible) : [])
// A source connected here, and in Guided Setup every connected source, so the player returns to its Review Games.
const connectedRows = computed(() => !firstRunVisible.value ? [] : catalog.value.packages.filter(p => p.kind === 'source' &&
  !quietInstall(p) && (connectedHere.value.includes(p.id) || (props.firstRun && activeSource(p)))))
const firstRunRows = computed(() => [...shownSuggestions.value, ...connectedRows.value])
// About the offered sources only: a fresh host already has its Included plugins.
const suggestionIntro = computed(() => shownSuggestions.value.length > 1
  ? `Polaris found ${shownSuggestions.value.length} launchers on this PC. Connect only the ones you use, then choose the games to add.`
  : 'Connect a game source, then choose which games to add.')
watch(() => firstRunRows.value.map(row => row.id).join(' '), ids => emit('shown', ids ? ids.split(' ') : []), { immediate: true })
const firstRunControl = (attribute, id) => Array.from(suggestionList.value?.querySelectorAll(`[${attribute}]`) || []).find(el => el.getAttribute(attribute) === id)
// Connect is the suggestion's only write: the same verified install and grant as the card's own button.
async function connectSuggestion(row) {
  await installRepository(row)
  if (catalog.value.packages.some(p => p.id === row.id) && !connectedHere.value.includes(row.id)) connectedHere.value = [...connectedHere.value, row.id]
  await nextTick()
  if (!onPage) return
  const active = document.activeElement
  if (active && active !== document.body && !suggestionList.value?.contains(active)) return
  const recovery = (unknown.value || recheck.value) && notice.value?.querySelector('button')
  const target = recovery || firstRunControl('data-suggestion-connected', row.id)?.querySelector('a, button') ||
    firstRunControl('data-suggestion', row.id)?.querySelector('[data-suggestion-connect]')
  target?.focus()
}
// Not Now is remembered in this browser and writes nothing to the host. Focus moves to the next suggestion, or on.
async function dismissSuggestion(row) {
  declined.value = declineSuggestion(row.id)
  await nextTick()
  const next = suggestionList.value?.querySelector('[data-suggestion-connect]') || filterBar.value?.querySelector('button[aria-pressed="true"]')
  if (next) next.focus()
  else emit('dismissed')
}
// Features that ship with Polaris. They link to their own pages and have nothing to install.
const builtInCards = computed(() => {
  if (props.setupMode || props.sourceSetup || !['all', 'builtin'].includes(filter.value)) return []
  const needle = query.value.toLocaleLowerCase()
  return [
    { id: 'browser-stream', title: 'Browser Stream', text: 'Try experimental browser streaming over WebTransport and WebCodecs.',
      note: browserNotBuilt.value ? 'guided.browser_build_note' : '', to: '/browser-stream', action: 'guided.open_browser' },
    ...(hostPlatform.value === 'linux' ? [{ id: 'spaces', title: 'Spaces', text: 'Set up separate gaming Spaces, Steam sign-ins, and device access.',
      to: '/spaces', action: 'guided.spaces_setup' }] : []),
  ].filter(item => `${item.title} built-in ${item.text}`.toLocaleLowerCase().includes(needle))
})
const originText = row => polarisCatalog(row) ? 'Polaris Catalog'
  : ({ repository: 'Configured Repository', community: 'Community Repository', bundled: 'Included with Polaris', file: 'Local Package File' })[row?.origin]
const trustText = row => polarisCatalog(row) && row.trust === 'repository-pinned' ? 'Polaris Catalog' : trustLabels[row?.trust]
function offerRequest(row) {
  if (row?.origin === 'community') {
    if (!row.source_id || !row.index_sha256 || !row.digest) return null
    return { repository: row.id, source_id: row.source_id, index_sha256: row.index_sha256, package_sha256: row.digest }
  }
  if (row?.origin === 'bundled' && row.included) return { bundled: row.id }
  return indexPin.value && row ? { repository: row.id, index_sha256: indexPin.value } : null
}
// Every Marketplace read asks the host which supported launchers it found. The answer only explains a suggestion.
async function browse() {
  await readOffers(await catalogRequest({ action: 'browse', launcher_presence: true }), true)
}
// The host's launcher hints by exact bytes, from the last browse that asked for them.
const presence = new Map()
// Inspect's own provenance decides. The browse hint stays only when the browse row and the inspected candidate
// both name the packaged Polaris Catalog; a candidate that changed catalog between the two reads keeps neither.
const firstParty = (row, candidate, hint) => hint && polarisCatalog(row) && polarisCatalog(candidate) ? { launcher_presence: hint } : {}
async function readOffers(response, hinted = false) {
  catalog.value = response
  indexPin.value = response.index_sha256 || ''
  repositoryError.value = response.repository_error || ''
  recheck.value = null
  inventory.value = []
  pending.value = null
  const offers = response.available || []
  if (hinted) {
    presence.clear()
    for (const row of offers) if (launcherHint(row)) presence.set(presenceKey(row), row.launcher_presence)
  }
  for (let i = 0; i < offers.length; i += 4) {
    inventory.value.push(...await Promise.all(offers.slice(i, i + 4).map(async row => {
      const spec = offerRequest(row)
      if (row.origin === 'community' || !row.compatible || !spec) return row
      const hint = launcherHint({ ...row, launcher_presence: row.launcher_presence ?? presence.get(presenceKey(row)) })
      try {
        const { candidate } = await catalogRequest({ action: 'inspect', ...spec })
        const verifiedOrigin = spec.bundled
          ? candidate.included && candidate.origin === 'bundled' && candidate.trust === 'reviewed'
          : candidate.origin === 'repository' && ['reviewed', 'repository-pinned'].includes(candidate.trust)
        const verified = candidate.id === row.id && candidate.digest === row.digest && candidate.version === row.version && candidate.kind === row.kind &&
          verifiedOrigin && candidate.compatible && !!candidate.access
        return verified ? { ...candidate, installable: true, ...firstParty(row, candidate, hint) } : { ...row, compatible: candidate.compatible, installable: false }
      } catch { recheck.value ||= { id: row.id }; return { ...row, installable: false, unchecked: true } }
    })))
  }
}
async function reread() {
  try { await browse() } catch (e) { inventory.value = []; indexPin.value = ''; repositoryError.value = e.message; await load() }
  unknown.value = null
}
// Read-only: Refresh status, Try again and Browse again never repeat a change.
const refresh = event => attempt(reread, false, event)
watchPluginChanges(busy, () => refresh())
const diagnose = (id, event) => attempt(async () => {
  diagnostics.value[id] = (await catalogRequest({ action: 'diagnose', id })).input_state
}, false, event)

function statusText(row) {
  if (unknown.value) return 'Status unknown.'
  if (!row.installed) return 'Not installed.'
  if (row.state === 'incompatible') return 'Unavailable on this host.'
  if (row.state === 'unreviewed') return 'Review and pin a compatible update to restore access.'
  const launcher = launcherSourceName(row)
  if (launcher) {
    if (activeSource(row)) return `${connectionTitle(row)}. Access granted.`
    return `${launcher} games disconnected. ${row.granted ? 'Access granted.' : 'Access off.'}`
  }
  const access = row.granted ? 'Access granted.' : 'Access denied.'
  const enabled = row.kind === 'source'
    ? (row.enabled ? (row.granted ? 'Connected. ' : 'Connection enabled; access required. ') : 'Disconnected. ')
    : (row.enabled ? 'Enabled. ' : 'Disabled. ')
  return [enabled + access, priorityText(row)].filter(Boolean).join(' ')
}
// The host's order is the authority: it lists installed art providers only, first to last.
function priorityText(row) {
  const rank = row.installed && row.kind === 'artwork' ? catalog.value.order.indexOf(row.id) : -1
  return rank < 0 ? '' : `Priority ${rank + 1} of ${catalog.value.order.length}.`
}
function hasUpdate(row) {
  const candidate = offeredRow(row)
  if (!candidate?.version) return false
  const parts = candidate.version.split('.').map(Number)
  const previous = row.version.split('.').map(Number)
  const index = parts.findIndex((v, i) => v !== previous[i])
  return index >= 0 && parts[index] > previous[index]
}
function installLabel(row) {
  if (installToReview(row)) return 'Install & Review Artwork'
  const launcher = launcherSourceName(row)
  return launcher ? `Connect ${launcher} games` : 'Install'
}
async function attempt(work, blockNavigation = false, event) {
  if (busy.value) return
  const control = event?.currentTarget
  // A recovery control comes back to the card it reads, or to the selected filter.
  const card = event?.detail === 0 && control === document.activeElement ? control.closest('.market-card') ||
    cardFor((unknown.value || recheck.value)?.id) || filterBar.value?.querySelector('button[aria-pressed="true"]') : null
  const shown = notice.value
  busy.value = true
  if (blockNavigation) emit('busy-change', true)
  error.value = ''
  try { await work() } catch (e) { error.value = e.message } finally {
    busy.value = false
    if (blockNavigation) {
      if (onPage) emit('busy-change', false)
      else {
        notifyPluginChange()
        if (error.value) toast(error.value, 'error', 8000)
      }
    }
    if (card && onPage) {
      await nextTick()
      // Disabling or replacing the button can drop focus to the page. Never undo a player's own move.
      if (document.activeElement === document.body || document.activeElement === control) {
        // A newly shown status or check notice offers the only next step; browsing again can rebuild a card.
        const next = notice.value !== shown && (unknown.value || recheck.value) && notice.value?.querySelector('button')
        const remaining = card.isConnected ? card : cardFor(card.dataset.plugin, card.dataset.sourceId) || filterBar.value?.querySelector('button[aria-pressed="true"]')
        const target = next || (!blockNavigation && control.isConnected && !control.disabled ? control : remaining)
        target?.focus()
      }
    }
  }
}
async function load() {
  catalog.value = await catalogRequest()
  diagnostics.value = {}
  results.value = {}
}
onMounted(async () => {
  if (!props.setupMode && !props.sourceSetup && !props.firstRun && !props.sources) {
    readArtworkKey()
    readSetupFact('./api/browser-stream/status').then(status => { browserNotBuilt.value = status?.build_enabled === false })
  }
  await refresh()
  loading.value = false
  if (props.setupKey) openKey('steamgriddb')
  else if (props.focusPlugin && onPage) {
    await nextTick()
    const card = cardFor(props.focusPlugin)
    card?.scrollIntoView?.({ block: 'center' })
    card?.focus({ preventScroll: true })
  }
})
watch(() => props.setupKey, value => { if (value) openKey('steamgriddb') })
function selectFile(event) {
  file.value = event.target.files?.[0] || null
  pending.value = null
}
function openReview(row, event) {
  const opener = event.currentTarget
  const previousFocus = document.activeElement
  return attempt(async () => {
    pending.value = null
    const offer = row?.installed ? offeredRow(row) : row
    const spec = row
      ? offerRequest(offer)
      : { file: await packageBytes(file.value), pin: pin.value.toLowerCase() }
    if (!spec) throw new Error('Refresh the catalog before reviewing this offer.')
    const { candidate } = await catalogRequest({ action: 'inspect', ...spec }).catch(e => {
      if (spec.index_sha256) recheck.value = { id: spec.repository }
      throw e
    })
    if (spec.source_id && (candidate.origin !== 'community' || candidate.trust !== 'community-pinned' ||
        candidate.source_id !== spec.source_id || candidate.id !== spec.repository || candidate.digest !== spec.package_sha256 ||
        candidate.repository_url !== offer.repository_url || candidate.index_sha256 !== spec.index_sha256 ||
        candidate.kind !== offer.kind || candidate.version !== offer.version || !candidate.access || !candidate.compatible)) throw new Error('The package no longer matches this repository. Refresh and review it again.')
    pending.value = { info: candidate, spec, revision: catalog.value.revision, opener }
    await nextTick()
    if (onPage && [opener, previousFocus, document.body].includes(document.activeElement)) {
      reviewHeading.value?.focus({ preventScroll: true })
      reviewHeading.value?.scrollIntoView?.({ block: 'start' })
    }
  }, false, event)
}
async function cancelReview() {
  const { opener, info } = pending.value
  pending.value = null
  await nextTick()
  const card = cardFor(info.id, info.source_id)
  const target = opener.isConnected ? opener : card?.querySelector('[data-review-update]') || card || searchField.value
  if (onPage) target?.focus()
}
const installRepository = (row, event) => attempt(async () => {
  const spec = offerRequest(row)
  if (!row.installable || !spec) return
  const reviewedRevision = catalog.value.revision
  if (!Number.isSafeInteger(reviewedRevision) || reviewedRevision < 0) throw new Error('Refresh before installing this plugin.')
  const saved = () => catalog.value.packages.find(p => p.id === row.id)
  const samePackage = p => p?.installed && p.enabled && p.digest === row.digest && p.origin === (spec.bundled ? 'bundled' : 'repository') &&
    p.kind === row.kind && p.version === row.version && p.api === row.api && p.access === row.access
  try {
    await mutate({ action: 'install', ...spec, id: row.id,
      confirmed: row.digest, revision: reviewedRevision, grant: false })
  } catch (e) {
    const current = saved()
    if (!unknown.value && samePackage(current) && current.granted === false) {
      recheck.value = null
      throw new Error(`${displayName(row)} is installed without access. You can grant access in the Marketplace.`)
    }
    throw e
  }
  const actual = saved()
  if (catalog.value.revision !== reviewedRevision + 1 || !samePackage(actual) || actual.granted !== false) {
    throw new Error('The installation did not match the displayed package. No access was granted by this action.')
  }
  let confirmed
  try {
    await mutate({ action: 'grant', id: row.id, revision: reviewedRevision + 1 })
    confirmed = saved()
    if (!samePackage(confirmed) || !confirmed.granted) throw new Error('The catalog did not confirm the grant.')
  } catch (e) {
    throw new Error(`${displayName(row)} was installed, but access was not confirmed. Check its current status before granting access. ${e.message}`)
  }
  if (props.setupMode || !onPage) return
  if (installToReview(confirmed) && router && canImportArt(confirmed)) {
    await router.push(artworkRoute(confirmed))
  } else if (needsArtworkKey(confirmed) && artworkKey.value !== true &&
      (document.activeElement === document.body || cardFor(row.id)?.contains(document.activeElement))) {
    if (installToReview(confirmed)) keyReviewSource.value = row.id
    openKey(row.id)
  }
}, true, event)
async function mutate(body) {
  if (unknown.value) throw new Error('Refresh status before changing plugins.')
  if ((body.action === 'install' || body.action === 'update') && body.confirmed) {
    pendingAccess.value = { id: body.id, digest: body.confirmed, revision: body.revision + 1 }
  }
  try { catalog.value = await catalogRequest(body) } catch (e) {
    pending.value = null
    // A rejected index stays rejected: the next install needs a fresh browse, never an automatic retry.
    if (body.index_sha256) recheck.value = { id: body.id }
    try { await load() } catch {
      unknown.value = { id: body.id }
      diagnostics.value = {}
      results.value = {}
    }
    throw e
  }
  pending.value = null
  if (pendingAccess.value?.id === body.id && ['grant', 'revoke', 'disable', 'remove'].includes(body.action)) pendingAccess.value = null
  diagnostics.value = {}
  results.value = {}
}
async function apply(event) {
  const { info, spec, revision, opener } = pending.value
  const control = event.currentTarget
  await attempt(() => mutate({ ...spec, action: updating.value ? 'update' : 'install', id: info.id, revision, confirmed: info.digest, grant: false }), true)
  await nextTick()
  if (onPage && !pending.value && [document.body, control].includes(document.activeElement)) {
    const recovery = (unknown.value || recheck.value) && notice.value?.querySelector('button')
    const target = recovery || cardFor(info.id, info.source_id) || (opener.isConnected ? opener : searchField.value)
    target?.focus()
  }
}
// Uninstalling a source the host found is the player's answer too: its suggestion does not come back.
const change = (action, id, event) => attempt(async () => {
  await mutate({ action, id, revision: catalog.value.revision })
  if (action === 'remove' && inventory.value.some(row => row.id === id && launcherHint(row))) declined.value = declineSuggestion(id)
}, true, event)
function overlaySaved(previousRevision, savedRevision) {
  if (catalog.value.revision === previousRevision) {
    catalog.value.revision = savedRevision
  } else if (catalog.value.revision < savedRevision) {
    notifyPluginChange()
  }
}
const run = (id, event) => attempt(async () => { results.value[id] = (await catalogRequest({ action: 'run', id })).result }, false, event)

// The Library's Sources view (#758). It reads what the Marketplace reads and writes only through installRepository
// and change, so the verified offer, install-then-grant, access text and provider order are the Marketplace's own.
const ALWAYS_OFFERED = ['rom-folders', 'linux-game-shortcuts']
const sourceList = ref(null), errorFor = ref(''), romFolders = ref(null)
const notInstalled = row => !catalog.value.packages.some(p => p.id === row.id)
const sourceGroups = computed(() => {
  if (!props.sources || unknown.value) return []
  const offered = inventory.value.filter(row => row.kind === 'source' && row.installable === true && notInstalled(row))
  return [
    { key: 'yours', title: 'Your Sources', rows: catalog.value.packages.filter(row => row.kind === 'source') },
    { key: 'found', title: 'Found on This PC', rows: offered.filter(row => launcherHint(row)) },
    { key: 'more', title: 'More Sources', rows: offered.filter(row => !launcherHint(row) && polarisCatalog(row) && ALWAYS_OFFERED.includes(row.id)) },
  ].filter(group => group.rows.length)
})
// Said only when the host answered and found none of the launchers it looks for, and none is installed.
const noLauncher = computed(() => props.sources && !loading.value && !repositoryError.value && inventory.value.length > 0 &&
  !inventory.value.some(row => launcherHint(row)) && !catalog.value.packages.some(row => launcherSourceName(row)))
const artworkOrder = computed(() => catalog.value.order.map(id => catalog.value.packages.find(row => row.id === id && row.kind === 'artwork')).filter(Boolean))
const cardError = computed(() => props.sources && !!error.value && sourceGroups.value.some(group => group.rows.some(row => row.id === errorFor.value)))
const sourceState = row => !row.installed ? (launcherHint(row) ? 'found' : 'available') : activeSource(row) ? 'connected' : 'installed'
const connectLabel = row => launcherSourceName(row) ? `Connect ${launcherSourceName(row)} games` : `Connect ${displayName(row)}`
const findLabel = row => launcherSourceName(row) ? `Find ${launcherSourceName(row)} Games` : `Find Games in ${displayName(row)}`
const sourceReviewTitle = row => launcherSourceName(row) ? `${launcherSourceName(row)} Games` : `Games in ${displayName(row)}`
const manageRoute = row => ({ path: '/plugins', query: { filter: 'source', from: 'library', focus: row.id } })
function sourceNext(row) {
  if (unknown.value || ['incompatible', 'unreviewed'].includes(row.state)) return ''
  if (!row.granted) return 'grant'
  if (!row.enabled) return 'enable'
  if (!activeSource(row)) return ''
  return row.id === 'rom-folders' && romFolders.value === 0 ? 'add-folder' : 'find'
}
// ROM Folders with no folder leads to its own settings. The count is the existing read-only folder list.
async function readRomFolders() {
  const connectedRom = catalog.value.packages.some(row => row.id === 'rom-folders' && activeSource(row))
  if (!props.sources || !connectedRom) { romFolders.value = null; return }
  try {
    const settings = await catalogRequest({ action: 'rom-folders', id: 'rom-folders' })
    romFolders.value = Array.isArray(settings?.folders) ? settings.folders.length : null
  } catch { romFolders.value = null }
}
watch(() => props.sources && catalog.value.packages.some(row => row.id === 'rom-folders' && activeSource(row)), readRomFolders, { immediate: true })
// After a change, focus stays with the card: its next step, or the control that failed.
async function focusSource(id) {
  await nextTick()
  if (!onPage) return
  const active = document.activeElement
  if (active && active !== document.body && !sourceList.value?.contains(active)) return
  const recovery = (unknown.value || recheck.value) && notice.value?.querySelector('button')
  const card = Array.from(sourceList.value?.querySelectorAll('[data-source-card]') || []).find(el => el.dataset.sourceCard === id)
  ;(recovery || card?.querySelector('[data-source-find], [data-source-rom-add], [data-source-grant], [data-source-enable], [data-source-connect]'))?.focus()
}
async function connectSource(row, event) {
  errorFor.value = row.id
  await installRepository(row, event)
  if (!error.value) emit('changed')
  await focusSource(row.id)
}
async function changeSource(action, row, event) {
  errorFor.value = row.id
  await change(action, row.id, event)
  if (!error.value) emit('changed')
  await focusSource(row.id)
}
// Back from a source's review: folders or access may have changed there.
async function reloadInstalled() {
  await attempt(load)
  await readRomFolders()
}
// The review's title for a source named by an address, once the installed list is read.
function titleFor(id) {
  const row = catalog.value.packages.find(p => p.id === id && p.kind === 'source')
  return row ? sourceReviewTitle(row) : ''
}
defineExpose({ refresh, reloadInstalled, titleFor })
</script>

<style scoped>
/* The header, categories and cards use the active theme's own surfaces, ink and separators.
   The mascot is the shared .polaris-mascot, painted with live theme ink. */
.market-page{container-type:inline-size}
.market-hero{display:grid;grid-template-columns:minmax(0,1fr) auto;grid-template-areas:"title title" "text art" "link art";align-items:center;column-gap:1rem;row-gap:.25rem;
  padding-bottom:.75rem;border-bottom:1px solid var(--edge-raised)}
.market-hero-title{grid-area:title;margin:0}
.market-hero-text{grid-area:text;margin:0;max-width:36rem;color:var(--color-silver);font-size:.95rem;line-height:1.5}
.market-hero-links{grid-area:link;display:flex;flex-wrap:wrap;gap:0 1.25rem;align-items:center}
.market-hero-link{display:inline-flex;align-items:center;min-height:2.75rem;color:var(--color-ice);text-decoration:underline;text-underline-offset:.2em}
.market-mascot{grid-area:art;align-self:center;display:block;width:clamp(3.5rem,15cqi,7rem);aspect-ratio:713.3/649.6;height:auto}
@container (min-width:30rem){
  .market-hero{grid-template-areas:"title art" "text art" "link art";column-gap:1.5rem}
}
.market-toolbar{display:flex;flex-direction:column;align-items:stretch;gap:.75rem}
/* Flat categories: text tabs on one shared rule, the current one underlined in the theme accent. */
.market-filters{display:flex;flex-wrap:wrap;column-gap:.25rem;border-bottom:1px solid var(--edge-raised)}
/* Narrow pages keep the categories on one row that scrolls sideways, so the first card stays near the top. */
@container (max-width:40rem){
  /* Room inside the scrolling row so a focused category's ring isn't clipped at the top or sides. */
  .market-filters{flex-wrap:nowrap;overflow-x:auto;scrollbar-width:thin;padding:.25rem .25rem 0;margin:-.25rem -.25rem 0}
  .market-filter{flex:none}
}
.market-filter{min-height:2.75rem;margin-bottom:-1px;padding:.5rem .75rem;border:0;border-bottom:2px solid transparent;border-radius:0;background:none;
  color:var(--color-support);font-size:.875rem;font-weight:500}
.market-filter:hover{color:var(--color-ice)}
.market-filter[aria-pressed=true]{color:var(--color-ice);font-weight:600;border-bottom-color:var(--color-accent)}
.market-search-field{position:relative;display:flex;flex-wrap:wrap;align-items:center;gap:.5rem;width:100%;max-width:34rem}
.market-search-icon{position:absolute;left:.75rem;top:1.375rem;width:1rem;height:1rem;margin-top:-.5rem;color:var(--color-support);pointer-events:none}
.market-search{flex:1 1 12rem;min-width:0;min-height:2.75rem;padding-left:2.25rem;border:1px solid var(--color-storm);border-radius:.5rem;
  background:var(--surface-chip);color:var(--color-ice)}
.market-search::placeholder{color:var(--color-silver);opacity:1}
.market-clear,.market-reset{min-height:2.75rem;padding:.45rem .9rem;border:1px solid var(--edge-raised);border-radius:.5rem;color:var(--color-ice);font-size:.875rem;text-decoration:underline;text-underline-offset:.2em}
.market-notice{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:.75rem;padding:.75rem}
.market-expectation{color:var(--color-support);font-size:.875rem}
.market-empty{display:flex;flex-direction:column;align-items:flex-start;gap:.75rem;padding:1rem;border:1px dashed var(--edge-raised);border-radius:.75rem}
.market-filter-count{margin-inline-start:.3rem;font-variant-numeric:tabular-nums;color:var(--color-support);font-size:.85em}
.market-group-title{grid-column:1/-1;margin:0;padding-top:.25rem;color:var(--color-ice);font-size:1.15rem;font-weight:650}
.market-group-title:not(:first-child){margin-top:.75rem;padding-top:1rem;border-top:1px solid var(--edge-raised)}
.market-shelf{display:grid;grid-template-columns:repeat(auto-fill,minmax(min(100%,18rem),1fr));gap:1rem;align-items:stretch}
.market-card{display:flex;flex-direction:column;gap:.75rem;min-width:0;padding:1rem 1rem .75rem;overflow-wrap:anywhere;
  background:var(--surface-raised);border:1px solid var(--edge-card);border-radius:.75rem}
.market-card :deep(button),.market-card :deep(a.settings-action-button){min-height:2.75rem}
.market-card:focus-visible{outline:2px solid var(--color-ice);outline-offset:2px}
.market-card-head{display:flex;align-items:center;gap:.75rem;min-width:0}
.market-card-title{margin:0;color:var(--color-ice);font-size:1.0625rem;font-weight:650;line-height:1.3}
.market-purpose{margin-top:.125rem;color:var(--color-support);font-size:.8125rem;font-weight:500}
.market-title-line{display:flex;align-items:baseline;flex-wrap:wrap;gap:.25rem .65rem}
.market-card[data-installed=true]{border-inline-start:3px solid var(--color-accent)}
.market-installed{color:var(--color-ice);font-size:.8125rem;font-weight:650;white-space:nowrap}
.market-installed [aria-hidden]{color:var(--color-accent)}
@media(forced-colors:active){.market-card[data-installed=true]{border-inline-start-color:Highlight}}
.market-capability{color:var(--color-silver);font-size:.875rem;line-height:1.5}
.market-access{display:flex;flex-direction:column;gap:.25rem;padding:.625rem .75rem;border-left:2px solid var(--edge-raised-hover);background:var(--surface-chip);border-radius:0 .5rem .5rem 0;
  color:var(--color-silver);font-size:.875rem;line-height:1.45}
.market-access-label{color:var(--color-ice);font-size:.8125rem;font-weight:600}
.market-meta{color:var(--color-support);font-size:.8125rem}
.market-status{color:var(--color-ice);font-size:.875rem;font-weight:500}
.market-actions{margin-top:auto;display:flex;flex-wrap:wrap;align-items:center;gap:.5rem}
.market-primary-link{display:inline-flex;align-items:center;justify-content:center;min-height:2.75rem;padding:.5rem 1.1rem;border-radius:.5rem;
  background:var(--color-ice);color:var(--color-void);font-weight:600;font-size:.9375rem}
.market-primary-link:hover{background:color-mix(in srgb,var(--color-ice) 90%,transparent)}
.market-secondary-link{display:inline-flex;align-items:center;justify-content:center;min-height:2.75rem;padding:.5rem 1rem;border-radius:.5rem;
  border:1px solid var(--color-storm);color:var(--color-silver);font-weight:500;font-size:.9375rem}
.market-secondary-link:hover{border-color:var(--color-ice);color:var(--color-ice)}
.market-manage{border-top:1px solid var(--edge-raised);padding-top:.25rem}
.market-manage summary,.market-details summary{display:flex;align-items:center;min-height:2.75rem;color:var(--color-support);font-size:.875rem;font-weight:600;cursor:pointer}
.market-manage summary:hover{color:var(--color-ice)}
.market-manage-actions{display:flex;flex-wrap:wrap;gap:.5rem;padding:.25rem 0 .5rem}
.market-uninstall{color:var(--color-danger-bright,var(--color-silver))}
.market-details{border-top:1px solid var(--edge-raised);padding-top:.25rem}
.market-details summary:hover{color:var(--color-ice)}
.market-facts{display:grid;gap:.375rem;padding-bottom:.5rem;font-size:.8125rem}
.market-facts div{display:grid;grid-template-columns:minmax(6.5rem,auto) minmax(0,1fr);gap:.75rem}
.market-facts dt{color:var(--color-support)}.market-facts dd{color:var(--color-silver);min-width:0}
.market-mono{font-family:var(--font-mono);word-break:break-all}
.market-update{color:var(--color-ice);font-size:.875rem;font-weight:600}
.market-compare{display:grid;gap:.5rem;font-size:.875rem}.market-compare div{display:grid;gap:.125rem}
.market-compare dt{color:var(--color-support);font-size:.8125rem;font-weight:600}.market-compare dd{color:var(--color-silver)}
.market-file input{display:block;width:100%;max-width:100%;min-width:0}
.market-built-ins{display:flex;flex-direction:column;gap:.75rem;padding-top:1rem;border-top:1px solid var(--edge-raised)}
/* First run: the found launcher leads with the accent edge the Installed cards use, on the theme's own surface. */
.market-first-run{display:flex;flex-direction:column;gap:.75rem}
.market-first-run-title{margin:0;color:var(--color-ice);font-size:1.15rem;font-weight:650}
.market-first-run-list{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(100%,20rem),1fr));gap:1rem;align-items:start}
.market-suggestion{display:flex;flex-direction:column;gap:.75rem;min-width:0;padding:1rem 1rem .75rem;overflow-wrap:anywhere;
  background:var(--surface-raised);border:1px solid var(--edge-card);border-inline-start:3px solid var(--color-accent);border-radius:.75rem}
.market-suggestion :deep(button){min-height:2.75rem}
.market-suggestion-reason{color:var(--color-ice);font-size:.9375rem;font-weight:600;line-height:1.4}
.market-presence{color:var(--color-ice);font-size:.8125rem;font-weight:600}
/* Sources: an installed source without access keeps the neutral edge; the artwork order is a numbered list. */
.market-source-off{border-inline-start-color:var(--edge-raised-hover)}
.market-source-list{grid-template-columns:repeat(auto-fill,minmax(min(100%,20rem),1fr))}
.market-artwork-order{display:grid;gap:.5rem;margin:0;padding:0;list-style:none}
.market-artwork-order li{display:flex;align-items:center;gap:.75rem;min-height:2.75rem;padding:.5rem .75rem;border:1px solid var(--edge-card);border-radius:.625rem;background:var(--surface-raised);overflow-wrap:anywhere}
.market-artwork-rank{display:inline-flex;flex:none;align-items:center;justify-content:center;width:1.75rem;height:1.75rem;border-radius:999px;background:var(--surface-chip);color:var(--color-ice);font-weight:650;font-variant-numeric:tabular-nums}
.market-artwork-name{color:var(--color-ice);font-weight:600}
@media (prefers-reduced-motion:no-preference){.market-card,.market-filter{transition:border-color .18s ease,color .18s ease}}
.market-card:hover{border-color:var(--edge-raised-hover)}
@media (forced-colors:active){
  .market-card,.market-empty,.market-clear,.market-reset,.market-search,.market-suggestion,.market-artwork-order li{border:1px solid CanvasText}
  .market-suggestion{border-inline-start:3px solid Highlight}
  .market-access{border-left:2px solid CanvasText}
  .market-hero,.market-filters{border-bottom:1px solid CanvasText}
  .market-filter{border-bottom:2px solid transparent}
  .market-filter[aria-pressed=true]{border-bottom:3px solid Highlight;color:Highlight}
  .market-card:focus-visible,.market-filter:focus-visible,.market-clear:focus-visible,.market-reset:focus-visible,.market-suggestion summary:focus-visible,.market-details summary:focus-visible,.market-manage summary:focus-visible,.market-primary-link:focus-visible,.market-secondary-link:focus-visible{outline:2px solid Highlight;outline-offset:2px}
  .market-primary-link{border:2px solid ButtonText;background:ButtonFace;color:ButtonText}
  .market-hero-link{color:LinkText}
  .market-search::placeholder{color:GrayText}
}
</style>
