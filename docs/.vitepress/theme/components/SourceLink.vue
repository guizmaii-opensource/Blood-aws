<script setup lang="ts">
// A link to a file or directory of the repository, as it is on its default branch.
import { computed } from 'vue'
import { data as facts } from '../data/facts.data'

const props = defineProps<{ path: string; text?: string }>()
const href = computed(() => {
  const kind = /\.[a-z0-9]+$/i.test(props.path) || props.path === 'LICENSE' || props.path === 'NOTICE' ? 'blob' : 'tree'
  return `${facts.repository}/${kind}/HEAD/${props.path}`
})
</script>

<template>
  <a :href="href" target="_blank" rel="noreferrer"><code v-if="!text">{{ path }}</code><template v-else>{{ text }}</template></a>
</template>
