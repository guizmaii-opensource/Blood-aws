<script setup lang="ts">
// Narrows the operations of a client's page to those that match what is typed. The
// operations are plain sections of the page, so the page reads the same without scripts.
import { onMounted, ref, watch } from 'vue'

const query = ref('')
const shown = ref(0)
const total = ref(0)
let sections: HTMLElement[] = []

function apply() {
  const words = query.value.toLowerCase().split(/\s+/).filter(Boolean)
  let count = 0
  for (const section of sections) {
    const text = section.dataset.op || ''
    const match = words.every((word) => text.includes(word))
    section.hidden = !match
    if (match) count++
  }
  shown.value = count
}

onMounted(() => {
  sections = Array.from(document.querySelectorAll<HTMLElement>('section.op'))
  total.value = sections.length
  apply()
})

watch(query, apply)
</script>

<template>
  <div class="op-filter">
    <label class="visually-hidden" for="op-filter">Filter the operations</label>
    <input id="op-filter" v-model="query" type="search" placeholder="Filter: a name, a type, GET, /{Bucket}…" autocomplete="off" spellcheck="false" />
    <span class="count" aria-live="polite">{{ shown }} of {{ total }}</span>
  </div>
</template>

<style scoped>
.op-filter {
  position: sticky;
  top: calc(var(--vp-nav-height) + var(--vp-layout-top-height, 0px) + 8px);
  z-index: 5;
  display: flex;
  align-items: center;
  gap: 12px;
  margin: 16px 0;
  padding: 8px 12px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 12px;
  background: var(--vp-c-bg-elv);
  box-shadow: var(--vp-shadow-2);
}

input {
  flex: 1;
  min-width: 0;
  padding: 6px 4px;
  color: var(--vp-c-text-1);
  font-size: 0.95rem;
}

input::placeholder {
  color: var(--vp-c-text-3);
}

.count {
  color: var(--vp-c-text-2);
  font-size: 0.8rem;
  font-variant-numeric: tabular-nums;
  white-space: nowrap;
}

.visually-hidden {
  position: absolute;
  width: 1px;
  height: 1px;
  overflow: hidden;
  clip: rect(0 0 0 0);
  white-space: nowrap;
}

/* While it sticks, nothing of the page shows in the gap above it. */
.op-filter::before {
  content: '';
  position: absolute;
  right: -1px;
  bottom: 100%;
  left: -1px;
  height: 10px;
  background: var(--vp-c-bg);
}

/* Under what sticks above it: the bar that names the page between 960 and 1280 px, and
   that bar alone on a phone, where the navigation scrolls away. An operation the page jumps
   to then lands below the filter, not under it. */
@media (max-width: 1279px) {
  .op-filter {
    top: calc(var(--vp-nav-height) + 48px + 8px);
  }
}

@media (max-width: 959px) {
  .op-filter {
    top: calc(48px + 8px);
  }
}
</style>
