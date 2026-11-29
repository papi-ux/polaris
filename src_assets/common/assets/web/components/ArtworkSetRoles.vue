<template>
  <div class="art-set-grid" aria-label="Artwork to Review">
    <section v-for="row in rows" :key="row.role" class="art-set-role" :data-art-set-role="row.role">
      <h3 class="font-semibold">{{ titles[row.role] }}</h3>
      <template v-if="row.kept">
        <img v-if="currentImages[row.role]" :src="currentImages[row.role]" :alt="'Current ' + titles[row.role]">
        <p>Keep Current Image</p>
      </template>
      <template v-else>
        <img v-if="row.review" :src="row.review.src" :alt="edition.title + ' · ' + titles[row.role]">
        <p v-if="row.review" class="text-sm">{{ row.review.credit }}</p>
        <label v-if="row.choices.length > 1">Choose an Image
          <select class="app-editor-input" data-art-set-swap :value="row.want" :disabled="disabled || row.busy"
                  @change="emit('swap',row,$event.target.value)">
            <option v-for="(choice,i) in row.choices" :key="choice.token" :value="choice.token">{{ i + 1 }} · {{ choice.credit }}</option>
          </select>
        </label>
        <label v-if="row.review">
          <input :checked="row.include" @change="emit('include',row,$event.target.checked)" type="checkbox" :disabled="disabled || row.busy">
          Apply {{ titles[row.role] }}
        </label>
        <p v-if="row.note" class="text-sm text-support">{{ row.note }}</p>
      </template>
    </section>
  </div>
</template>

<script setup>
import { roleTitles as titles } from '../artwork-set.js'
defineProps({
  rows:{type:Array,required:true}, edition:{type:Object,required:true},
  currentImages:{type:Object,default:()=>({})}, disabled:Boolean,
})
const emit=defineEmits(['swap','include'])
</script>

<style scoped>
.art-set-grid { display:grid; gap:1rem; grid-template-columns:repeat(auto-fit,minmax(min(100%,12rem),1fr)) }
.art-set-role { border-top:1px solid var(--color-border,currentColor); display:flex; flex-direction:column; gap:.5rem; padding-top:.65rem; min-width:0; overflow-wrap:anywhere }
.art-set-role img { display:block; width:100%; height:7rem; object-fit:contain; object-position:left center }
.art-set-role label { display:grid; gap:.3rem; min-width:0 }
.art-set-role label:has(input[type=checkbox]) { display:flex; align-items:center; gap:.5rem }
.art-set-role select { width:100%; min-width:0 }
</style>
