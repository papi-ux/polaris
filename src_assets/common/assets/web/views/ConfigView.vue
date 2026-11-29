<template>
  <div class="page-shell">
    <section class="page-header">
      <div class="page-heading">
        <h1 class="page-title">{{ $t('navbar.settings') }}</h1>
        <p class="page-subtitle max-w-2xl">{{ $t('config.configuration_desc') }}</p>
      </div>
      <div v-if="config" class="page-meta" role="status" aria-live="polite" aria-atomic="true">
        <span class="meta-pill">{{ activePanelTitle }}</span>
        <span class="meta-pill" :class="saveState.tone" :data-save-state="saveState.id">{{ saveState.page }}</span>
        <span v-if="searchQuery" class="meta-pill">{{ searchSummary }}</span>
      </div>
    </section>

    <!-- Opened from a game's artwork or the SteamGridDB card: say where Save leads, and offer the way back. -->
    <section v-if="returnTarget" class="settings-return surface-subtle" data-settings-return :data-settings-return-kind="returnTarget.kind">
      <p class="text-sm text-silver">{{ returnTarget.kind === 'media' ? $t('config.key_return_media') : $t('config.key_return_marketplace') }}</p>
      <RouterLink class="focus-ring text-sm text-ice underline" data-settings-return-link :to="returnTarget.route">{{ returnTarget.kind === 'media' ? $t('config.key_return_media_link') : $t('config.key_return_marketplace_link') }}</RouterLink>
    </section>

    <section class="section-card settings-command-bar sticky top-4 z-20" role="region" :aria-label="$t('config.action_center')">
      <div class="settings-command-copy">
        <!-- The region is already named Action Center, so phones drop the visible eyebrow. -->
        <div class="section-kicker hidden sm:block">{{ $t('config.action_center') }}</div>
        <div class="settings-command-title">{{ commandCenterTitle }}</div>
        <div v-if="commandCenterNote" class="settings-command-note" data-command-note>{{ commandCenterNote }}</div>
      </div>

      <div class="settings-command-tools">
        <div class="settings-command-meta">
          <span class="meta-pill" :class="saveState.tone" data-save-badge>{{ saveState.badge }}</span>
        </div>

        <!-- Escape clears; Enter moves focus to the top match's control instead of leaving it highlighted out of reach. -->
        <input
          v-model="searchQuery"
          type="search"
          :aria-label="$t('config.search_label')"
          :placeholder="$t('config.search_placeholder')"
          enterkeyhint="search"
          autocomplete="off"
          spellcheck="false"
          class="focus-ring settings-search-input"
          data-settings-search
          @input="onSearch"
          @keydown.escape="onSearchEscape"
          @keydown.enter="focusTopSearchMatch"
        >

        <div class="settings-command-actions">
          <button class="focus-ring settings-action-button settings-action-button-secondary" @click="resetLocalChanges" :disabled="!hasUnsavedChanges || saving || restarting">
            {{ $t('config.reset_local') }}
          </button>
          <button class="focus-ring settings-action-button settings-action-button-primary" @click="save" :disabled="!config || !hasUnsavedChanges || saving || restarting" tabindex="0">
            {{ saving ? $t('config.saving') : $t('_common.save') }}
          </button>
          <button class="focus-ring settings-action-button settings-action-button-accent" @click="apply" :disabled="!config || saving || restarting || (!saved && !restartPending && !hasUnsavedChanges)" aria-describedby="settings-restart-disclosure" data-save-and-restart tabindex="0">
            {{ restarting ? $t('config.restarting') : $t('config.save_and_restart') }}
          </button>
        </div>
        <!-- Said before the action, not in a confirmation after it: restarting ends every stream. -->
        <p id="settings-restart-disclosure" class="settings-command-note col-span-full" data-restart-disclosure>{{ $t('config.save_and_restart_disclosure') }}</p>
      </div>
    </section>

    <section v-if="config && pendingChanges.length" class="section-card settings-pending-review">
      <div class="flex flex-col gap-4 lg:flex-row lg:items-start lg:justify-between">
        <div class="min-w-0">
          <div class="section-kicker">{{ $t('config.pending_changes_kicker') }}</div>
          <h2 class="section-title">{{ $t('config.pending_changes_title') }}</h2>
          <p class="section-copy" role="status" aria-live="polite" aria-atomic="true">
            {{ $t('config.pending_changes_desc', { count: pendingChanges.length }) }}
          </p>
        </div>
        <button class="focus-ring settings-action-button settings-action-button-secondary" @click="resetLocalChanges" :disabled="!hasUnsavedChanges || saving || restarting">
          {{ $t('config.reset_local') }}
        </button>
      </div>

      <div class="mt-4 grid gap-3">
        <article
          v-for="change in pendingChanges"
          :key="change.key"
          class="surface-subtle p-4"
          :data-pending-change="change.key"
        >
          <div class="flex flex-col gap-3 xl:flex-row xl:items-start xl:justify-between">
            <div class="min-w-0">
              <div class="text-sm font-semibold text-silver">{{ change.label }}</div>
              <div class="mt-1 text-[11px] uppercase tracking-eyebrow text-storm">{{ change.section }} · {{ change.impact }}</div>
            </div>
            <div class="flex flex-wrap gap-2">
              <button class="focus-ring settings-action-button settings-action-button-secondary" :data-pending-change-jump="change.key" @click="jumpToChangedSetting(change.key)">
                {{ $t('config.pending_changes_jump') }}
              </button>
              <button class="focus-ring settings-action-button settings-action-button-secondary" :data-pending-change-reset="change.key" @click="resetLocalChange(change.key)" :disabled="saving || restarting">
                {{ $t('config.pending_changes_reset_one') }}
              </button>
            </div>
          </div>
          <div class="mt-3 grid gap-3 md:grid-cols-2">
            <div>
              <div class="eyebrow-label">{{ $t('config.pending_changes_before') }}</div>
              <div class="mt-1 break-words rounded-lg border border-white/10 bg-deep/60 px-3 py-2 font-mono text-xs text-storm">{{ change.before }}</div>
            </div>
            <div>
              <div class="eyebrow-label">{{ $t('config.pending_changes_after') }}</div>
              <div class="mt-1 break-words rounded-lg border border-warning/20 bg-warning/10 px-3 py-2 font-mono text-xs text-warning-bright">{{ change.after }}</div>
            </div>
          </div>
        </article>
      </div>
    </section>

  <!-- The host answered but refused its settings file (#782). -->
  <section v-if="settingsRefusal" class="section-card" role="alert" data-settings-unreadable>
    <div class="section-kicker">{{ $t('config.unreadable_kicker') }}</div>
    <h2 class="section-title">{{ $t('config.unreadable_title') }}</h2>
    <!-- The form can still be on screen, after a restart or a refresh that found the file refused. -->
    <p class="section-copy" data-settings-unreadable-desc>{{ config ? $t('config.unreadable_desc_loaded') : $t('config.unreadable_desc') }}</p>
    <dl class="mt-4 grid gap-3">
      <div v-if="settingsRefusal.path">
        <dt class="eyebrow-label">{{ $t('config.unreadable_path') }}</dt>
        <dd class="mt-1 break-words font-mono text-xs text-silver" data-settings-unreadable-path>{{ settingsRefusal.path }}</dd>
      </div>
      <div>
        <dt class="eyebrow-label">{{ $t('config.unreadable_reason') }}</dt>
        <dd class="mt-1 text-sm leading-relaxed text-storm" data-settings-unreadable-reason>{{ settingsRefusal.reason || $t('config.unreadable_reason_unknown') }}</dd>
      </div>
      <div v-if="settingsRefusal.fix">
        <dt class="eyebrow-label">{{ $t('config.unreadable_fix') }}</dt>
        <dd class="mt-1 break-words rounded-lg border border-warning/20 bg-warning/10 px-3 py-2 font-mono text-xs text-warning-bright" data-settings-unreadable-fix>{{ settingsRefusal.fix }}</dd>
      </div>
    </dl>
    <button class="focus-ring settings-action-button settings-action-button-secondary mt-4" :disabled="loadingConfig" data-settings-unreadable-retry @click="retrySettings">
      {{ $t('config.unreadable_retry') }}
    </button>
  </section>

  <section v-else-if="!config && loadFailure" class="section-card" role="alert" data-settings-load-failed>
    <div class="section-kicker">{{ $t('config.load_failed_kicker') }}</div>
    <p class="section-copy">{{ $t('config.load_failed', { detail: loadFailure }) }}</p>
    <button class="focus-ring settings-action-button settings-action-button-secondary mt-4" :disabled="loadingConfig" @click="retrySettings">
      {{ $t('config.unreadable_retry') }}
    </button>
  </section>

  <!-- Skeleton while loading -->
  <div v-else-if="!config" class="space-y-4" data-settings-loading>
    <Skeleton type="text" />
    <Skeleton type="card" />
    <Skeleton type="card" />
    <Skeleton type="card" />
  </div>

  <div v-if="config" class="settings-workspace">
    <aside class="section-card settings-sidebar">
      <div class="section-kicker">{{ $t('config.settings_map_kicker') }}</div>
      <h2 class="section-title">{{ $t('config.settings_map_title') }}</h2>
      <p class="section-copy">{{ $t('config.settings_map_desc') }}</p>

      <div class="settings-nav-groups">
        <div v-for="group in tabGroups" :key="group.id" class="settings-nav-group">
          <div class="settings-nav-group-title">{{ group.label }}</div>
          <div class="settings-nav-list">
            <button
              v-for="item in group.items"
              :key="item.id"
              class="focus-ring settings-nav-button"
              :class="{ 'is-active': item.id === activeNavId }"
              :aria-current="item.id === activeNavId ? 'page' : undefined"
              @click="selectNavTab(item.id)"
              :tabindex="0"
            >
              <span class="settings-nav-name">{{ item.name }}</span>
            </button>
          </div>
        </div>
      </div>
    </aside>

    <div class="settings-main">
      <div v-if="mobileNavItems.length" ref="mobileNavStrip" class="settings-mobile-tabs">
        <button
          v-for="item in mobileNavItems"
          :key="item.id"
          class="focus-ring settings-mobile-tab"
          :class="{ 'is-active': item.id === activeNavId }"
          :aria-current="item.id === activeNavId ? 'page' : undefined"
          @click="selectNavTab(item.id)"
          :tabindex="0"
        >
          {{ item.name }}
        </button>
      </div>

      <section class="section-card settings-tab-hero">
        <div class="settings-tab-hero-copy">
          <div class="section-kicker">{{ activePanelGroupLabel }}</div>
          <h2 class="settings-tab-title">{{ activePanelTitle }}</h2>
          <p class="settings-tab-copy">{{ activePanelHeroCopy }}</p>
        </div>
        <div class="settings-tab-meta">
          <span v-if="currentTabIsEncoder" class="meta-pill">{{ activeTabMeta?.name }}</span>
          <span v-if="searchQuery" class="meta-pill">{{ searchSummary }}</span>
        </div>
      </section>

      <section v-if="searchQuery" class="surface-subtle p-4">
        <div class="flex flex-col gap-3 lg:flex-row lg:items-start lg:justify-between">
          <div class="min-w-0">
            <div class="eyebrow-label">
              {{ searchHasResults ? $t('config.search_focus_title') : $t('config.search_empty_title') }}
            </div>
            <div class="mt-2 text-sm leading-relaxed text-storm">
              {{ searchHasResults ? searchFocusCopy : searchEmptyCopy }}
            </div>
          </div>
          <button class="focus-ring settings-action-button settings-action-button-secondary" @click="clearSearch">
            {{ $t('config.clear_search') }}
          </button>
        </div>
      </section>

      <!-- A client picks PyroWave per stream, whichever encoder profile is open, so it has one card. -->
      <pyro-wave-card v-if="currentTabIsEncoder" :config="config" :platform="platform" />

      <section v-if="currentTabIsEncoder" class="section-card settings-subnav-card">
        <div class="section-kicker">Encoder Switcher</div>
        <div class="settings-subnav-row">
          <button
            v-for="tab in encoderTabs"
            :key="tab.id"
            class="focus-ring settings-subnav-button"
            :class="{ 'is-active': tab.id === currentTab }"
            :aria-current="tab.id === currentTab ? 'page' : undefined"
            @click="currentTab = tab.id"
            :tabindex="0"
          >
            {{ tab.name }}
          </button>
        </div>
      </section>

      <section v-if="searchQuery && !searchHasResults" class="section-card">
        <div class="section-kicker">{{ $t('config.search_empty_title') }}</div>
        <h3 class="section-title">{{ $t('config.search_empty_heading') }}</h3>
        <p class="section-copy">{{ searchEmptyCopy }}</p>
      </section>

      <div v-else ref="settingsContentRef" class="settings-tab-content">
        <general
          v-if="shouldShowTab('general')"
          :config="config"
          :global-prep-cmd="global_prep_cmd"
          :global-state-cmd="global_state_cmd"
          :server-cmd="server_cmd"
          :platform="platform">
        </general>

        <inputs
          v-if="shouldShowTab('input')"
          :config="config"
          :platform="platform">
        </inputs>

        <audio-video
          v-if="shouldShowTab('av')"
          :config="config"
          :platform="platform"
          :vdisplay="vdisplayStatus"
          :pending-changes="pendingChanges"
          :saved-display-mode="savedConfig?.linux_stream_mode || savedConfig?.stream_display_mode"
          :host-generation="hostGeneration"
        >
        </audio-video>

        <network
          v-if="shouldShowTab('network')"
          :config="config"
          :platform="platform">
        </network>

        <files
          v-if="shouldShowTab('files')"
          :config="config"
          :platform="platform">
        </files>

        <recording
          v-if="shouldShowTab('recording')"
          :config="config"
          :platform="platform">
        </recording>

        <advanced
          v-if="shouldShowTab('advanced')"
          :config="config"
          :platform="platform">
        </advanced>

        <ai-optimizer
          v-if="shouldShowTab('ai')"
          :config="config">
        </ai-optimizer>

        <container-encoders
          :current-tab="searchQuery ? currentTab : currentTab"
          :config="config"
          :platform="platform">
        </container-encoders>
      </div>
    </div>
  </div>

  <div class="h-4"></div>
  <UnsavedChangesDialog :open="!!leaving" :title="$t('config.leave_title')" :message="$t('config.leave_desc')"
    :changes="pendingChanges.map(change => change.label)" :more-label="$t('config.leave_more', { count: Math.max(0, pendingChanges.length - 6) })"
    :keep-label="$t('config.leave_keep')" :discard-label="$t('config.leave_discard')" :save-label="$t('config.leave_save')"
    :saving-label="$t('config.leave_saving')" :saving="!!leaving?.saving" :error="leaving?.error || ''"
    @keep="keepEditing" @discard="discardAndLeave" @save="saveAndLeave" />
  </div>
</template>

<script setup>
import { ref, computed, provide, onMounted, inject, watch, onUnmounted, nextTick } from 'vue'
import { onBeforeRouteLeave, routeLocationKey, routerKey } from 'vue-router'
import UnsavedChangesDialog from '../components/UnsavedChangesDialog.vue'
import General from '../configs/tabs/General.vue'
import Inputs from '../configs/tabs/Inputs.vue'
import Network from '../configs/tabs/Network.vue'
import Files from '../configs/tabs/Files.vue'
import Recording from '../configs/tabs/Recording.vue'
import Advanced from '../configs/tabs/Advanced.vue'
import AudioVideo from '../configs/tabs/AudioVideo.vue'
import AiOptimizer from '../configs/tabs/AiOptimizer.vue'
import ContainerEncoders from '../configs/tabs/ContainerEncoders.vue'
import PyroWaveCard from '../configs/tabs/encoders/PyroWaveCard.vue'
import Skeleton from '../components/Skeleton.vue'
import { useToast } from '../composables/useToast'
import {
  resolveConfigResponseOnlyKeys,
  stripConfigResponseOnly,
} from '../client-settings-sync'
import { requestHostRestart } from '../restart-host.js'
import { readConfigResponse, readSettingsRefusal, readSettingsSaveRefusal, SettingsUnreadableError } from '../config-cache.js'
import { reportSettingsReadable, reportSettingsUnreadable, settingsRefusalSentence } from '../settings-unreadable.js'
import { saveNeedsRestart } from '../config-save-outcome.js'
import { normalizeSettingsSearchQuery, rankSettingsSearchTabs } from '../settings-search.js'

const { toast } = useToast()
const i18n = inject('i18n')
// The router is optional so the page can be mounted on its own in tests.
const router = inject(routerKey, null)
const route = inject(routeLocationKey, null)

// Where a SteamGridDB key link came from: one game's artwork role, or a Marketplace card. Only these
// two shapes are accepted, so the return can never lead anywhere else.
const MEDIA_ROLES = ['poster', 'hero', 'logo', 'icon']
const returnTarget = computed(() => {
  const query = route?.query || {}
  const text = value => typeof value === 'string' ? value : ''
  if (query.return === 'media' && /^[0-9A-Za-z-]{1,64}$/.test(text(query.game)) && MEDIA_ROLES.includes(query.role)) {
    return { kind: 'media', route: { path: '/apps', query: { media: query.game, role: query.role } } }
  }
  if (query.return === 'marketplace' && /^[a-z0-9][a-z0-9._-]{0,63}$/.test(text(query.plugin))) {
    return { kind: 'marketplace', route: { path: '/plugins', query: { filter: 'artwork', focus: query.plugin } } }
  }
  return null
})

// Leaving with unsaved edits asks first. Nothing is asked when nothing changed, while Polaris restarts,
// or when the console is reconnecting to the host.
const leaving = ref(null)
function leaveGuard(to) {
  if (!hasUnsavedChanges.value || restarting.value || to.path === '/reconnecting') return true
  leaving.value?.resolve(false)
  return new Promise(resolve => { leaving.value = { resolve, saving: false, error: '' } })
}
if (router) onBeforeRouteLeave(leaveGuard)
function keepEditing() {
  const pending = leaving.value
  leaving.value = null
  pending?.resolve(false)
}
function discardAndLeave() {
  const pending = leaving.value
  resetLocalChanges()
  leaving.value = null
  pending?.resolve(true)
}
// Leaves only when the host confirms the save. A refusal keeps the edits and says why.
async function saveAndLeave() {
  const pending = leaving.value
  if (!pending || pending.saving) return
  leaving.value = { ...pending, saving: true, error: '' }
  const ok = await save({ leavingPage: true }).catch(() => false)
  if (leaving.value?.resolve !== pending.resolve) return
  if (ok) {
    leaving.value = null
    pending.resolve(true)
  } else {
    leaving.value = { ...pending, saving: false, error: i18n.t('config.leave_save_failed') }
  }
}

let fallbackDisplayModeCache = ""

const platform = ref("")
const saved = ref(false)
const savedNeedsRestart = ref(true)
// A save this page made that still waits for a restart. It outlasts later saves the host applies
// live and a local reset, and clears only when the restart this page asked for reports ready.
const restartPending = ref(false)
const restarted = ref(false)
const saving = ref(false)
const restarting = ref(false)
const hostGeneration = ref(0)
let disposed = false
const config = ref(null)
// Why the host would not read its settings file, as it said so (#782).
const settingsRefusal = ref(null)
const loadFailure = ref('')
const loadingConfig = ref(false)
const responseOnlyConfig = ref({})
const currentTab = ref("general")
const vdisplayStatus = ref("1")
const global_prep_cmd = ref([])
const global_state_cmd = ref([])
const server_cmd = ref([])
const searchQuery = ref("")
const initialSerialized = ref("")
const settingsContentRef = ref(null)
let searchHighlightTimeout = null
let highlightedSearchTarget = null
const tabs = ref([
  {
    id: "general",
    name: "General",
    group: "core",
    groupLabel: "Core Setup",
    summary: "Identity, logging, desktop UI behavior, metadata integrations, and automation commands.",
    options: {
      "locale": "en",
      "sunshine_name": "",
      "min_log_level": 2,
      "global_prep_cmd": [],
      "global_state_cmd": [],
      "server_cmd": [],
      "notify_pre_releases": "disabled",
      "system_tray": "enabled",
      "hide_tray_controls": "disabled",
      "enable_pairing": "enabled",
      "enable_discovery": "enabled",
      "steamgriddb_api_key": "",
      "beat_times_lookup": "enabled",
      "host_sleep_enabled": "disabled",
  "keep_desktop_steam_running": "disabled",
    },
  },
  {
    id: "input",
    name: "Input",
    group: "core",
    groupLabel: "Core Setup",
    summary: "Controller, keyboard, mouse, cursor, and touch passthrough behavior.",
    options: {
      "controller": "enabled",
      "gamepad": "auto",
      "ds4_back_as_touchpad_click": "enabled",
      "motion_as_ds4": "enabled",
      "touchpad_as_ds4": "enabled",
      "ds5_inputtino_randomize_mac": "enabled",
      "headless_gamepad_isolation": "enabled",
      "client_gamepad_seat_isolation": "disabled",
      "client_keyboard_mouse_seat_isolation": "disabled",
      "multiseat_moonlight_input": "disabled",
      "back_button_timeout": -1,
      "keyboard": "enabled",
      "key_repeat_delay": 500,
      "key_repeat_frequency": 24.9,
      "always_send_scancodes": "enabled",
      "key_rightalt_to_key_win": "disabled",
      "mouse": "enabled",
      "mouse_cursor_visible": "enabled",
      "high_resolution_scrolling": "enabled",
      "native_pen_touch": "enabled",
      "enable_input_only_mode": "disabled",
      "forward_rumble": "enabled",
      "keybindings": "[0x10,0xA0,0x11,0xA2,0x12,0xA4]",
    },
  },
  {
    id: "av",
    name: "Audio/Video",
    group: "core",
    groupLabel: "Core Setup",
    summary: "Capture strategy, audio routing, display outputs, virtual display management, and stream delivery controls.",
    searchAliases: ["linux streaming setup", "headless display pairing discovery", "encoder display pairing", "wayland nvidia copy", "dmabuf cuda nvenc"],
    options: {
      "audio_sink": "",
      "virtual_sink": "",
      "stream_audio": "enabled",
      "install_steam_audio_drivers": "enabled",
      "keep_sink_default": "enabled",
      "auto_capture_sink": "enabled",
      "adapter_name": "",
      "output_name": "",
      "fallback_mode": "",
          "display_plan": "",
      "isolated_virtual_display_option": "disabled",
      "dd_configuration_option": "disabled",
      "dd_resolution_option": "auto",
      "dd_manual_resolution": "",
      "dd_refresh_rate_option": "auto",
      "dd_manual_refresh_rate": "",
      "dd_hdr_option": "auto",
      "dd_wa_hdr_toggle_delay": 0,
      "dd_config_revert_delay": 3000,
      "dd_config_revert_on_disconnect": "disabled",
      "dd_mode_remapping": {"mixed": [], "resolution_only": [], "refresh_rate_only": []},
      "dd_wa_hdr_toggle": "disabled",
      "linux_stream_mode": "",
      "linux_private_runtime": "labwc",
      "headless_mode": "disabled",
      "linux_use_cage_compositor": "disabled",
      "linux_prefer_gpu_native_capture": "disabled",
      "linux_capture_profile": "disabled",
      "headless_swap_mode": "privacy",
      "linux_virtual_display_backend": "auto",
      "double_refreshrate": "disabled",
      "max_bitrate": 0,
      "minimum_fps_target": 0,
      "headless_max_refresh_rate": 0,
      "disconnect_resume_timeout_seconds": 300,
      "adaptive_bitrate_enabled": "enabled",
      "adaptive_bitrate_min": 2000,
      "vrr_source_pacing": "disabled",
    },
  },
  {
    id: "network",
    name: "Network",
    group: "core",
    groupLabel: "Core Setup",
    summary: "Discovery, pairing access, ports, encryption, web UI exposure, and trusted networks.",
    options: {
      "upnp": "disabled",
      "address_family": "ipv4",
      "port": 47989,
      "origin_web_ui_allowed": "lan",
      "external_ip": "",
      "lan_encryption_mode": 0,
      "wan_encryption_mode": 1,
      "ping_timeout": 10000,
      "trusted_subnets": [],
    },
  },
  {
    id: "files",
    name: "Config Files",
    group: "host",
    groupLabel: "Host & Runtime",
    summary: "Paths for apps, logs, certificates, credentials, and runtime state.",
    options: {
      "file_apps": "",
      "credentials_file": "",
      "log_path": "",
      "pkey": "",
      "cert": "",
      "file_state": "",
    },
  },
  {
    id: "recording",
    name: "Recording",
    group: "host",
    groupLabel: "Host & Runtime",
    summary: "Experimental host-only raw video: the recording policy, replay length, and where files are written.",
    searchAliases: ["replay buffer", "raw video", "record stream", "recording policy"],
    options: {
      "recording_enabled": "disabled",
      "recording_replay_buffer": "disabled",
      "recording_replay_buffer_minutes": 5,
      "recording_output_dir": "",
    },
  },
  {
    id: "advanced",
    name: "Advanced",
    group: "host",
    groupLabel: "Host & Runtime",
    summary: "Compatibility flags, codec advertising, capture path, and encoder selection.",
    options: {
      "fec_percentage": 20,
      "qp": 28,
      "min_threads": 2,
      "limit_framerate": "enabled",
      "envvar_compatibility_mode": "disabled",
      "legacy_ordering": "disabled",
      "ignore_encoder_probe_failure": "disabled",
      "browser_streaming": "disabled",
      "hevc_mode": 0,
      "av1_mode": 0,
      "capture": "",
      "encoder": "",
    },
  },
  {
    id: "ai",
    name: "AI",
    group: "host",
    groupLabel: "Host & Runtime",
    summary: "Provider choice, runtime behavior, cache policy, and optimization defaults.",
    searchAliases: ["auto quality", "headless quality", "adaptive bitrate", "per game stream profile"],
    options: {
      "ai_enabled": "disabled",
      "ai_provider": "anthropic",
      "ai_model": "",
      "ai_auth_mode": "",
      "ai_api_key": "",
      "ai_base_url": "",
      "ai_use_subscription": "disabled",
      "ai_codex_home": "",
      "ai_timeout_ms": 5000,
      "ai_cache_ttl_hours": 168,
    },
  },
  {
    id: "nv",
    name: "NVIDIA NVENC Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "Latency, bitrate shaping, AQ, and NVIDIA-specific hardware encode behavior.",
    options: {
      "nvenc_preset": 1,
      "nvenc_twopass": "quarter_res",
      "nvenc_split_encode_mode": "disabled",
      "nvenc_spatial_aq": "disabled",
      "nvenc_vbv_increase": 0,
      "nvenc_realtime_hags": "enabled",
      "nvenc_latency_over_power": "enabled",
      "nvenc_opengl_vulkan_on_dxgi": "enabled",
      "nvenc_h264_cavlc": "disabled",
      "nvenc_intra_refresh": "disabled"
    },
  },
  {
    id: "qsv",
    name: "Intel QuickSync Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "Intel preset, entropy coding, and HEVC fallback behavior.",
    options: {
      "qsv_preset": "medium",
      "qsv_coder": "auto",
      "qsv_slow_hevc": "disabled",
    },
  },
  {
    id: "amd",
    name: "AMD AMF Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "AMF rate control, quality, VBAQ, and AMD-specific encode tuning.",
    options: {
      "amd_usage": "ultralowlatency",
      "amd_rc": "vbr_latency",
      "amd_enforce_hrd": "disabled",
      "amd_quality": "balanced",
      "amd_preanalysis": "disabled",
      "amd_vbaq": "enabled",
      "amd_coder": "auto",
    },
  },
  {
    id: "vt",
    name: "VideoToolbox Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "Apple VideoToolbox entropy coding, realtime mode, and software fallback.",
    options: {
      "vt_coder": "auto",
      "vt_software": "auto",
      "vt_realtime": "enabled",
    },
  },
  {
    id: "vaapi",
    name: "VA-API Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "Linux VA-API quality, rate control, and bitrate behavior for AMD and Intel GPUs.",
    options: {
      "vaapi_quality": "auto",
      "vaapi_rc": "auto",
      "vaapi_blbrc": "auto",
      "vaapi_strict_rc_buffer": "disabled",
    },
  },
  {
    id: "vulkan",
    name: "Vulkan Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "Experimental Linux Vulkan Video tuning, strict explicit selection, and the AMD Auto policy for Private Stream and Gamescope Stream.",
    options: {
      "vk_tune": 2,
      "vk_rc_mode": 2,
      "vk_quality": "0",
    },
  },
  {
    id: "sw",
    name: "Software Encoder",
    group: "encoders",
    groupLabel: "Encoder Profiles",
    summary: "CPU encoding preset and tune selection for fallback and low-GPU paths.",
    options: {
      "sw_preset": "superfast",
      "sw_tune": "zerolatency",
    },
  },
])

provide('platform', computed(() => platform.value))

const activeTabMeta = computed(() => tabs.value.find(tab => tab.id === currentTab.value))
const encoderTabs = computed(() => tabs.value.filter(tab => tab.group === 'encoders'))
const currentTabIsEncoder = computed(() => activeTabMeta.value?.group === 'encoders')
const activeNavId = computed(() => currentTabIsEncoder.value ? 'encoders' : currentTab.value)
function normalizeSearchValue(value) {
  return String(value || '').toLowerCase().trim()
}

function translatedSearchText(key) {
  const translated = i18n?.t?.(key)
  if (typeof translated !== 'string') return ''
  return normalizeSearchValue(translated === key ? '' : translated)
}

function optionSearchText(optionKey) {
  return [
    normalizeSearchValue(optionKey),
    translatedSearchText(`config.${optionKey}`),
    translatedSearchText(`config.${optionKey}_desc`)
  ]
    .filter(Boolean)
    .join(' ')
}

function optionSearchMetadata(optionKey) {
  const aliases = {
    adapter_name: ["gpu display adapter", "encoder gpu", "display pairing discovery"],
    output_name: ["monitor output", "display output", "display pairing discovery"],
    dd_configuration_option: ["display device", "virtual display", "display pairing"],
    headless_mode: ["headless stream", "hidden output", "linux setup"],
    linux_use_cage_compositor: ["private compositor", "labwc", "wayland headless"],
    linux_prefer_gpu_native_capture: ["gpu native", "wayland nvidia copy", "dmabuf", "cuda", "nvenc residency"],
    linux_capture_profile: ["capture diagnostics", "profiling", "copy path"],
    ai_enabled: ["auto quality", "profile optimizer", "per game tuning"],
    adaptive_bitrate_enabled: ["auto quality", "adaptive bitrate", "headless quality"],
    ai_codex_home: ["codex home", "runtime home", "subscription auth"],
    // Client stream pacing only. Host adaptive sync is a separate Doctor diagnostic, not this option.
    vrr_source_pacing: ["vrr", "source pacing", "source paced", "variable refresh rate", "stream pacing"],
  }

  return {
    label: translatedSearchText(`config.${optionKey}`) || optionKey,
    description: [translatedSearchText(`config.${optionKey}_desc`), optionSearchText(optionKey)].filter(Boolean).join(' '),
    aliases: aliases[optionKey] || [],
  }
}

const searchResults = computed(() => rankSettingsSearchTabs(tabs.value, searchQuery.value, optionSearchMetadata))

const matchingTabs = computed(() => searchResults.value.map((entry) => entry.tab))
// The PyroWave card is not an option, so a search for it lands on the encoder tab that carries its
// aliases and focuses the card instead of that tab's first option.
const pyrowaveSearchQuery = computed(() => {
  const query = normalizeSettingsSearchQuery(searchQuery.value)
  return query.length >= 3 && PYROWAVE_SEARCH_ALIASES.some((alias) => {
    const normalized = normalizeSettingsSearchQuery(alias)
    return normalized.startsWith(query) || query.includes(normalized)
  })
})
const matchedOptionByTab = computed(() => Object.fromEntries(
  searchResults.value.map((entry) => [
    entry.tab.id,
    pyrowaveSearchQuery.value && entry.tab.id === pyrowaveSearchTabId.value && !entry.matchedOptionKeys.length
      ? PYROWAVE_SEARCH_TARGET
      : entry.firstOptionKey,
  ])
))
const tabGroups = computed(() => {
  const order = [
    { id: 'core', label: 'Core Setup' },
    { id: 'host', label: 'Host & Runtime' },
  ]

  return order
    .map(group => ({
      ...group,
      items: matchingTabs.value
        .filter(tab => tab.group === group.id)
        .map(tab => ({ id: tab.id, name: tab.name })),
    }))
    .filter(group => group.items.length > 0)
    .concat(
      encoderTabs.value.some(tab => matchingTabs.value.some(match => match.id === tab.id))
        ? [{
            id: 'encoders',
            label: 'Encoder Profiles',
            items: [{ id: 'encoders', name: 'Encoder Profiles' }],
          }]
        : []
    )
})
const mobileNavItems = computed(() => tabGroups.value.flatMap(group => group.items))
const mobileNavStrip = ref(null)

function revealCurrentCategory() {
  const strip = mobileNavStrip.value
  const current = strip?.querySelector('[aria-current="page"]')
  if (!current || !strip.clientWidth) return
  const viewport = strip.getBoundingClientRect()
  const item = current.getBoundingClientRect()
  // Only scroll the category strip. Entering a panel must not move the page vertically.
  if (item.left < viewport.left) strip.scrollLeft += item.left - viewport.left
  else if (item.right > viewport.right) strip.scrollLeft += item.right - viewport.right
}

watch([mobileNavStrip, activeNavId, mobileNavItems], revealCurrentCategory, { flush: 'post' })
const searchSummary = computed(() => i18n.t('config.search_results', { query: searchQuery.value, count: matchingTabs.value.length }))
const searchHasResults = computed(() => matchingTabs.value.length > 0)
const PYROWAVE_SEARCH_TARGET = 'pyrowave'
// No bare client or codec words: a search for Nova or a codec is not a search for this card.
const PYROWAVE_SEARCH_ALIASES = ['pyrowave', 'pyro wave', 'wavelet codec']
// The encoder tab that carries the PyroWave aliases: the first one this platform keeps, set on load.
const pyrowaveSearchTabId = ref('')
const sectionHashTabs = {
  encryption_and_trust: 'network',
  artwork_integration: 'general',
  ai_explanations: 'ai',
}
const sensitiveValuePattern = /(api[_-]?key|token|password|credential|secret|cert|pkey|private[_-]?key)/i
const hasUnsavedChanges = computed(() => {
  if (!config.value || !initialSerialized.value) return false
  return JSON.stringify(serialize()) !== initialSerialized.value
})
// What the page can say about its settings. Saved-but-waiting-for-restart is its own state: only the
// host's save answer may say settings are already in use, and nothing here claims more than that.
const saveState = computed(() => {
  if (restarting.value) {
    return { id: 'restarting', badge: i18n.t('config.restarting'), page: i18n.t('config.restarting'), tone: 'border-info/30 bg-info/10 text-info-bright' }
  }
  if (hasUnsavedChanges.value) {
    return { id: 'unsaved', badge: i18n.t('config.pending_badge'), page: i18n.t('config.unsaved_changes'), tone: 'border-warning/40 bg-warning/10 text-warning' }
  }
  if (restartPending.value || (saved.value && savedNeedsRestart.value)) {
    return { id: 'saved_restart_needed', badge: i18n.t('config.saved_restart_needed_badge'), page: i18n.t('config.saved_restart_needed_badge'), tone: 'border-warning/40 bg-warning/10 text-warning' }
  }
  if (saved.value) {
    return { id: 'saved_live', badge: i18n.t('config.saved_live_badge'), page: i18n.t('config.all_changes_saved'), tone: 'border-success/30 bg-success/10 text-success' }
  }
  return { id: 'saved', badge: i18n.t('config.saved_badge'), page: i18n.t('config.all_changes_saved'), tone: 'border-storm/30 bg-storm/10 text-silver' }
})
const optionMetadataByKey = computed(() => {
  const entries = []
  tabs.value.forEach((tab) => {
    Object.keys(tab.options).forEach((key) => {
      entries.push([key, tab])
    })
  })
  return Object.fromEntries(entries)
})
const savedConfig = computed(() => {
  if (!initialSerialized.value) return null
  try {
    return JSON.parse(initialSerialized.value)
  } catch {
    return null
  }
})

const pendingChanges = computed(() => {
  const baseline = savedConfig.value
  if (!config.value || !baseline) return []
  const current = serialize()
  const keys = Array.from(new Set([
    ...Object.keys(baseline),
    ...Object.keys(current),
  ]))

  return keys
    .filter(key => JSON.stringify(baseline[key]) !== JSON.stringify(current[key]))
    .map((key) => {
      const tab = optionMetadataByKey.value[key]
      return {
        key,
        label: settingLabel(key),
        section: tab?.name || i18n.t('config.configuration'),
        tabId: tab?.id || 'general',
        before: formatPendingValue(key, baseline[key]),
        after: formatPendingValue(key, current[key]),
        impact: pendingChangeImpact(key),
      }
    })
})
const activePanelTitle = computed(() => currentTabIsEncoder.value ? 'Encoder Profiles' : (activeTabMeta.value?.name || 'General'))
const activePanelGroupLabel = computed(() => currentTabIsEncoder.value ? 'Encoder Profiles' : (activeTabMeta.value?.groupLabel || 'Core Setup'))
const activePanelSummary = computed(() => {
  if (currentTabIsEncoder.value) {
    return 'Choose the hardware or software encode profile Polaris should use when that path is active. Each profile keeps its own tuning without cluttering the main host settings map.'
  }
  return activeTabMeta.value?.summary || 'Adjust the active Polaris section.'
})
const commandCenterTitle = computed(() => {
  if (searchQuery.value && !searchHasResults.value) return i18n.t('config.search_empty_heading')
  if (searchQuery.value) return i18n.t('config.search_focus_heading')
  if (hasUnsavedChanges.value) return i18n.t('config.unsaved_banner')
  return i18n.t('config.saved_banner')
})
const commandCenterNote = computed(() => {
  if (searchQuery.value && !searchHasResults.value) {
    return i18n.t('config.search_empty_desc', { query: searchQuery.value })
  }
  if (searchQuery.value) {
    return i18n.t('config.search_focus_desc', { query: searchQuery.value, count: matchingTabs.value.length })
  }
  // Pending edits: the title says so and the restart consequence is the one
  // disclosure under Save and restart Polaris, so no second copy of it here.
  if (hasUnsavedChanges.value) return ''
  // Restart needed: the disconnect consequence is the one disclosure under Save and
  // restart Polaris, so this note says only that the restart is still to come. The
  // save toast keeps the full note, because it carries its own Restart action.
  if (restartPending.value) return i18n.t('config.saved_restart_needed_command_note')
  if (saved.value) {
    return savedNeedsRestart.value ? i18n.t('config.saved_restart_needed_command_note') : i18n.t('config.saved_live_note')
  }
  return i18n.t('config.command_saved_restart_note')
})
const activePanelHeroCopy = computed(() => {
  if (searchQuery.value) {
    return searchHasResults.value ? searchFocusCopy.value : searchEmptyCopy.value
  }
  return activePanelSummary.value
})
const searchFocusCopy = computed(() => i18n.t('config.search_focus_desc', {
  query: searchQuery.value,
  count: matchingTabs.value.length,
}))
const searchEmptyCopy = computed(() => i18n.t('config.search_empty_desc', { query: searchQuery.value }))

function shouldShowTab(tabId) {
  if (searchQuery.value) {
    return matchingTabs.value.some(tab => tab.id === tabId)
  }
  return currentTab.value === tabId
}

function settingLabel(key) {
  const label = i18n?.t?.(`config.${key}`)
  return label && label !== `config.${key}` ? label : key
}

function formatPendingValue(key, value) {
  if (sensitiveValuePattern.test(key)) {
    return value === undefined || value === '' || value === null
      ? i18n.t('config.pending_changes_empty_value')
      : i18n.t('config.pending_changes_hidden_value')
  }
  if (value === undefined) return i18n.t('config.pending_changes_not_set')
  if (value === null || value === '') return i18n.t('config.pending_changes_empty_value')
  if (Array.isArray(value) || typeof value === 'object') return JSON.stringify(value)
  return String(value)
}

function pendingChangeImpact(key) {
  const liveFields = responseOnlyConfig.value.client_settings_live_fields
  const restartFields = responseOnlyConfig.value.client_settings_restart_fields
  if (Array.isArray(liveFields) && liveFields.includes(key)) {
    return i18n.t('config.pending_changes_live_apply')
  }
  if (Array.isArray(restartFields) && restartFields.includes(key)) {
    return i18n.t('config.pending_changes_restart_required')
  }
  return i18n.t('config.pending_changes_restart_required')
}

function onSearch() {
  if (!searchQuery.value) {
    clearSearchHighlight()
  }
}

function clearSearch() {
  searchQuery.value = ''
  clearSearchHighlight()
}

function onSearchEscape(event) {
  if (!searchQuery.value || event?.isComposing) return
  // Only a non-empty search is consumed, so Escape still reaches anything else listening.
  event.preventDefault()
  clearSearch()
}

const SEARCH_FOCUSABLE = 'input:not([type="hidden"]):not([disabled]), select:not([disabled]), textarea:not([disabled]), button:not([disabled]), [tabindex]:not([tabindex="-1"])'

async function focusTopSearchMatch(event) {
  // Enter that confirms an input-method composition (for example CJK text) is not a request to jump.
  if (event?.isComposing || !normalizeSettingsSearchQuery(searchQuery.value)) return
  const top = searchResults.value[0]
  if (!top) return
  event?.preventDefault?.()
  currentTab.value = top.tab.id
  const optionKey = matchedOptionByTab.value[top.tab.id]
  await focusSearchTarget(optionKey)
  const target = resolveSearchTarget(optionKey)
  if (!target) return
  // Prefer the setting's own field; otherwise the first control in its block.
  const field = settingsContentRef.value?.querySelector?.(`#${escapeSelector(optionKey)}`)
  const control = field?.matches?.(SEARCH_FOCUSABLE) ? field
    : target.matches?.(SEARCH_FOCUSABLE) ? target : target.querySelector?.(SEARCH_FOCUSABLE)
  control?.focus?.({ preventScroll: true })
}

/**
 * Open every collapsed disclosure that encloses `target`, outermost first, so a matched setting
 * can be seen and focused. Disclosures that do not contain it stay as they are.
 */
function openEnclosingDisclosures(target) {
  const enclosing = []
  for (let node = target?.closest?.('details'); node; node = node.parentElement?.closest('details')) {
    enclosing.push(node)
  }
  for (const details of enclosing.reverse()) {
    if (!details.open) details.open = true
  }
}

function escapeSelector(value) {
  if (typeof window !== 'undefined' && window.CSS?.escape) {
    return window.CSS.escape(value)
  }
  return String(value).replace(/["\\#.:()[\]]/g, '\\$&')
}

function clearSearchHighlight() {
  if (highlightedSearchTarget) {
    highlightedSearchTarget.classList.remove('settings-search-hit')
    highlightedSearchTarget = null
  }
  if (searchHighlightTimeout) {
    clearTimeout(searchHighlightTimeout)
    searchHighlightTimeout = null
  }
}

function captureResponseOnlyConfig(source) {
  responseOnlyConfig.value = {}
  for (const key of resolveConfigResponseOnlyKeys(source)) {
    if (source[key] !== undefined) {
      responseOnlyConfig.value[key] = source[key]
    }
  }
}

function resolveSearchTarget(optionKey) {
  // The PyroWave card sits above the encoder switcher, outside the tab content.
  if (optionKey === PYROWAVE_SEARCH_TARGET) return document.querySelector('[data-pyrowave-card]')
  if (!settingsContentRef.value || !optionKey) return null
  const escaped = escapeSelector(optionKey)
  const root = settingsContentRef.value
  const directMatch = root.querySelector(`[data-setting-key="${optionKey}"]`)
  if (directMatch) return directMatch

  const field = root.querySelector(`#${escaped}`)
  if (field) {
    return (
      field.closest('[data-setting-key]') ||
      field.closest('.settings-search-block') ||
      field.parentElement ||
      field
    )
  }

  const label = root.querySelector(`label[for="${escaped}"]`)
  if (label) {
    return label.closest('[data-setting-key]') || label.parentElement || label
  }

  return null
}

function resolveSectionTarget(sectionId) {
  if (!settingsContentRef.value || !sectionId) return null
  return settingsContentRef.value.querySelector(`#${escapeSelector(sectionId)}`)
}

async function focusSearchTarget(optionKey) {
  if (!optionKey) return
  await nextTick()
  const target = resolveSearchTarget(optionKey)
  if (!target) return

  clearSearchHighlight()
  openEnclosingDisclosures(target)
  highlightedSearchTarget = target
  target.classList.add('settings-search-hit')
  target.scrollIntoView?.({ behavior: 'smooth', block: 'center', inline: 'nearest' })

  searchHighlightTimeout = window.setTimeout(() => {
    clearSearchHighlight()
  }, 2200)
}

function selectNavTab(tabId) {
  if (tabId === 'encoders') {
    currentTab.value = currentTabIsEncoder.value
      ? currentTab.value
      : (encoderTabs.value[0]?.id || currentTab.value)
    return
  }
  currentTab.value = tabId
}

async function jumpToChangedSetting(optionKey) {
  const tabId = optionMetadataByKey.value[optionKey]?.id
  if (tabId) {
    currentTab.value = tabId
  }
  await focusSearchTarget(optionKey)
}

async function focusSectionTarget(sectionId) {
  await nextTick()
  const target = resolveSectionTarget(sectionId)
  if (!target) return
  target.scrollIntoView?.({ behavior: 'smooth', block: 'start', inline: 'nearest' })
}

async function configSaveFailureMessage(response) {
  if (response?.status === 412) return 'Settings changed on the host. Refresh Settings and review your changes before saving.'
  const fallbackMessage = 'Failed to save configuration'
  if (!response || typeof response.text !== 'function') return fallbackMessage

  try {
    const detail = (await response.text()).trim()
    return detail ? `${fallbackMessage}: ${detail}` : fallbackMessage
  } catch {
    return fallbackMessage
  }
}

function serialize() {
  // Validate fallback mode
  if (config.value.fallback_mode && !config.value.fallback_mode.match(/^\d+x\d+x\d+$/)) {
    config.value.fallback_mode = fallbackDisplayModeCache
  } else {
    fallbackDisplayModeCache = config.value.fallback_mode
  }
  let configCopy = JSON.parse(JSON.stringify(config.value))
  if (configCopy.clear_steamgriddb_api_key !== true) {
    delete configCopy.clear_steamgriddb_api_key
  }
  configCopy.global_prep_cmd = global_prep_cmd.value.filter(cmd => (cmd.do && cmd.do.trim()) || (cmd.undo && cmd.undo.trim()))
  configCopy.global_state_cmd = global_state_cmd.value.filter(cmd => (cmd.do && cmd.do.trim()) || (cmd.undo && cmd.undo.trim()))
  configCopy.dd_mode_remapping = configCopy.dd_mode_remapping
  configCopy.server_cmd = server_cmd.value.filter(cmd => (cmd.name && cmd.cmd && cmd.name.trim() && cmd.cmd.trim()))

  // Serialize trusted_subnets as comma-separated string for list_string_f parser
  if (Array.isArray(configCopy.trusted_subnets)) {
    configCopy.trusted_subnets = configCopy.trusted_subnets.filter(s => s && s.trim()).join(',')
  }

  delete configCopy.adaptive_bitrate_enabled
  stripConfigResponseOnly(configCopy)

  return configCopy
}

// leavingPage: Save and Leave. It reports the host's answer and never offers a restart, because the page
// that could restart Polaris is about to close; the restart waits until the player asks for it.
function save({ leavingPage = false } = {}) {
  if (!config.value || saving.value) return Promise.resolve(false)
  saving.value = true
  saved.value = false
  restarted.value = false

  let configCopy = serialize()
  // The response confirms this submission, not edits typed while it was in flight.
  const submittedSerialized = JSON.stringify(configCopy)
  const clearSteamGridDbApiKey = configCopy.clear_steamgriddb_api_key === true
  // Only whether a key was typed is kept; the key itself never leaves the form.
  const savingSteamGridDbKey = typeof configCopy.steamgriddb_api_key === 'string' && configCopy.steamgriddb_api_key.trim() !== '' && !clearSteamGridDbApiKey
  const previous = JSON.parse(initialSerialized.value || '{}')

  tabs.value.forEach(tab => {
    Object.keys(tab.options).forEach(optionKey => {
      let delete_value = false
      if (JSON.stringify(configCopy[optionKey]) === JSON.stringify(tab.options[optionKey])) {
        delete_value = true
      }
      if (delete_value && !(optionKey === 'steamgriddb_api_key' && clearSteamGridDbApiKey)) {
        // Omission preserves settings. Returning an edited option to its
        // default must explicitly reset it; blank secret placeholders still
        // mean unchanged, with clearing owned by the existing clear flags.
        const secret = ['api_key', 'ai_api_key', 'steamgriddb_api_key'].includes(optionKey)
        if (!secret && JSON.stringify(previous[optionKey]) !== JSON.stringify(configCopy[optionKey])) {
          configCopy[optionKey] = null
        } else {
          delete configCopy[optionKey]
        }
      }
    })
  })

  return fetch("./api/config", {
    credentials: 'include',
    headers: { 'Content-Type': 'application/json', ...(config.value.configuration_revision
      ? { 'If-Match': `"${config.value.configuration_revision}"` } : {}) },
    method: 'POST',
    body: JSON.stringify(configCopy),
  }).then(async (r) => {
    if (r.status === 200) {
      const result = await r.json()
      config.value.configuration_revision = result.configuration_revision
      // The host read the file to save it, so it is not refused any more.
      settingsRefusal.value = null
      reportSettingsReadable()
      saved.value = true
      // A live save does not make an earlier restart-needed save live.
      savedNeedsRestart.value = saveNeedsRestart(result) || restartPending.value
      restartPending.value = savedNeedsRestart.value
      initialSerialized.value = submittedSerialized
      if (leavingPage) {
        toast(savedNeedsRestart.value ? i18n.t('config.saved_restart_later_note') : i18n.t('config.saved_live_note'), 'success', 8000)
      } else if (savingSteamGridDbKey && returnTarget.value && router) {
        toast(i18n.t(savedNeedsRestart.value ? 'config.key_saved_returning_restart_later' : 'config.key_saved_returning'), 'success', 8000)
        router.push(returnTarget.value.route)
      } else if (savedNeedsRestart.value) {
        toast(
          i18n.t('config.saved_restart_needed_note') || 'Saved. Polaris uses these settings after it restarts.',
          'success',
          8000,
          {
            label: i18n.t('config.restart_now'),
            handler: () => apply()
          }
        )
      } else {
        toast(i18n.t('config.saved_live_note') || 'Saved. Polaris is already using these settings.', 'success', 5000)
      }
      return saved.value
    }
    else {
      // The host answers a save it cannot make because it refused the settings
      // file the way it answers the read, so say why and how to fix it (#782).
      const refusal = await readSettingsSaveRefusal(r)
      if (refusal) {
        if (!disposed) settingsRefusal.value = refusal
        toast(settingsRefusalSentence(i18n.t('config.save_unreadable'), refusal), 'error', 12000)
        return false
      }
      toast(await configSaveFailureMessage(r), 'error')
      return false
    }
  }).finally(() => {
    saving.value = false
  })
}

async function refreshHostCapabilities(generation) {
  // Own legacy capabilities beside the reset snapshot, even while A/V is closed.
  // Refresh only response fields so edits made during restart remain intact.
  try {
    const response = await fetch('./api/config', { credentials: 'include', cache: 'no-store' })
    if (!response.ok) {
      const refusal = await readSettingsRefusal(response)
      if (refusal) reportSettingsUnreadable(refusal)
      if (refusal && !disposed && generation === hostGeneration.value) settingsRefusal.value = refusal
      return
    }
    reportSettingsReadable()
    const data = await response.json()
    if (disposed || generation !== hostGeneration.value || !config.value) return
    settingsRefusal.value = null
    if (Array.isArray(data.stream_display_mode_options)) {
      config.value.stream_display_mode_options = data.stream_display_mode_options
      responseOnlyConfig.value.stream_display_mode_options = data.stream_display_mode_options
    }
    // The Host Virtual Display card words itself by backend, and installing
    // EVDI changes the backend across a restart. The codec support panel is a
    // live probe result: encoder selection can change what Polaris advertises.
    for (const key of ['vdisplayAvailable', 'vdisplayBackend', 'encoder_codec_support']) {
      if (key in data) {
        config.value[key] = data[key]
        responseOnlyConfig.value[key] = data[key]
      }
    }
  } catch {
    // Keep the last capability snapshot if the restarted host is unavailable.
  }
}

// A restart from the tray, systemd, or a reboot never runs apply(), so an open
// settings tab would keep the capability answers from before it. Re-read them
// when the operator comes back to the tab; the hostGeneration bump also
// refreshes the mode cards and the virtual display panel.
const HOST_RETURN_REFRESH_INTERVAL_MS = 5000
let lastHostReturnRefresh = 0

function refreshHostOnReturn() {
  if (disposed || restarting.value || !config.value) return
  if (document.visibilityState !== 'visible') return
  const now = Date.now()
  if (now - lastHostReturnRefresh < HOST_RETURN_REFRESH_INTERVAL_MS) return
  lastHostReturnRefresh = now
  refreshHostCapabilities(++hostGeneration.value)
}

function apply() {
  if (restarting.value) return
  saved.value = false
  restarted.value = false
  let savedPromise = save()

  savedPromise.then((result) => {
    if (result === true) {
      restarting.value = true
      restarted.value = true
      toast(i18n.t('config.restart_note') || 'Polaris is restarting...', 'info', 5000)
      requestHostRestart({
        onReady: (readiness) => {
          // Capabilities depend on the newly loaded host configuration. Keep
          // local form edits, but retire status fetched before this restart.
          if (disposed) return
          refreshHostCapabilities(++hostGeneration.value)
          saved.value = false
          restarted.value = false
          restarting.value = false
          restartPending.value = false
          if (readiness?.settingsUnreadable) {
            settingsRefusal.value = readiness.settingsUnreadable
            toast(i18n.t('config.restart_ready_unreadable') || 'Polaris is back online, but it cannot read its settings file.', 'error', 8000)
            return
          }
          toast(i18n.t('config.restart_ready') || 'Polaris is back online.', 'success', 5000)
        },
        onTimeout: () => {
          saved.value = false
          restarted.value = false
          restarting.value = false
          toast(i18n.t('config.restart_timeout') || 'Restart requested. If the Web UI is still unavailable, wait a moment and refresh manually.', 'info', 8000)
        },
      }).catch((e) => {
        console.error(e)
        restarting.value = false
        toast(i18n.t('config.restart_error') || 'Failed to request Polaris restart.', 'error', 8000)
      })
    }
  })
}

function resetLocalChanges() {
  if (!initialSerialized.value) return
  const serialized = JSON.parse(initialSerialized.value)
  Object.keys(config.value).forEach((key) => { delete config.value[key] })
  Object.assign(config.value, serialized, responseOnlyConfig.value)
  global_prep_cmd.value = Array.isArray(serialized.global_prep_cmd) ? serialized.global_prep_cmd : []
  global_state_cmd.value = Array.isArray(serialized.global_state_cmd) ? serialized.global_state_cmd : []
  server_cmd.value = Array.isArray(serialized.server_cmd) ? serialized.server_cmd : []
  saved.value = false
  restarted.value = false
}

function resetLocalChange(optionKey) {
  if (!initialSerialized.value || !config.value) return
  const serialized = JSON.parse(initialSerialized.value)
  if (serialized[optionKey] === undefined) {
    delete config.value[optionKey]
  } else {
    config.value[optionKey] = JSON.parse(JSON.stringify(serialized[optionKey]))
  }

  if (optionKey === 'global_prep_cmd') {
    global_prep_cmd.value = Array.isArray(serialized.global_prep_cmd) ? serialized.global_prep_cmd : []
  }
  if (optionKey === 'global_state_cmd') {
    global_state_cmd.value = Array.isArray(serialized.global_state_cmd) ? serialized.global_state_cmd : []
  }
  if (optionKey === 'server_cmd') {
    server_cmd.value = Array.isArray(serialized.server_cmd) ? serialized.server_cmd : []
  }

  saved.value = false
  restarted.value = false
}

function retrySettings() {
  // With settings on screen, only re-ask whether the file reads again, so
  // local edits stay; before that, load them from the start.
  if (config.value) {
    refreshHostCapabilities(++hostGeneration.value)
    return
  }
  loadConfig()
}

// created() logic
function loadConfig() {
  if (loadingConfig.value) return
  loadingConfig.value = true
  settingsRefusal.value = null
  loadFailure.value = ''
  fetch("./api/config", { credentials: 'include' })
  .then(readConfigResponse)
  .then((r) => {
    config.value = r
    captureResponseOnlyConfig(config.value)
    platform.value = config.value.platform

    if (platform.value === "windows") {
      tabs.value = tabs.value.filter((el) => el.id !== "vt" && el.id !== "vaapi")
    }
    if (platform.value === "linux") {
      tabs.value = tabs.value.filter((el) => el.id !== "amd" && el.id !== "qsv" && el.id !== "vt")
      let nvTab = tabs.value.find(t => t.id === "nv")
      if (nvTab) nvTab.name = "NVIDIA NVENC \u2605"
      // PyroWave is Linux only; its card is found from the first encoder profile the switcher opens.
      const firstEncoderTab = tabs.value.find(t => t.group === "encoders")
      if (firstEncoderTab) {
        firstEncoderTab.searchAliases = [...(firstEncoderTab.searchAliases || []), ...PYROWAVE_SEARCH_ALIASES]
        pyrowaveSearchTabId.value = firstEncoderTab.id
      }
    }
    if (platform.value === "macos") {
      tabs.value = tabs.value.filter((el) => el.id !== "amd" && el.id !== "nv" && el.id !== "qsv" && el.id !== "vaapi")
    }

    // remove values we don't want in the config file
    delete config.value.platform
    delete config.value.status
    delete config.value.version

    vdisplayStatus.value = config.value.vdisplayStatus
    delete config.value.vdisplayStatus

    fallbackDisplayModeCache = config.value.fallback_mode || ""

    // Parse the special options before population if available
    const specialOptions = ["dd_mode_remapping", "global_prep_cmd", "global_state_cmd", "server_cmd"]
    for (const optionKey of specialOptions) {
      if (typeof config.value[optionKey] === "string") {
        config.value[optionKey] = JSON.parse(config.value[optionKey])
      } else {
        config.value[optionKey] = null
      }
    }

    config.value.dd_mode_remapping ??= {mixed: [], resolution_only: [], refresh_rate_only: []}
    config.value.global_prep_cmd ??= []
    config.value.global_state_cmd ??= []
    config.value.server_cmd ??= []

    // Parse trusted_subnets from comma/newline-separated string or JSON array
    if (typeof config.value.trusted_subnets === "string") {
      try {
        const parsed = JSON.parse(config.value.trusted_subnets)
        config.value.trusted_subnets = Array.isArray(parsed) ? parsed : [config.value.trusted_subnets]
      } catch {
        // Plain string like "10.0.0.0/24" or "10.0.0.0/24\n192.168.1.0/24"
        config.value.trusted_subnets = config.value.trusted_subnets
          .split(/[\n,]+/)
          .map(s => s.trim())
          .filter(s => s.length > 0)
      }
    }
    config.value.trusted_subnets ??= []

    // Populate default values from tabs options
    tabs.value.forEach(tab => {
      Object.keys(tab.options).forEach(optionKey => {
        if (config.value[optionKey] === undefined) {
          config.value[optionKey] = JSON.parse(JSON.stringify(tab.options[optionKey]))
        }
      })
    })

    if (platform.value === 'windows') {
      global_prep_cmd.value = config.value.global_prep_cmd.map((i) => {
        i.elevated = !!i.elevated
        return i
      })
      global_state_cmd.value = config.value.global_state_cmd.map((i) => {
        i.elevated = !!i.elevated
        return i
      })
      server_cmd.value = config.value.server_cmd.map((i) => {
        i.elevated = !!i.elevated
        return i
      })
    } else {
      global_prep_cmd.value = config.value.global_prep_cmd
      global_state_cmd.value = config.value.global_state_cmd
      server_cmd.value = config.value.server_cmd
    }

    initialSerialized.value = JSON.stringify(serialize())
  })
  .catch((error) => {
    if (disposed) return
    if (error instanceof SettingsUnreadableError) {
      settingsRefusal.value = error.refusal
      return
    }
    console.error(error)
    loadFailure.value = error?.message || String(error)
  })
  .finally(() => {
    loadingConfig.value = false
  })
}
loadConfig()

function handleHash() {
    // '#/config#key' or, from a key link, '#/config?return=…#key': the target follows the second '#'.
    const hash = window.location.hash
    if (!hash.startsWith('#/config')) return
    const inner = hash.indexOf('#', 1)
    if (inner < 0) return
    const configHash = hash.slice(inner + 1)

    if (configHash) {
      let stripped_hash = configHash

      if (stripped_hash === PYROWAVE_SEARCH_TARGET) {
        selectNavTab('encoders')
        setTimeout(() => {
          focusSearchTarget(PYROWAVE_SEARCH_TARGET)
        }, 400)
        return
      }

      if (sectionHashTabs[stripped_hash]) {
        currentTab.value = sectionHashTabs[stripped_hash]
        setTimeout(() => {
          focusSectionTarget(stripped_hash)
        }, 400)
        return
      }

      tabs.value.forEach(tab => {
        Object.keys(tab.options).forEach(key => {
          if (tab.id === stripped_hash || key === stripped_hash) {
            currentTab.value = tab.id
          }
          if (key === stripped_hash) {
            setTimeout(() => {
              focusSearchTarget(stripped_hash)
            }, 400)
          }

          if (currentTab.value === tab.id) {
            return true
          }
        })
      })
    }
  }

function acceptOwnLiveTuningSave(event) {
  if (config.value?.configuration_revision === event.detail?.previousRevision) {
    config.value.configuration_revision = event.detail.revision
    responseOnlyConfig.value.configuration_revision = event.detail.revision
  }
}

onMounted(() => {
  window.addEventListener('polaris:live-tuning-saved', acceptOwnLiveTuningSave)
  document.addEventListener('visibilitychange', refreshHostOnReturn)
  window.addEventListener('focus', refreshHostOnReturn)
  window.addEventListener('resize', revealCurrentCategory)
  handleHash()
  window.addEventListener("hashchange", handleHash)
})

watch(searchQuery, async (value) => {
  if (value && searchResults.value.length > 0) {
    currentTab.value = searchResults.value[0].tab.id
    await focusSearchTarget(matchedOptionByTab.value[searchResults.value[0].tab.id])
    return
  }

  clearSearchHighlight()
})

watch(currentTab, async (value) => {
  if (!searchQuery.value) return
  await focusSearchTarget(matchedOptionByTab.value[value])
})

onUnmounted(() => {
  disposed = true
  window.removeEventListener('polaris:live-tuning-saved', acceptOwnLiveTuningSave)
  document.removeEventListener('visibilitychange', refreshHostOnReturn)
  window.removeEventListener('focus', refreshHostOnReturn)
  window.removeEventListener('resize', revealCurrentCategory)
  clearSearchHighlight()
  window.removeEventListener("hashchange", handleHash)
})
</script>

<style scoped>
@reference "../app.css";

.settings-nav-button {
  @apply flex w-full items-center rounded-lg border border-storm/15 bg-deep/20 px-4 py-3 text-left transition-[border-color,background-color,color,transform,box-shadow] duration-200 hover:border-storm/35 hover:bg-deep/35;
}

.settings-nav-button.is-active {
  @apply border-ice/40 bg-twilight/35 shadow-[0_10px_30px_rgba(0,0,0,0.18)];
}

.settings-mobile-tabs {
  @apply flex gap-2 overflow-x-auto px-1 py-1 xl:hidden;
  /* Keep native horizontal scroll and its scrollbar available for overflow. */
  scrollbar-width: thin;
}

.settings-mobile-tab {
  @apply min-h-11 whitespace-nowrap rounded-lg border border-storm/25 bg-deep/35 px-3 py-1.5 text-sm text-storm transition-[border-color,background-color,color] duration-200 hover:border-storm/45 hover:text-silver;
}

.settings-mobile-tab.is-active {
  @apply border-ice/40 bg-twilight/35 text-ice;
}

.settings-subnav-button {
  @apply min-h-11 rounded-lg border border-storm/20 bg-deep/35 px-3 py-1.5 text-sm text-storm transition-[border-color,background-color,color] duration-200 hover:border-storm/40 hover:text-silver;
}

.settings-subnav-button.is-active {
  @apply border-ice/40 bg-twilight/35 text-ice;
}
</style>
