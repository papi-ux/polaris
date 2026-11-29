<template>
  <div class="space-y-3">
    <Button type="button" size="sm" variant="outline" class="min-h-11" data-rom-manage
      :aria-expanded="open" :disabled="disabled || busy" @click="toggle">Manage ROM Folders</Button>
    <section v-if="open" aria-label="ROM Folder Settings" class="space-y-3">
      <p class="text-sm text-support">Choose a folder on this Linux PC and the emulator that should open its games. Review Games lets you pick what goes into your Library.</p>
      <p v-if="error" role="alert" class="text-warning-bright">{{ error }}</p>
      <form v-if="settings" class="grid min-w-0 gap-3" @submit.prevent="add">
        <div class="flex flex-wrap gap-2">
          <Button ref="browseButton" type="button" size="sm" variant="outline" class="min-h-11 max-w-full whitespace-normal break-words" data-rom-browse
            :aria-expanded="picker" :disabled="busy || disabled" @click="openPicker">Browse {{ settings.host_name || 'This PC' }}</Button>
          <Button type="button" size="sm" variant="outline" class="min-h-11" data-rom-enter :disabled="busy || disabled" @click="closePicker">Enter Path</Button>
        </div>
        <section v-if="picker" class="min-w-0 space-y-2 rounded-lg border border-storm/40 p-3" aria-label="Host Folder Browser" :aria-busy="busy" @keydown.esc.stop.prevent="closePicker">
          <h3 ref="folderHeading" class="w-fit max-w-full break-words text-sm font-semibold text-silver focus:outline-none focus-visible:underline focus-visible:decoration-ice focus-visible:underline-offset-4" tabindex="-1">{{ page?.segments?.at(-1) || currentRoot?.label || 'Host Locations' }}</h3>
          <p class="text-sm text-support">Choose a folder on {{ settings.host_name || 'this PC' }}. Only readable folders appear.</p>
          <ol v-if="page?.root" class="flex min-w-0 flex-wrap items-center gap-x-1 text-sm" aria-label="Folder Breadcrumbs">
            <li><Button type="button" variant="ghost" size="sm" class="min-h-11" :disabled="busy || disabled" @click="loadFolder()">Locations</Button></li>
            <li v-for="(part, index) in [currentRoot?.label, ...page.segments]" :key="index" class="min-w-0">
              <span aria-hidden="true"> / </span>
              <span v-if="index === page.segments.length" aria-current="location" class="break-all text-silver">{{ part }}</span>
              <Button v-else type="button" variant="ghost" size="sm" class="min-h-11 max-w-full whitespace-normal break-all" :disabled="busy || disabled"
                @click="loadFolder(page.root, page.segments.slice(0, index))">{{ part }}</Button>
            </li>
          </ol>
          <ul v-if="page" class="grid min-w-0 gap-1">
            <li v-for="root in (page.root ? [] : page.roots)" :key="root.id">
              <Button type="button" variant="outline" class="min-h-11 h-auto max-w-full whitespace-normal break-all text-left" :data-rom-root="root.id"
                :disabled="busy || disabled" @click="loadFolder(root.id)">{{ root.label }}</Button>
            </li>
            <li v-for="directory in page.directories" :key="directory">
              <Button type="button" variant="outline" class="min-h-11 h-auto max-w-full whitespace-normal break-all text-left" :data-rom-directory="directory"
                :disabled="busy || disabled" @click="loadFolder(page.root, [...page.segments, directory])">{{ directory }}</Button>
            </li>
          </ul>
          <p v-if="page?.partial" role="status" class="text-sm text-support">This folder has more entries. You can select it now or enter a more specific path.</p>
          <p v-else-if="page && !(page.root ? page.directories : page.roots).length" role="status" class="text-sm text-support">
            {{ page.root ? 'No readable subfolders here.' : 'No readable host locations are available. You can enter a folder path.' }}
          </p>
          <div class="flex flex-wrap gap-2">
            <Button v-if="!page && !busy" data-rom-locations type="button" variant="outline" size="sm" class="min-h-11"
              :disabled="disabled" @click="loadFolder()">Back to Locations</Button>
            <Button v-if="page?.root" data-rom-up type="button" variant="outline" class="min-h-11" size="sm" :disabled="busy || disabled"
              @click="page.segments.length ? loadFolder(page.root, page.segments.slice(0, -1)) : loadFolder()">Up One Level</Button>
            <Button v-if="page?.selectable" data-rom-select type="button" size="sm" class="min-h-11" :disabled="busy || disabled" @click="selectFolder">Use This Folder</Button>
            <Button type="button" size="sm" variant="ghost" class="min-h-11" :disabled="busy" @click="closePicker">Cancel</Button>
          </div>
        </section>
        <label class="grid min-w-0 gap-1 text-sm text-silver">Host Folder
          <input ref="pathInput" v-model="path" data-rom-path required autocomplete="off" spellcheck="false" class="app-editor-input min-h-11 min-w-0 w-full" placeholder="~/Games/SNES">
        </label>
        <label class="grid min-w-0 gap-1 text-sm text-silver">System and Emulator
          <select v-model="selected" data-rom-preset required class="app-editor-input min-h-11 min-w-0 w-full">
            <option value="" disabled>Choose an Installed Preset</option>
            <option v-for="option in available" :key="key(option)" :value="key(option)">{{ option.label }} · {{ installation(option.installation) }}</option>
          </select>
        </label>
        <p v-if="!available.length" class="text-sm text-support">No supported emulator preset is installed. For SNES or Genesis, install RetroArch and its Snes9x or Genesis Plus GX core, then refresh the presets.</p>
        <p v-else class="text-sm text-support">Only installed presets appear. For SNES, RetroArch needs Snes9x. For Genesis, it needs Genesis Plus GX.</p>
        <div class="flex flex-wrap gap-2">
          <Button type="submit" size="sm" class="min-h-11" data-rom-add :disabled="busy || disabled || !path.trim() || !selected">Add Folder</Button>
          <Button type="button" size="sm" variant="outline" class="min-h-11" :disabled="busy || disabled" @click="refresh">Refresh Presets</Button>
        </div>
      </form>
      <ul v-if="settings?.folders?.length" class="space-y-2">
        <li v-for="(folder, index) in settings.folders" :key="folder.id" class="flex flex-wrap items-center justify-between gap-2">
          <span class="min-w-0 break-words text-sm text-silver">Folder {{ index + 1 }} · {{ folder.path }} · {{ label(folder) }} · {{ installation(folder.installation) }}</span>
          <Button type="button" size="sm" variant="outline" class="min-h-11" :data-rom-remove="folder.id" :disabled="busy || disabled"
            :aria-label="'Remove Folder ' + folder.path + ' (' + label(folder) + ', ' + installation(folder.installation) + ')'" @click="remove(folder)">Remove Folder</Button>
        </li>
      </ul>
      <p v-if="notice" role="status" class="text-sm text-silver">{{ notice }}</p>
    </section>
  </div>
</template>

<script setup>
import { computed, nextTick, onMounted, ref } from 'vue'
import Button from './Button.vue'
import { catalogRequest } from '../library-catalog.js'

// startOpen: the Library's Sources view asked to add a folder, so the settings open with Browse focused.
const props = defineProps({ disabled: Boolean, startOpen: Boolean })
const emit = defineEmits(['changed'])
const open = ref(false), busy = ref(false), settings = ref(null), path = ref(''), selected = ref('')
const error = ref(''), notice = ref('')
const picker = ref(false), page = ref(null), pathInput = ref(null), folderHeading = ref(null), browseButton = ref(null)
const currentRoot = computed(() => page.value?.roots.find(root => root.id === page.value.root))
async function loadFolder(root, segments = []) {
  if (busy.value || props.disabled) return
  busy.value = true
  error.value = ''
  // Clear the previous selection while the host resolves the requested location.
  page.value = null
  try {
    page.value = await catalogRequest({ action: 'browse-rom-folders', id: 'rom-folders', ...(root ? { root, segments } : {}) })
  } catch (e) {
    error.value = e.message
  } finally {
    busy.value = false
    await nextTick()
    folderHeading.value?.focus()
  }
}
async function openPicker() {
  notice.value = ''
  picker.value = true
  await loadFolder()
}
function closePicker() {
  picker.value = false
  page.value = null
  nextTick(() => pathInput.value?.focus())
}
function selectFolder() {
  if (!page.value?.selectable || props.disabled || busy.value) return
  path.value = page.value.path
  notice.value = 'Folder selected. Choose Add Folder to connect it.'
  closePicker()
}
const available = computed(() => (settings.value?.presets || []).filter(p => p.available))
const installation = value => value === 'flatpak' ? 'Flatpak' : 'Native'
const key = preset => preset.id + ':' + preset.installation
const label = folder => settings.value.presets.find(p => p.id === folder.preset)?.label || folder.preset

async function request(action, fields = {}) {
  if (busy.value) return false
  busy.value = true
  error.value = ''
  notice.value = ''
  try {
    settings.value = await catalogRequest({ id: 'rom-folders', action, ...fields })
    if (!available.value.some(p => key(p) === selected.value)) selected.value = ''
    return true
  } catch (e) {
    error.value = e.message
    return false
  } finally { busy.value = false }
}
const refresh = () => request('rom-folders')
async function toggle() {
  open.value = !open.value
  if (open.value) await refresh()
  else { picker.value = false; page.value = null }
}
// Focus moves to Browse unless the player has already moved it into a control of their own.
onMounted(async () => {
  if (!props.startOpen) return
  await toggle()
  await nextTick()
  const active = document.activeElement
  if (!active || active === document.body || active.matches('[tabindex="-1"]')) browseButton.value?.$el?.focus()
})
async function add() {
  const option = available.value.find(p => key(p) === selected.value)
  if (!option || !path.value.trim()) return
  if (await request('add-rom-folder', { path: path.value, preset: option.id, installation: option.installation, revision: settings.value.revision })) {
    path.value = ''
    notice.value = 'Folder added. Choose Review Games to see its games.'
    emit('changed')
  }
}
async function remove(folder) {
  if (await request('remove-rom-folder', { folder: folder.id, revision: settings.value.revision })) {
    notice.value = 'Folder removed. Games already in your Library keep their saved launch settings.'
    emit('changed')
  }
}
</script>
