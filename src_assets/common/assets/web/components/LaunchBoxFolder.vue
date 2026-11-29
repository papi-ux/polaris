<template>
  <div class="launchbox-folder">
    <button ref="browseButton" type="button" class="mc-inline-link focus-ring" data-launchbox-browse :aria-expanded="browsing"
            :disabled="disabled || busy" @click="browsing ? closeBrowser() : browse()">Browse Host Folders</button>
    <section v-if="browsing" aria-label="Host Folder Browser" @keydown.esc.prevent.stop="closeBrowser">
      <h3 ref="folderHeading" tabindex="-1">{{ page?.path || 'Host Locations' }}</h3>
      <button v-if="page?.root" type="button" class="mc-inline-link focus-ring" data-launchbox-up :disabled="busy || disabled"
              @click="page.segments.length ? browse(page.root,page.segments.slice(0,-1)) : browse()">Up a Folder</button>
      <ul>
        <li v-for="root in (page?.root ? [] : page?.roots)" :key="root.id">
          <button type="button" class="mc-inline-link focus-ring" :data-launchbox-root="root.id" :disabled="busy || disabled" @click="browse(root.id)">{{ root.label }}</button>
        </li>
        <li v-for="dir in page?.directories" :key="dir">
          <button type="button" class="mc-inline-link focus-ring" :data-launchbox-directory="dir" :disabled="busy || disabled" @click="browse(page.root,[...page.segments,dir])">{{ dir }}</button>
        </li>
      </ul>
      <p v-if="page?.partial">This folder has more entries. Enter a more specific path or select the current folder.</p>
      <p v-else-if="page && !(page.root ? page.directories : page.roots).length">{{ page.root ? 'No readable subfolders here.' : 'No readable host locations. Enter a mounted path below.' }}</p>
      <button v-if="page?.path" type="button" class="mc-inline-link focus-ring" data-launchbox-use-folder :disabled="disabled || busy" @click="selectFolder">Use This Folder</button>
    </section>
    <label>LaunchBox Folder on This Host
      <input v-model="folder" class="app-editor-input" data-launchbox-folder placeholder="/mnt/Games/LaunchBox"
             :disabled="disabled || busy" @input="clear" @keydown.enter.prevent="openFolder">
    </label>
    <p class="text-support">Enter the folder that contains Data and Images. For a Windows drive, enter its mounted path on this host.</p>
    <button ref="openButton" type="button" class="mc-inline-link focus-ring" data-launchbox-open :disabled="disabled || busy || !folder.trim()" @click="openFolder">Read Platform List</button>
    <label v-if="platforms.length">LaunchBox Platform
      <select v-model="platform" class="app-editor-input" data-launchbox-platform :disabled="disabled || busy" @change="loadPlatform">
        <option value="">Choose a Platform</option>
        <option v-for="file in platforms" :key="file" :value="file">{{ file.slice(0, -4) }}</option>
      </select>
    </label>
    <p v-if="message" role="status" data-launchbox-status>{{ message }}</p>
    <p v-if="error" role="alert">{{ error }}</p>
  </div>
</template>
<script setup>
import { nextTick, onUnmounted, ref, watch } from 'vue'
import { catalogRequest } from '../library-catalog.js'

const props = defineProps({initialFolder:{type:String,default:''},digest:{type:String,required:true}, revision:{type:[Number,String],required:true}, disabled:Boolean})
const emit = defineEmits(['library'])
const folder = ref(props.initialFolder), platform = ref(''), platforms = ref([]), busy = ref(false), message = ref(''), error = ref('')
const browsing = ref(false), page = ref(null), folderHeading = ref(null), openButton = ref(null), browseButton = ref(null)
let token = '', generation = 0
function closeBrowser() {
  browsing.value = false; page.value = null
  nextTick(() => browseButton.value?.focus())
}
function browse(root,segments = []) {
  browsing.value = true; page.value = null
  return read('browse',root ? {root,segments} : {}, data => {
    page.value = data; message.value = ''; nextTick(() => folderHeading.value?.focus())
  })
}
function selectFolder() {
  const path = page.value.path
  clear(); folder.value = path
  message.value = 'Folder selected. Read Platform List when you are ready.'
  nextTick(() => openButton.value?.focus())
}
function clear() {
  browsing.value = false; page.value = null
  generation++; token = ''; platform.value = ''; platforms.value = []
  busy.value = false; error.value = ''; message.value = ''; emit('library','')
}
watch(() => [props.digest, props.revision], clear)
onUnmounted(() => { generation++ })
async function read(action, args, accept) {
  const turn = ++generation
  busy.value = true; error.value = ''; message.value = 'Reading your LaunchBox folder…'
  try {
    const result = await catalogRequest({action:'art-import-launchbox-' + action, provider:'launchbox-library',
      package_digest:props.digest, revision:props.revision, ...args})
    if (turn === generation) accept(result)
  } catch (e) {
    if (turn === generation) {error.value = e.message; message.value = ''}
  } finally { if (turn === generation) busy.value = false }
}
function openFolder() {
  if (props.disabled || busy.value || !folder.value.trim()) return
  clear()
  return read('folder', {folder:folder.value.trim()}, data => {
    token = data.folder_token; platforms.value = data.platforms
    message.value = data.platforms.length ? 'Choose the platform to read its games and local picture names.' : 'No platform XML files were found in Data/Platforms.'
  })
}
function loadPlatform() {
  emit('library',''); message.value = ''
  if (!platform.value) return
  return read('platform', {folder_token:token, platform:platform.value}, data => {
    message.value = data.count ? data.count + ' LaunchBox games available.' : 'No titled games were found in this platform file.'
    if (data.media_limited) message.value += ' Pictures could not be listed. Game details are available.'
    if (data.count) emit('library', data.library, {folder:folder.value, platform:platform.value.slice(0, -4)})
  })
}
</script>
<style scoped>
.launchbox-folder {display:grid;gap:.55rem;min-width:0}
.launchbox-folder label {display:grid;gap:.3rem;max-width:42rem}
.launchbox-folder button {justify-self:start;min-height:2.75rem;overflow-wrap:anywhere}
.launchbox-folder section {display:grid;gap:.35rem;overflow-wrap:anywhere}
.launchbox-folder ul {list-style:none;padding:0;margin:0}
</style>
