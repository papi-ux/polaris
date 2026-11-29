<template>
  <form class="surface-subtle space-y-3 p-3" data-artwork-key-editor aria-label="SteamGridDB API Key" :aria-busy="busy" @submit.prevent="save(false)">
    <label :for="inputId" class="block text-sm font-semibold text-ice">SteamGridDB API Key</label>
    <input :id="inputId" ref="field" v-model="draft" type="password" autocomplete="off" autocapitalize="none" :spellcheck="false"
           class="app-editor-input w-full font-mono" data-key-input :disabled="busy" :placeholder="stored ? 'Enter a replacement key' : 'Paste your API key'" />
    <p class="text-xs text-support">Verify the key with SteamGridDB and save it on this host.
      <a href="https://www.steamgriddb.com/profile/preferences/api" target="_blank" rel="noopener noreferrer" class="focus-ring text-ice underline">Get a Free Key</a>
    </p>
    <p v-if="message" class="text-sm text-ice" role="status" data-key-message>{{ message }}</p>
    <div class="flex flex-wrap gap-2">
      <Button type="submit" :disabled="busy || !draft.trim() || !revision" data-key-save>{{ busy && !removing ? 'Working…' : 'Verify & Save' }}</Button>
      <Button v-if="!revision && !busy" variant="outline" type="button" @click="refreshState">Refresh Key Status</Button>
      <Button v-if="stored && !removing" variant="outline" type="button" :disabled="busy" data-key-remove @click="removing = true">Remove Key</Button>
      <Button variant="ghost" type="button" :disabled="busy" data-key-cancel @click="emit('cancel')">{{ stored ? 'Cancel' : 'Skip for Now' }}</Button>
    </div>
    <div v-if="removing" class="space-y-2" data-key-remove-review>
      <p class="text-sm text-support">Remove the saved key from this host? SteamGridDB searches will need a new key.</p>
      <div class="flex flex-wrap gap-2">
        <Button type="button" variant="outline" :disabled="busy || !revision" @click="save(true)">Confirm Removal</Button>
        <Button type="button" variant="ghost" :disabled="busy" @click="removing = false">Keep Key</Button>
      </div>
    </div>
  </form>
</template>

<script setup>
import { nextTick, onBeforeUnmount, onMounted, ref, useId } from 'vue'
import Button from './Button.vue'
import { clearCachedConfig, readConfigResponse, readSettingsSaveRefusal } from '../config-cache.js'

const emit = defineEmits(['saved', 'cancel'])
const field = ref(null), inputId = useId()
const draft = ref(''), stored = ref(false), revision = ref(''), message = ref('')
const busy = ref(false), removing = ref(false)
const lifetime = new AbortController()
onBeforeUnmount(() => { lifetime.abort(); draft.value = '' })

async function loadState() {
  revision.value = ''
  try {
    const response = await fetch('./api/config', { credentials: 'include', cache: 'no-store', signal: lifetime.signal })
    const state = await readConfigResponse(response)
    if (!state?.configuration_revision || typeof state.has_steamgriddb_api_key !== 'boolean') throw new Error()
    revision.value = state.configuration_revision
    stored.value = state.has_steamgriddb_api_key
    return true
  } catch {
    if (!lifetime.signal.aborted) message.value = 'The host could not confirm its key settings. Refresh key status to try again.'
    return false
  }
}

async function refreshState() {
  if (await loadState()) message.value = stored.value ? 'A key is saved on this host.' : 'Ready for an artwork key.'
}

onMounted(() => {
  nextTick(() => field.value?.focus())
  loadState()
})

const verificationMessages = {
  steamgriddb_unauthorized: 'SteamGridDB rejected the key. Check the value and try again.',
  steamgriddb_rate_limited: 'SteamGridDB has paused requests. Try again in a minute.',
  steamgriddb_key_missing: 'Enter your SteamGridDB API key.',
}

async function save(clear) {
  const value = draft.value.trim()
  if (busy.value || !revision.value || (!clear && !value)) return
  const expected = revision.value
  busy.value = true
  message.value = clear ? 'Removing the saved key…' : 'Checking the key with SteamGridDB…'
  let submitted = false
  try {
    const request = { credentials: 'include', signal: lifetime.signal, headers: { 'Content-Type': 'application/json' } }
    if (!clear) {
      const check = await fetch('./api/covers/key/check', {
        ...request, method: 'POST', body: JSON.stringify({ steamgriddb_api_key: value }),
      })
      const result = await check.json()
      if (!check.ok || result.status !== true || result.code !== 'steamgriddb_ok') {
        message.value = verificationMessages[result.code] || 'SteamGridDB could not verify the key. Try again when the service is available.'
        return
      }
    }
    submitted = true
    const response = await fetch('./api/config', {
      ...request, method: 'PATCH', headers: { ...request.headers, 'If-Match': '"' + expected + '"' },
      body: JSON.stringify(clear ? { clear_steamgriddb_api_key: true, steamgriddb_api_key: '' } : { steamgriddb_api_key: value }),
    })
    if (response.status === 412) {
      message.value = 'Host settings changed. Review the current state and try again.'
      await loadState()
      return
    }
    if (await readSettingsSaveRefusal(response)) {
      message.value = 'The host could not write its settings. See the settings notice for the file and reason.'
      return
    }
    if (!response.ok || (await response.json()).status !== true) throw new Error()
    clearCachedConfig()
    draft.value = ''
    if (!await loadState()) return
    if (stored.value === clear) {
      message.value = 'The host reported a different key state. Check it before trying again.'
      return
    }
    message.value = clear ? 'Artwork key removed.' : 'Artwork key verified and saved.'
    emit('saved', stored.value)
  } catch {
    if (!lifetime.signal.aborted) {
      message.value = submitted ? 'The save could not be confirmed. Check the current key status before retrying.' : 'SteamGridDB could not be reached. Try again when the host is online.'
      if (submitted) { draft.value = ''; clearCachedConfig(); await loadState() }
    }
  } finally { busy.value = false; removing.value = false }
}
</script>
