<template>
  <Teleport to="body">
    <!-- Same overlay as the console's other confirmations: it scrolls, and centres only while it fits. -->
    <div v-if="open" class="fixed inset-0 z-[80] flex items-start justify-center overflow-y-auto overscroll-contain bg-void/80 px-4 py-6 backdrop-blur-sm"
      @click.self="keep">
      <section ref="dialogEl" role="dialog" aria-modal="true" :aria-labelledby="titleId" :aria-describedby="descriptionId" tabindex="-1"
        class="my-auto w-full max-w-lg rounded-2xl border border-storm/30 bg-deep p-5 text-silver shadow-2xl" data-unsaved-dialog @keydown="handleKeydown">
        <h2 :id="titleId" class="text-xl font-semibold text-silver">{{ title }}</h2>
        <p :id="descriptionId" class="mt-3 text-sm leading-relaxed text-storm">{{ message }}</p>
        <ul v-if="changes.length" class="mt-4 space-y-1 rounded-xl border border-storm/20 bg-void/35 p-3 text-sm text-silver" data-unsaved-list>
          <li v-for="change in changes.slice(0, 6)" :key="change">{{ change }}</li>
          <li v-if="changes.length > 6" class="text-storm">{{ moreLabel }}</li>
        </ul>
        <p v-if="error" class="mt-4 rounded-lg border-l-4 border-danger bg-danger/10 px-3 py-2 text-sm text-danger-bright" role="alert" data-unsaved-error>{{ error }}</p>
        <p v-if="saving" class="mt-4 text-sm text-storm" aria-live="polite">{{ savingLabel }}</p>
        <div class="mt-5 flex flex-col-reverse gap-2 sm:flex-row sm:justify-end">
          <button type="button" data-unsaved-keep :disabled="saving" class="focus-ring unsaved-choice" @click="keep">{{ keepLabel }}</button>
          <button type="button" data-unsaved-discard :disabled="saving" class="focus-ring unsaved-choice unsaved-choice-discard" @click="$emit('discard')">{{ discardLabel }}</button>
          <button type="button" data-unsaved-save :disabled="saving" class="focus-ring unsaved-choice unsaved-choice-save" @click="$emit('save')">{{ saving ? savingLabel : saveLabel }}</button>
        </div>
      </section>
    </div>
  </Teleport>
</template>

<script setup>
import { nextTick, ref, useId, watch } from 'vue'

const props = defineProps({
  open: { type: Boolean, default: false },
  title: { type: String, required: true },
  message: { type: String, required: true },
  changes: { type: Array, default: () => [] },
  moreLabel: { type: String, default: '' },
  keepLabel: { type: String, required: true },
  discardLabel: { type: String, required: true },
  saveLabel: { type: String, required: true },
  savingLabel: { type: String, required: true },
  saving: { type: Boolean, default: false },
  error: { type: String, default: '' },
})
const emit = defineEmits(['keep', 'discard', 'save'])
const dialogEl = ref(null)
const titleId = `unsaved-title-${useId()}`, descriptionId = `unsaved-desc-${useId()}`
let previousFocus = null

function keep() {
  if (!props.saving) emit('keep')
}
function handleKeydown(event) {
  if (event.key === 'Escape') {
    event.preventDefault()
    keep()
    return
  }
  if (event.key !== 'Tab') return
  const controls = Array.from(dialogEl.value?.querySelectorAll('button:not([disabled])') || [])
  if (!controls.length) {
    event.preventDefault()
    dialogEl.value?.focus()
    return
  }
  const first = controls[0], last = controls[controls.length - 1]
  if (event.shiftKey && document.activeElement === first) {
    event.preventDefault()
    last.focus()
  } else if (!event.shiftKey && document.activeElement === last) {
    event.preventDefault()
    first.focus()
  }
}
// Keep Editing takes focus when the dialog opens, so Enter never discards or saves by accident.
// Closing returns focus to where the player was, when that control is still on the page.
watch(() => props.open, async open => {
  if (open) {
    previousFocus = document.activeElement
    await nextTick()
    dialogEl.value?.querySelector('[data-unsaved-keep]')?.focus()
  } else {
    const target = previousFocus
    previousFocus = null
    await nextTick()
    if (target instanceof HTMLElement && target.isConnected) target.focus()
  }
}, { immediate: true })
// A failed save leaves the dialog open with its reason; focus stays inside it.
watch(() => props.saving, async saving => {
  if (saving || !props.open) return
  await nextTick()
  if (!dialogEl.value?.contains(document.activeElement)) dialogEl.value?.querySelector('[data-unsaved-save]')?.focus()
})
</script>

<style scoped>
.unsaved-choice{min-height:2.75rem;border-radius:.5rem;border:1px solid var(--edge-raised);padding:.5rem 1rem;font-size:.875rem;font-weight:500;color:var(--color-silver)}
.unsaved-choice:hover:not(:disabled){border-color:var(--edge-raised-hover)}
.unsaved-choice:disabled{opacity:.6;cursor:not-allowed}
.unsaved-choice-discard{color:var(--color-danger-bright)}
.unsaved-choice-save{background:var(--color-ice);border-color:var(--color-ice);color:var(--color-void);font-weight:600}
@media (forced-colors: active){
  .unsaved-choice{border-color:ButtonText}
  .unsaved-choice-save{border-width:2px}
}
</style>
