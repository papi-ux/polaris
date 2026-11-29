<template>
  <component :is="secured ? 'div' : 'main'" class="relative mx-auto w-full min-w-0 max-w-3xl space-y-5 p-4 sm:p-6" data-guided-setup>
    <section class="section-card space-y-5">
      <header>
        <PolarisWordmark v-if="!secured" class="mb-5 h-auto w-44 max-w-full" />
        <h1 class="page-title">{{ $t('guided.title') }}</h1>
      </header>
      <ol :aria-label="$t('guided.progress')" role="list" class="m-0 flex list-none flex-wrap gap-x-5 gap-y-2 p-0">
        <li v-for="(stage, index) in stages" :key="stage" :aria-current="stage === step ? 'step' : undefined"
          class="flex items-baseline gap-1.5 text-sm" :class="stage === step ? 'font-semibold text-silver' : 'text-support'">
          <span aria-hidden="true" class="font-mono tabular-nums" :class="{ 'text-ice underline decoration-2 underline-offset-4': stage === step }">{{ index + 1 }}.</span>
          <span>{{ $t('guided.' + stage) }}</span>
        </li>
      </ol>
      <section class="space-y-4 border-t border-storm/20 pt-5" :data-guided-step="step">
        <SettingsUnreadableBanner v-if="!secured" />
        <h2 ref="heading" tabindex="-1" class="section-title w-fit focus:outline-none">{{ $t('guided.' + step) }}</h2>
        <template v-if="!secured">
              <p class="mb-4 text-sm leading-relaxed text-support">{{ $t('welcome.create_creds') }}</p>
              <div class="mb-4 rounded-2xl border border-warning/25 bg-warning/10 px-4 py-3 text-sm text-warning-bright">
                {{ $t('welcome.create_creds_alert') }}
              </div>
              <form @submit.prevent="save" class="space-y-4">
                <div>
                  <label for="usernameInput" class="mb-1 block text-sm font-medium text-support">{{ $t('_common.username') }}</label>
                  <input type="text" class="w-full rounded-xl border border-storm/30 bg-void/55 px-3 py-3 text-silver transition-[border-color,background-color,box-shadow] duration-200 focus:border-ice/40 focus:bg-void/70 focus:outline-none focus:shadow-glow" id="usernameInput" autocomplete="username"
                    v-model="passwordData.newUsername" />
                </div>
                <div>
                  <label for="passwordInput" class="mb-1 block text-sm font-medium text-support">{{ $t('_common.password') }}</label>
                  <input type="password" class="w-full rounded-xl border border-storm/30 bg-void/55 px-3 py-3 text-silver transition-[border-color,background-color,box-shadow] duration-200 focus:border-ice/40 focus:bg-void/70 focus:outline-none focus:shadow-glow" id="passwordInput" autocomplete="new-password"
                    v-model="passwordData.newPassword" required />
                </div>
                <div>
                  <label for="confirmPasswordInput" class="mb-1 block text-sm font-medium text-support">{{ $t('welcome.confirm_password') }}</label>
                  <input type="password" class="w-full rounded-xl border border-storm/30 bg-void/55 px-3 py-3 text-silver transition-[border-color,background-color,box-shadow] duration-200 focus:border-ice/40 focus:bg-void/70 focus:outline-none focus:shadow-glow" id="confirmPasswordInput" autocomplete="new-password"
                    v-model="passwordData.confirmNewPassword" required />
                </div>
                <button type="submit" class="focus-ring settings-action-button settings-action-button-primary h-11 w-full" :disabled="loading">
                  {{ loading ? 'Saving…' : 'Save Credentials' }}
                </button>
                <div class="rounded-2xl border border-danger/25 bg-danger/10 px-4 py-3 text-sm text-danger-bright" v-if="error"><b>{{ $t('_common.error') }}</b> {{error}}</div>
              </form>

        </template>
        <GuidedReadiness v-else-if="step === 'check'" :config="configData" :hardware="hardware" :network="network" :loading="reading"
          :patch-config="patchConfig" @saved="savedSetting" />
        <GuidedPlay v-else-if="step === 'play'" :config="configData" :network="network" :patch-config="patchConfig" @saved="savedSetting" />
        <div v-else-if="step === 'library'" class="space-y-3">
          <p class="text-support">{{ $t(desktops.length ? 'guided.library_intro' : 'guided.library_no_desktop') }}</p>
          <!-- A launcher Polaris found leads, with its access and Connect in this step. Browse All, manual and Finish stay. -->
          <FirstRunSources first-run @shown="ids => { firstRunSources = ids }" @dismissed="focusBrowse" @busy-change="value => { catalogBusy = value }" />
          <div class="flex flex-wrap gap-3">
            <RouterLink v-for="app in desktops" :key="app.uuid" data-setup-desktop class="focus-ring settings-action-button settings-action-button-secondary no-underline"
              :to="{path:'/apps', query:{setup:'desktop', target:app.uuid}}">{{ desktops.length === 1 ? $t('guided.open_desktop') : $t('guided.open_desktop_named', { name: app.name }) }}</RouterLink>
            <RouterLink data-setup-manual class="focus-ring settings-action-button settings-action-button-secondary no-underline" to="/apps?setup=manual">{{ $t('guided.manual') }}</RouterLink>
            <RouterLink data-setup-source class="focus-ring settings-action-button no-underline" :class="firstRunSources.length ? 'settings-action-button-secondary' : 'settings-action-button-primary'"
              to="/plugins?setup=source">{{ $t(firstRunSources.length ? 'guided.browse_sources' : 'guided.source') }}</RouterLink>
          </div>
          <p class="text-support">{{ $t('guided.paired_library') }}</p>
          <p class="text-sm text-support">{{ $t('guided.skip_library') }}</p>
        </div>
        <div v-if="restartNeeded" role="status" class="surface-subtle space-y-2 p-3">
          <p class="text-support">{{ $t(restartState === 'done' ? 'welcome.restart_done' : restartState === 'timeout' ? 'welcome.restart_timeout' : 'guided.restart_needed') }}</p>
          <button v-if="restartState !== 'done'" type="button" class="focus-ring compact-action" :disabled="restartState === 'restarting'" @click="restartHost">{{ $t(restartState === 'restarting' ? 'welcome.restarting' : 'welcome.restart_now') }}</button>
        </div>
        <p v-if="progressError" class="text-support" role="alert">{{ $t('guided.progress_unavailable') }}</p>
      </section>
      <footer v-if="secured" class="flex flex-wrap items-center justify-between gap-3 border-t border-storm/20 pt-4">
        <button type="button" data-setup-later :disabled="initializing || catalogBusy" class="focus-ring settings-action-button settings-action-button-secondary" @click="leave(false)">{{ $t('guided.later') }}</button>
        <div class="flex flex-wrap gap-2">
          <button v-if="step !== 'check'" type="button" :disabled="catalogBusy" class="focus-ring settings-action-button settings-action-button-secondary" @click="move(-1)">{{ $t('guided.back') }}</button>
          <button v-if="step !== 'library'" type="button" data-setup-next class="focus-ring settings-action-button settings-action-button-primary" :disabled="initializing" @click="move(1)">{{ $t('guided.next') }}</button>
          <button v-else type="button" data-setup-finish :disabled="catalogBusy" class="focus-ring settings-action-button settings-action-button-primary" @click="leave(true)">{{ $t('guided.finish') }}</button>
        </div>
      </footer>
    </section>
    <details v-if="!secured" class="section-card">
      <summary class="focus-ring cursor-pointer font-semibold text-silver">{{ $t('guided.resources') }}</summary>
      <ResourceCard class="mt-4" />
    </details>
  </component>
</template>

<script setup>
import { computed, defineAsyncComponent, getCurrentInstance, nextTick, onMounted, reactive, ref } from 'vue'
import { useRouter } from 'vue-router'
import ResourceCard from '../ResourceCard.vue'
import SettingsUnreadableBanner from '../components/SettingsUnreadableBanner.vue'
import PolarisWordmark from '../components/PolarisWordmark.vue'
import { isPublishedDesktop } from '../library-launch-priority.js'
import GuidedReadiness from '../components/GuidedReadiness.vue'
import GuidedPlay from '../components/GuidedPlay.vue'
import { requestHostRestart } from '../restart-host.js'
import { saveNeedsRestart } from '../config-save-outcome.js'
import { readConfigOrNull, readSettingsSaveRefusal } from '../config-cache.js'
import { reportSettingsReadable, settingsRefusalSentence } from '../settings-unreadable.js'
import { beginSetupBootstrap, cancelSetupBootstrap, readSetupFact, saveSetupProgress, setupProgress } from '../guided-setup.js'

// The Marketplace's own install and grant, shown here as suggestions only. Loaded with the Marketplace's chunk.
const FirstRunSources = defineAsyncComponent(() => import('../components/LibraryCatalog.vue'))

const props = defineProps({ secured: Boolean })
const router = useRouter()
const instance = getCurrentInstance()
const $t = (key, params) => instance?.proxy?.$t?.(key, params) ?? key
const stages = ['credentials', 'check', 'play', 'library']
const step = ref(props.secured ? 'check' : 'credentials')
const heading = ref(null), host = ref(''), library = ref(null)
const configData = ref(null), hardware = ref(null), network = ref(null)
const initializing = ref(props.secured), reading = ref(props.secured), progressError = ref(false)
const restartNeeded = ref(false), restartState = ref('')
const error = ref(''), loading = ref(false)
const passwordData = reactive({ newUsername: 'polaris', newPassword: '', confirmNewPassword: '' })
// The sources suggested or connected in Choose What to Play. While one shows, it leads and the general link reads Browse All.
const firstRunSources = ref([]), catalogBusy = ref(false)
function focusBrowse() { document.querySelector('[data-guided-step="library"] [data-setup-source]')?.focus() }
const desktops = computed(() => library.value?.desktop_allowed === false || !Array.isArray(library.value?.apps)
  ? [] : library.value.apps.filter(isPublishedDesktop))

async function readLibrary() {
  library.value = await readSetupFact('./api/apps')
  host.value = typeof library.value?.host_uuid === 'string' ? library.value.host_uuid : ''
}
onMounted(async () => {
  if (!props.secured) return
  const facts = Promise.all([
    fetch('./api/config', { credentials: 'include' }).then(readConfigOrNull).catch(() => null),
    readSetupFact('./api/setup/hardware'), readSetupFact('./api/support/network-path-probe'),
  ]).then(([config, gpu, path]) => {
    configData.value = config; hardware.value = gpu; network.value = path; reading.value = false
  })
  const [, clients] = await Promise.all([readLibrary(), readSetupFact('./api/clients/list')])
  const count = Array.isArray(clients?.named_certs) ? clients.named_certs.length : null
  const saved = setupProgress(host.value, Date.now(), count)
  if (['check','play','library'].includes(saved)) step.value = saved
  initializing.value = false
  await facts
})
async function move(direction) {
  step.value = stages[Math.max(1, Math.min(3, stages.indexOf(step.value) + direction))]
  saveSetupProgress(host.value, step.value)
  if (step.value === 'library') await readLibrary()
  await nextTick()
  heading.value?.focus()
}
async function leave(finish) {
  if (!host.value) await readLibrary()
  if (host.value) saveSetupProgress(host.value, finish ? 'done' : step.value)
  else if (finish) { progressError.value = true; return }
  await router.push('/')
}
function savedSetting(outcome) {
  if (outcome?.restartRequired) { restartNeeded.value = true; restartState.value = '' }
}

async function patchConfig(body) {
  if (!configData.value?.configuration_revision) return { ok: false, error: $t('guided.settings_unavailable') }
  try {
    const response = await fetch('./api/config', {
      method: 'PATCH',
      credentials: 'include',
      headers: {
        'Content-Type': 'application/json',
        ...(configData.value?.configuration_revision ? { 'If-Match': `"${configData.value.configuration_revision}"` } : {}),
      },
      body: JSON.stringify(body),
    })
    // A refused settings file answers with the file, the reason and the fix (#782). The step shows
    // the reason and the fix where it used to show the bare code, and the banner shows all three.
    const refusal = await readSettingsSaveRefusal(response)
    if (refusal) {
      return { ok: false, error: settingsRefusalSentence($t('welcome.settings_unreadable'), refusal) }
    }
    let payload = null
    try {
      payload = await response.json()
    } catch {
      payload = null
    }
    if (!response.ok || payload?.status === false) {
      return { ok: false, error: payload?.error || `HTTP ${response.status}` }
    }
    reportSettingsReadable()
    // What was saved is now the host's value, so a step opened again starts from it. Secrets
    // are never kept in the page.
    configData.value = { ...configData.value, ...body, ...(payload?.configuration_revision ? { configuration_revision: payload.configuration_revision } : {}) }
    return { ok: true, restartRequired: saveNeedsRestart(payload) }
  } catch {
    return { ok: false, error: 'Could not reach Polaris.' }
  }
}


async function restartHost() {
  restartState.value = 'restarting'
  try {
    await requestHostRestart({
      onReady: () => { restartState.value = 'done' },
      onTimeout: () => { restartState.value = 'timeout' },
    })
  } catch {
    restartState.value = 'timeout'
  }
}


async function save() {
  if (passwordData.newPassword !== passwordData.confirmNewPassword) {
    error.value = "Password mismatch"
    return
  }
  error.value = null
  if (loading.value) return
  loading.value = true
  beginSetupBootstrap()

  try {
    const response = await fetch("./api/password", {
      credentials: 'include',
      headers: { 'Content-Type': 'application/json' },
      method: 'POST',
      body: JSON.stringify(passwordData),
    })

    if (response.status === 401) {
      cancelSetupBootstrap()
      window.location.hash = '#/login'
      return
    }

    if (!response.ok) {
      cancelSetupBootstrap()
      try {
        const payload = await response.json()
        error.value = typeof payload?.error === 'string' && payload.error.trim()
          ? payload.error.trim()
          : `Credential setup failed (HTTP ${response.status})`
      } catch {
        error.value = `Credential setup failed (HTTP ${response.status})`
      }
      return
    }

    const payload = await response.json()
    if (payload.status !== true) {
      cancelSetupBootstrap()
      error.value = payload.error || $t('guided.save_failed')
      return
    }
    passwordData.newPassword = ''
    passwordData.confirmNewPassword = ''
    await router.replace('/setup')
  } catch (e) {
    error.value = "Could not reach Polaris. Check that the service is running, then try again."
  } finally {
    loading.value = false
  }
}


</script>
