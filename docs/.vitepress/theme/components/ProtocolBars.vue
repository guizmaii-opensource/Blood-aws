<script setup lang="ts">
// Coverage by protocol as a list of meters: for each wire protocol in AWS's models, how
// many of its operations the generator writes. Every figure is printed beside its bar.
import { computed } from 'vue'
import { withBase } from 'vitepress'
import { data as facts } from '../data/facts.data'
import { share } from '../share'

const number = new Intl.NumberFormat('en-US')
const n = (value: number) => number.format(value)
const totals = facts.coverage.totals

// The width of a bar. The figure beside it is `share`, which never rounds up to all.
const percent = (part: number, whole: number) => (whole === 0 ? 0 : (part / whole) * 100)

const rows = computed(() => [
  {
    name: 'All protocols',
    all: true,
    href: withBase('/services/'),
    services: totals.services,
    generatedServices: totals.generated_services,
    operations: totals.operations,
    generated: totals.generated_operations,
    value: percent(totals.generated_operations, totals.operations),
  },
  ...facts.coverage.protocols.map((p: any) => ({
    name: p.name,
    all: false,
    href: withBase(`/services/?protocol=${encodeURIComponent(p.name)}`),
    services: p.services,
    generatedServices: p.generated_services,
    operations: p.operations,
    generated: p.generated_operations,
    value: percent(p.generated_operations, p.operations),
  })),
])
</script>

<template>
  <ul class="meters" aria-label="Generated operations by protocol">
    <li v-for="row in rows" :key="row.name" :class="{ all: row.all, none: row.generated === 0 }">
      <a :href="row.href" :title="`${row.name}: ${n(row.generated)} of ${n(row.operations)} operations generated, in ${n(row.generatedServices)} of ${n(row.services)} ${row.services === 1 ? 'service' : 'services'}`">
        <span class="name">{{ row.name }}</span>
        <span
          class="track"
          role="meter"
          :aria-label="`${row.name}: generated operations`"
          aria-valuemin="0"
          :aria-valuemax="row.operations"
          :aria-valuenow="row.generated"
          :aria-valuetext="`${n(row.generated)} of ${n(row.operations)} operations`"
        >
          <span class="fill" :style="{ width: `${row.value}%` }"></span>
        </span>
        <b class="figure">{{ row.generated === 0 ? 'not yet' : share(row.generated, row.operations) }}</b>
        <span class="detail">
          {{ n(row.generated) }} of {{ n(row.operations) }} operations · {{ n(row.generatedServices) }} of {{ n(row.services) }} {{ row.services === 1 ? 'service' : 'services' }}
        </span>
      </a>
    </li>
  </ul>
</template>

<style scoped>
.meters {
  container-type: inline-size;
  margin: 0;
  padding: 0;
  list-style: none;
}

.meters li {
  margin: 0;
}

.meters li + li {
  margin-top: 2px;
}

a {
  display: grid;
  grid-template-columns: 8.5rem minmax(120px, 1fr) 4.2rem max-content;
  grid-template-areas: 'name track figure detail';
  align-items: center;
  gap: 6px 16px;
  padding: 9px 12px;
  border-radius: 10px;
  color: var(--vp-c-text-1);
  text-decoration: none;
  transition: background-color 0.15s;
}

a:hover,
a:focus-visible {
  background: var(--vp-c-default-soft);
}

.name {
  grid-area: name;
  font-family: var(--vp-font-family-mono);
  font-size: 0.9rem;
  font-weight: 600;
}

.all .name {
  font-family: inherit;
}

.track {
  display: block;
  grid-area: track;
  height: 10px;
  overflow: hidden;
  border-radius: 999px;
  background: var(--ba-meter-track);
}

.fill {
  display: block;
  height: 100%;
  min-width: 0;
  border-radius: 999px;
  background: var(--ba-meter);
}

.figure {
  grid-area: figure;
  font-size: 0.95rem;
  font-variant-numeric: tabular-nums;
}

.none .figure {
  color: var(--vp-c-text-2);
  font-weight: 500;
}

.detail {
  grid-area: detail;
  min-width: 19.5rem;
  color: var(--vp-c-text-2);
  font-size: 0.8rem;
  font-variant-numeric: tabular-nums;
  line-height: 1.4;
}

.all {
  margin-bottom: 8px;
  padding-bottom: 8px;
  border-bottom: 1px solid var(--vp-c-divider);
}

/* In a column of text there is no room for four columns: the figures go under the bar. */
@container (max-width: 760px) {
  a {
    grid-template-columns: 1fr auto;
    grid-template-areas:
      'name figure'
      'track track'
      'detail detail';
  }

  .detail {
    min-width: 0;
  }
}
</style>
