<template>
  <section class="space-y-2" aria-label="Steam Account Artwork">
    <Button type="button" variant="outline" size="sm" data-steam-art-open :aria-expanded="open"
      :disabled="busy || disabled" @click="toggle">Steam Account Artwork</Button>
    <div v-if="open" class="space-y-3">
      <p class="text-sm text-support">Choose one account for custom posters, heroes and logos. Publisher images fill the other available roles. Your own Polaris artwork and removals take priority.</p>
      <p role="status" class="break-words text-sm text-silver" data-steam-art-current>
        {{ selected ? installationName(selected.installation) + ' · Account ' + selected.number : 'Account artwork is off.' }}
      </p>
      <label class="block text-sm">Steam Installation
        <select v-model="installation" data-steam-art-install class="mt-1 block max-w-full" :disabled="busy" @change="clearList">
          <option value="native">Native Steam</option><option value="flatpak">Flatpak Steam</option>
        </select>
      </label>
      <Button type="button" variant="outline" size="sm" data-steam-art-accounts :disabled="busy || disabled"
        @click="listAccounts">Show Account Folders</Button>
      <div v-if="accounts.length" class="space-y-2">
        <label class="block text-sm">Account Folder
          <select v-model="number" data-steam-art-account class="mt-1 block max-w-full" :disabled="busy">
            <option value="">Choose an account</option>
            <option v-for="row in accounts" :key="row.number" :value="row.number">Account {{ row.number }}</option>
          </select>
        </label>
        <Button type="button" variant="outline" size="sm" data-steam-art-allow
          :disabled="!number || busy || disabled" @click="allow">Use This Account’s Artwork</Button>
      </div>
      <div v-if="selected" class="space-y-2">
        <Button type="button" variant="ghost" size="sm" data-steam-art-remove :disabled="busy || disabled" @click="remove">Remove Account Access</Button>
        <Button type="button" variant="outline" size="sm" data-steam-art-saved :disabled="busy || disabled" @click="listGames">Review Saved Steam Games</Button>
        <p v-if="games.length" class="text-sm text-support">Choose a game to refresh its local artwork. If two custom files disagree, Polaris keeps the saved image or uses the publisher image.</p>
        <ul v-if="games.length" class="space-y-1">
          <li v-for="game in games" :key="game.uuid" class="flex flex-wrap items-center gap-2">
            <span class="min-w-0 break-words text-sm">{{ game.name }} · {{ game.appid }}</span>
            <Button type="button" variant="outline" size="sm" :data-steam-art-refresh="game.uuid" :disabled="busy || disabled"
              :aria-label="'Refresh artwork for '+game.name+' · '+game.appid" @click="refreshGame(game)">Refresh Artwork</Button>
          </li>
        </ul>
      </div>
      <p v-if="message" role="status" class="text-sm text-support">{{ message }}</p>
      <p v-if="error" role="alert" class="text-sm text-warning-bright">{{ error }}</p>
    </div>
  </section>
</template>

<script setup>
import { ref, watch } from 'vue'
import Button from './Button.vue'
import { catalogRequest, notifyPluginChange } from '../library-catalog.js'

const props = defineProps({ revision: { type: Number, required: true }, disabled: Boolean, refreshCatalog: { type: Function, required: true } })
const emit = defineEmits(['working'])
const open = ref(false), busy = ref(false), installation = ref('native'), number = ref('')
const selected = ref(null), accounts = ref([]), games = ref([]), message = ref(''), error = ref('')
let revision = -1
function installationName(value) { return value === 'flatpak' ? 'Flatpak Steam' : 'Native Steam' }
function clearList() { accounts.value = []; number.value = ''; games.value = []; message.value = ''; error.value = '' }
async function request(body, receive, mutation = false) {
  if (busy.value || props.disabled) return
  busy.value = true
  message.value = ''; error.value = ''
  if (mutation) emit('working', true)
  try {
    const data = await catalogRequest({id:'steam', ...body})
    revision = data.revision
    receive(data)
    if (mutation && props.revision !== revision) await props.refreshCatalog()
  } catch (e) { clearList(); error.value = e.message }
  finally { busy.value = false; if (mutation) emit('working', false) }
}
function status() {
  return request({action:'steam-art-status'}, data => {
    selected.value = data.selected
    if (selected.value) installation.value = selected.value.installation
  })
}
function toggle() {
  open.value = !open.value
  clearList()
  if (open.value) status()
}
watch(() => props.revision, value => {
  if (open.value && !busy.value && value !== revision) { clearList(); status() }
})
function listAccounts() {
  clearList()
  return request({action:'steam-art-accounts',installation:installation.value}, data => {
    accounts.value = data.accounts; selected.value = data.selected
    if (!accounts.value.length) message.value = data.available ? 'No numeric account folders were found.' : 'This Steam installation is unavailable.'
  })
}
function allow() {
  const row = accounts.value.find(item => item.number === number.value)
  if (!row) return
  return request({action:'approve-steam-art-account',installation:installation.value,number:row.number,choice:row.choice,revision}, data => {
    clearList(); selected.value = data.selected; message.value = 'Future Steam imports can use this account’s artwork.'
  }, true)
}
function remove() {
  return request({action:'remove-steam-art-account',revision}, data => {
    clearList(); selected.value = data.selected; message.value = 'Account access removed. Saved artwork stays in your Library.'
  }, true)
}
function listGames() {
  return request({action:'steam-art-saved-games'}, data => {
    games.value = data.games
    if (!games.value.length) message.value = 'No saved Steam games from this installation.'
  })
}
function refreshGame(game) {
  return request({action:'refresh-steam-art-game',uuid:game.uuid,revision}, data => {
    message.value = data.roles.length ? game.name + ' · Updated ' + data.roles.join(', ') + '.' :
      'No new local artwork for ' + game.name + '. Your existing choices are unchanged.'
    if (data.roles.length) notifyPluginChange()
  })
}
</script>
