<script setup lang="ts">
// The generated clients that are checked in, read from aws/*/service.blood.
import { withBase } from 'vitepress'
import { data as facts } from '../data/facts.data'

const number = new Intl.NumberFormat('en-US')
</script>

<template>
  <div class="clients">
    <a v-for="client in facts.clients" :key="client.dir" class="client" :href="withBase(`/services/${client.dir}`)">
      <span class="title">{{ client.title }}</span>
      <code>{{ client.package }}</code>
      <span class="meta">{{ client.protocol }} · {{ number.format(client.operations) }} operations</span>
    </a>
  </div>
</template>

<style scoped>
.clients {
  display: grid;
  grid-template-columns: repeat(auto-fill, minmax(220px, 1fr));
  gap: 14px;
  margin: 20px 0;
}

.client {
  display: flex;
  flex-direction: column;
  gap: 6px;
  padding: 16px 18px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 12px;
  background: var(--vp-c-bg-soft);
  color: inherit;
  text-decoration: none;
  transition: border-color 0.2s, transform 0.2s;
}

.client:hover {
  border-color: var(--vp-c-brand-1);
  transform: translateY(-1px);
}

.title {
  color: var(--vp-c-text-1);
  font-weight: 600;
  line-height: 1.35;
}

code {
  align-self: flex-start;
  color: var(--vp-c-brand-1);
  font-size: 0.85rem;
}

.meta {
  color: var(--vp-c-text-2);
  font-size: 0.82rem;
}
</style>
