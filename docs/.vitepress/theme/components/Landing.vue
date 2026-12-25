<script setup lang="ts">
// The landing page. Its numbers come from the facts data, its code from files the Blood
// compiler checks: index.md passes the highlighted snippets in as slots.
import { computed } from 'vue'
import { withBase } from 'vitepress'
import { data as facts } from '../data/facts.data'
import { share } from '../share'
import ArchitectureDiagram from './ArchitectureDiagram.vue'
import ProtocolBars from './ProtocolBars.vue'

const number = new Intl.NumberFormat('en-US')
const n = (value: number) => number.format(value)
const totals = facts.coverage.totals
const spoken = computed(() => facts.coverage.protocols.filter((p: any) => p.generated_services > 0))
const missing = computed(() => facts.coverage.protocols.filter((p: any) => p.generated_services === 0))
// The services whose model names a protocol the runtime implements.
const speaking = computed(() => spoken.value.reduce((sum: number, p: any) => sum + p.services, 0))
// Whether the services without a client are exactly those of the protocols not spoken.
const onlyMissing = computed(() => missing.value.reduce((sum: number, p: any) => sum + p.services, 0) === totals.refused_services)
// The operations left out for want of the rest of streaming: the ones that send a stream of
// events, or receive one over HTTP/2.
const streams = facts.coverage.skips.filter((s: any) => s.kind.startsWith('event-stream')).reduce((sum: number, s: any) => sum + s.operations, 0)
const millions = (value: number) => `${(value / 1_000_000).toFixed(2)}M`

const stats = computed(() => [
  {
    value: n(totals.generated_services),
    of: `of ${n(totals.services)}`,
    label: 'AWS services with a generated client',
    href: withBase('/services/'),
  },
  {
    value: n(totals.generated_operations),
    of: share(totals.generated_operations, totals.operations),
    label: `of AWS's ${n(totals.operations)} operations`,
    href: withBase('/services/protocols'),
  },
  {
    value: millions(facts.coverage.totals.generated_lines),
    of: 'lines',
    label: 'of generated Blood, all of which type-check',
    href: withBase('/project/testing'),
  },
  {
    value: n(facts.tests.total),
    of: 'tests',
    label: 'and the examples against AWS Emulator in CI',
    href: withBase('/project/testing'),
  },
  {
    value: n(facts.native_functions),
    of: 'C functions',
    label: 'are the whole boundary to the AWS Common Runtime',
    href: withBase('/reference/shim'),
  },
])

const features = computed(() => [
  {
    icon: 'model',
    title: "Generated from AWS's own models",
    text: 'A generator written in Blood turns the Smithy model of a service into a package: its operations, its structures, and the endpoint rules that say where each call goes. The same model always gives the same bytes, so a model update is a diff you can read.',
    href: withBase('/guide/generating'),
    more: 'Generating a service',
  },
  {
    icon: 'derive',
    title: 'Derivers write the client',
    text: 'A generated package holds declarations only. At compile time, the aws.Client deriver writes the layer that encodes, sends and decodes every operation.',
    href: withBase('/reference/attributes'),
    more: 'Attributes and derivers',
  },
  {
    icon: 'layers',
    title: 'Services and layers',
    text: 'A function says what it needs and how it fails. Which transport, signer and retry policy stand behind a client is decided once, in main.',
    href: withBase('/guide/wiring'),
    more: 'Wiring a program',
  },
  {
    icon: 'chip',
    title: "AWS's C runtime underneath",
    text: 'HTTP, TLS, Signature Version 4 and the default credential chain are the AWS Common Runtime: the code under most official AWS SDKs.',
    href: withBase('/project/architecture'),
    more: 'Architecture',
  },
  {
    icon: 'retry',
    title: 'Aspects are layers',
    text: 'Call.Retry and Call.Logged wrap every call of every service at once. Your own wrapper is a dozen lines.',
    href: withBase('/guide/retries-logging'),
    more: 'Retries, logging, your own layer',
  },
  {
    icon: 'error',
    title: 'Errors are values',
    text: 'One aws.Error: kind, code, HTTP status, request id, and whether a retry may help. Match it by constants taken from the model.',
    href: withBase('/guide/errors'),
    more: 'Errors',
  },
  {
    icon: 'bucket',
    title: 'Amazon S3 included',
    text: 'restXml with its own XML reader and writer, buckets in the host name, multipart uploads, and the checksums S3 insists on.',
    href: withBase('/guide/s3'),
    more: 'Amazon S3',
  },
  {
    icon: 'stream',
    title: 'Streaming, both ways',
    text: `An object of any size is read piece by piece and written piece by piece, and a model's answer from Amazon Bedrock comes event by event. Whoever is slow slows the other side down instead of filling memory.`,
    href: withBase('/guide/streams'),
    more: 'Streams',
  },
  {
    icon: 'flask',
    title: 'Testable without AWS',
    text: 'Swap one layer: a fake aws.Call, a virtual clock, fixed randomness. No mocking library, no network.',
    href: withBase('/guide/testing'),
    more: 'Testing your code',
  },
  {
    icon: 'pen',
    title: 'Or declare a service by hand',
    text: 'Two operations and their shapes are forty lines, and the same deriver writes a working client. No generator involved.',
    href: withBase('/guide/handwritten-service'),
    more: 'A service by hand',
  },
])

const mapping = [
  { zio: 'AwsConfig', here: 'aws.Config, given to aws.Call.Live(config)' },
  { zio: 'zio-aws-netty, -http4s, -crt-http', here: 'aws.Transport, provided by aws.crt.Live(options)' },
  { zio: 'Sqs.live', here: 'aws.sqs.Sqs.Live' },
  { zio: 'Sqs.sendMessage(req): ZIO[Sqs, AwsError, …]', here: 'aws.sqs.Sqs.send_message(req) needs { aws.sqs.Sqs } fails { aws.Error }' },
  { zio: 'AwsCallAspect with @@@', here: 'wrapping layers: aws.Call.Retry(policy), aws.Call.Logged' },
  { zio: 'AwsError', here: 'aws.Error' },
]
</script>

<template>
  <div class="ba-home">
    <section class="hero">
      <div class="hero-glow" aria-hidden="true"></div>
      <div class="wrap hero-grid">
        <div class="hero-copy">
          <img class="mark" :src="withBase('/logo.svg')" alt="" width="64" height="64" />
          <p class="eyebrow">
            <span class="pulse" aria-hidden="true"></span>
            v{{ facts.library_version }} · Blood {{ facts.blood_version }} · Apache 2.0
          </p>
          <h1><span class="grad">AWS, native</span> in <span class="blood">Blood</span>.</h1>
          <p class="tagline">
            One client for each AWS service, generated from AWS's Smithy models and provided as a layer, on top of the AWS Common
            Runtime.
          </p>
          <div class="actions">
            <a class="btn primary" :href="withBase('/guide/getting-started')">Get started</a>
            <a class="btn" :href="withBase('/services/')">Browse {{ n(totals.services) }} services</a>
            <a class="btn ghost" :href="facts.repository" target="_blank" rel="noreferrer">GitHub</a>
          </div>
          <p class="hero-meta">
            {{ n(totals.generated_services) }} services · {{ n(totals.generated_operations) }} operations ·
            {{ spoken.map((p: any) => p.name).join(', ') }}
          </p>
        </div>
        <div class="hero-code">
          <div class="window">
            <div class="window-bar">
              <i></i><i></i><i></i>
              <span>examples/guide.blood</span>
            </div>
            <div class="window-body">
              <slot name="code" />
              <p class="window-note">and the wiring, once, in <code>main</code>:</p>
              <slot name="wiring" />
            </div>
          </div>
        </div>
      </div>
    </section>

    <section class="stats" aria-label="In numbers">
      <div class="wrap stat-grid">
        <a v-for="stat in stats" :key="stat.label" class="stat" :href="stat.href">
          <span class="stat-value">{{ stat.value }}<small>{{ stat.of }}</small></span>
          <span class="stat-label">{{ stat.label }}</span>
        </a>
      </div>
    </section>

    <section class="band">
      <div class="wrap">
        <p class="kicker">What it is</p>
        <h2>An SDK made of declarations.</h2>
        <p class="lead">
          Blood has services, layers and compile-time derivers. That is enough for an AWS SDK whose generated code holds no
          logic at all: a client is a declaration, and a deriver writes the rest at compile time.
        </p>
        <div class="features">
          <a v-for="feature in features" :key="feature.title" class="feature" :href="feature.href">
            <span class="icon" aria-hidden="true">
              <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.7" stroke-linecap="round" stroke-linejoin="round">
                <template v-if="feature.icon === 'model'">
                  <path d="M6 3h8l4 4v14H6z" />
                  <path d="M14 3v4h4" />
                  <path d="M10.500 11.500c-1.200 0-1.200 1.500-1.200 2s-.5 1-1 1c.5 0 1 .5 1 1s0 2 1.200 2" />
                  <path d="M13.500 11.500c1.200 0 1.200 1.500 1.200 2s.5 1 1 1c-.5 0-1 .5-1 1s0 2-1.200 2" />
                </template>
                <template v-else-if="feature.icon === 'derive'">
                  <path d="M12 3l1.800 4.700L18.500 9.500l-4.700 1.800L12 16l-1.800-4.700L5.500 9.500l4.700-1.800z" />
                  <path d="M18.500 15.500l.8 2.200 2.200.8-2.200.8-.8 2.200-.8-2.200-2.200-.8 2.200-.8z" />
                </template>
                <template v-else-if="feature.icon === 'layers'">
                  <path d="M12 3l9 5-9 5-9-5z" />
                  <path d="M3 12.500l9 5 9-5" />
                  <path d="M3 17l9 5 9-5" />
                </template>
                <template v-else-if="feature.icon === 'chip'">
                  <rect x="6.500" y="6.500" width="11" height="11" rx="2" />
                  <path d="M10 2.500v4M14 2.500v4M10 17.500v4M14 17.500v4M2.500 10h4M2.500 14h4M17.500 10h4M17.500 14h4" />
                </template>
                <template v-else-if="feature.icon === 'retry'">
                  <path d="M20 12a8 8 0 1 1-2.600-5.900" />
                  <path d="M20 4v4.500h-4.500" />
                </template>
                <template v-else-if="feature.icon === 'error'">
                  <path d="M12 3.500l9.500 16.500h-19z" />
                  <path d="M12 10v4.500" />
                  <path d="M12 17.200v.1" />
                </template>
                <template v-else-if="feature.icon === 'bucket'">
                  <ellipse cx="12" cy="6" rx="8" ry="2.800" />
                  <path d="M4 6l2 12.500c.3 1.500 3 2.500 6 2.500s5.700-1 6-2.500L20 6" />
                </template>
                <template v-else-if="feature.icon === 'stream'">
                  <path d="M3 7.500c3-3 6 3 9 0s6-3 9 0" />
                  <path d="M3 12.500c3-3 6 3 9 0s6-3 9 0" />
                  <path d="M3 17.500c3-3 6 3 9 0s6-3 9 0" />
                </template>
                <template v-else-if="feature.icon === 'flask'">
                  <path d="M9.500 3h5" />
                  <path d="M10.500 3v6L5 19a1.500 1.500 0 0 0 1.300 2.200h11.400A1.500 1.500 0 0 0 19 19l-5.500-10V3" />
                  <path d="M7.500 15h9" />
                </template>
                <template v-else>
                  <path d="M4 20l1-4.500L16.500 4l3.500 3.500L8.500 19z" />
                  <path d="M14 6.500l3.500 3.500" />
                </template>
              </svg>
            </span>
            <span class="feature-title">{{ feature.title }}</span>
            <span class="feature-text">{{ feature.text }}</span>
            <span class="feature-more">{{ feature.more }} <span aria-hidden="true">→</span></span>
          </a>
        </div>
      </div>
    </section>

    <section class="band alt">
      <div class="wrap">
        <p class="kicker">The generated code</p>
        <h2>It only says where things go.</h2>
        <p class="lead">
          A structure says where each member travels: a segment of the path, a query parameter, a header, a member of the body.
          A service says which operations exist. The derivers turn that into code when your program is compiled, and all
          protocol logic is written once, by hand, in the runtime.
        </p>
        <div class="window wide-window">
          <div class="window-bar">
            <i></i><i></i><i></i>
            <span>aws/scheduler: types.blood and service.blood, as generated</span>
          </div>
          <div class="window-body">
            <slot name="declarations" />
          </div>
        </div>
        <p><a class="text-link" :href="withBase('/reference/generated-packages')">What a generated package holds <span aria-hidden="true">→</span></a></p>
      </div>
    </section>

    <section class="band">
      <div class="wrap">
        <p class="kicker">How it fits together</p>
        <h2>Layers of Blood over one file of C.</h2>
        <p class="lead">
          Your code needs a service. Its client is derived at compile time and sends every operation through one hand-written
          service, <code>aws.Call</code>, which signs and sends with the AWS Common Runtime.
        </p>
        <div class="panel">
          <ArchitectureDiagram />
        </div>
        <p><a class="text-link" :href="withBase('/project/architecture')">The architecture in detail <span aria-hidden="true">→</span></a></p>
      </div>
    </section>

    <section class="band alt">
      <div class="wrap">
        <p class="kicker">Coverage</p>
        <h2>{{ n(totals.generated_services) }} of {{ n(totals.services) }} services, checked by the compiler.</h2>
        <p class="lead">
          {{ n(speaking) }} services speak {{ spoken.map((p: any) => p.name).join(', ') }}. The generator writes a client for
          {{ speaking === totals.generated_services ? 'every one of them' : `${n(totals.generated_services)} of them and says why it refuses the others` }}.
          Every client it writes type-checks, together with the runtime, in CI.
          <template v-if="missing.length > 0">
            {{ missing.map((p: any) => p.name).join(', ') }}
            {{ missing.length === 1 ? 'is' : 'are' }} not implemented yet.
          </template>
        </p>
        <div class="panel">
          <ProtocolBars />
        </div>
        <p>
          <a class="text-link" :href="withBase('/services/')">Search all {{ n(totals.services) }} services <span aria-hidden="true">→</span></a>
        </p>
      </div>
    </section>

    <section class="band">
      <div class="wrap">
        <p class="kicker">Coming from Scala</p>
        <h2>If you know zio-aws, you know this.</h2>
        <p class="lead">
          <code>needs</code> is ZIO's <code>R</code>, <code>fails</code> is its <code>E</code>, a layer is a <code>ZLayer</code>,
          and a layer that wraps the service it provides is an aspect.
        </p>
        <div class="mapping" role="table" aria-label="zio-aws and blood-aws, side by side">
          <div class="mapping-row mapping-head" role="row">
            <span role="columnheader">zio-aws</span>
            <span role="columnheader">blood-aws</span>
          </div>
          <div v-for="row in mapping" :key="row.zio" class="mapping-row" role="row">
            <code role="cell">{{ row.zio }}</code>
            <code role="cell">{{ row.here }}</code>
          </div>
        </div>
        <p><a class="text-link" :href="withBase('/project/zio-aws')">The whole mapping, and where it stops <span aria-hidden="true">→</span></a></p>
      </div>
    </section>

    <section class="band alt">
      <div class="wrap">
        <div class="honest">
          <div>
            <p class="kicker">Read this first</p>
            <h2>Early days, on a pre-alpha language.</h2>
          </div>
          <ul>
            <li>
              <b>Blood is early pre-alpha</b> and makes no compatibility promise. This was written against {{ facts.blood_version }},
              and a later Blood may not compile it.
            </li>
            <li>
              <b>No events in a request, and no HTTP/2.</b> An answer can be read as it arrives, and a request body
              that is a stream of bytes written piece by piece. The {{ n(streams) }} operations that send a stream of events,
              or receive one over HTTP/2, are not generated.
            </li>
            <li v-if="missing.length > 0">
              <b>{{ n(totals.refused_services) }} services have no client yet</b>{{ onlyMissing ? ': the ones that speak' : ', among them the ones that speak' }}
              {{ missing.map((p: any) => p.name).join(', ') }}.
            </li>
            <li>
              <b>No request accepted by AWS itself has been verified</b> with real credentials: the signatures rest on AWS's
              published test vectors and on AWS Emulator checking every request.
            </li>
            <li><b>Linux and macOS.</b> On Windows it builds inside a clone of the repository only. The AWS Common Runtime is built from source by a script.</li>
          </ul>
          <p class="honest-links">
            <a class="text-link" :href="withBase('/project/limits')">Every limit <span aria-hidden="true">→</span></a>
            <a class="text-link" :href="withBase('/project/roadmap')">What comes next <span aria-hidden="true">→</span></a>
          </p>
        </div>
      </div>
    </section>

    <section class="band final">
      <div class="wrap">
        <h2>Try it in ten minutes.</h2>
        <p class="lead">
          Install Blood, build the runtime once, and run {{ facts.examples.length }} example programs against AWS's own local
          emulator.
        </p>
        <div class="actions center">
          <a class="btn primary" :href="withBase('/guide/getting-started')">Getting started</a>
          <a class="btn" :href="withBase('/guide/examples')">The example programs</a>
          <a class="btn" :href="withBase('/research')">Read the research</a>
        </div>
      </div>
    </section>
  </div>
</template>

<style scoped>
.ba-home {
  --home-max: 1180px;
  color: var(--vp-c-text-1);
}

.wrap {
  width: 100%;
  max-width: var(--home-max);
  margin: 0 auto;
  padding: 0 24px;
}

@media (min-width: 640px) {
  .wrap {
    padding: 0 40px;
  }
}

/* Hero */
.hero {
  position: relative;
  overflow: hidden;
  padding: 56px 0 64px;
  border-bottom: 1px solid var(--vp-c-divider);
}

.hero-glow {
  position: absolute;
  inset: 0;
  background:
    radial-gradient(620px 420px at 12% 8%, rgba(225, 29, 72, 0.2), transparent 70%),
    radial-gradient(700px 460px at 92% 18%, rgba(255, 153, 0, 0.16), transparent 70%),
    linear-gradient(var(--vp-c-divider) 1px, transparent 1px) 0 0 / 100% 44px,
    linear-gradient(90deg, var(--vp-c-divider) 1px, transparent 1px) 0 0 / 44px 100%;
  -webkit-mask-image: linear-gradient(180deg, #000 0%, rgba(0, 0, 0, 0.55) 55%, transparent 100%);
  mask-image: linear-gradient(180deg, #000 0%, rgba(0, 0, 0, 0.55) 55%, transparent 100%);
  opacity: 0.9;
  pointer-events: none;
}

.hero-grid {
  position: relative;
  display: grid;
  /* `minmax(0, …)`: a long line of code scrolls inside its window instead of widening the page. */
  grid-template-columns: minmax(0, 1fr);
  gap: 40px;
  align-items: center;
}

@media (min-width: 1000px) {
  .hero {
    padding: 84px 0 92px;
  }

  .hero-grid {
    grid-template-columns: minmax(0, 0.92fr) minmax(0, 1.08fr);
    gap: 56px;
  }
}

/* The mark of the navigation bar, larger and above the title: as on the README's banner. */
.mark {
  display: block;
  width: 56px;
  height: 56px;
  margin: 0 0 18px;
}

@media (min-width: 1000px) {
  .mark {
    width: 68px;
    height: 68px;
    margin-bottom: 22px;
  }
}

.eyebrow {
  display: inline-flex;
  align-items: center;
  gap: 10px;
  margin: 0 0 22px;
  padding: 5px 14px 5px 12px;
  border: 1px solid var(--vp-c-border);
  border-radius: 999px;
  background: var(--vp-c-bg-soft);
  color: var(--vp-c-text-2);
  font-size: 0.82rem;
  font-weight: 500;
  line-height: 1.5;
}

.pulse {
  flex: none;
  width: 8px;
  height: 8px;
  border-radius: 50%;
  background: var(--ba-orange);
  box-shadow: 0 0 0 4px rgba(255, 153, 0, 0.2);
}

h1 {
  margin: 0;
  font-size: clamp(2.6rem, 6.4vw, 4.5rem);
  font-weight: 800;
  letter-spacing: -0.035em;
  line-height: 1.04;
}

/* The first line runs from AWS's orange into the red of Blood's logo, which "Blood" has too. */
.grad {
  display: block;
  /* As wide as its words, so that the gradient ends where they do. */
  width: fit-content;
  background: var(--ba-gradient-title);
  -webkit-background-clip: text;
  background-clip: text;
  -webkit-text-fill-color: transparent;
  color: transparent;
}

h1 .blood {
  color: var(--ba-blood);
}

.tagline {
  max-width: 34rem;
  margin: 22px 0 0;
  color: var(--vp-c-text-2);
  font-size: clamp(1.05rem, 1.6vw, 1.22rem);
  line-height: 1.6;
}

.actions {
  display: flex;
  flex-wrap: wrap;
  gap: 12px;
  margin-top: 30px;
}

.actions.center {
  justify-content: center;
}

.btn {
  display: inline-flex;
  align-items: center;
  justify-content: center;
  min-height: 44px;
  padding: 0 22px;
  border: 1px solid var(--vp-c-border);
  border-radius: 999px;
  background: var(--vp-c-bg-soft);
  color: var(--vp-c-text-1);
  font-size: 0.95rem;
  font-weight: 600;
  text-decoration: none;
  transition: border-color 0.2s, background-color 0.2s, transform 0.2s;
}

.btn:hover {
  border-color: var(--vp-c-text-2);
  transform: translateY(-1px);
}

.btn.primary {
  border-color: transparent;
  background: var(--ba-gradient);
  color: #1a0a06;
}

.btn.primary:hover {
  filter: brightness(1.06);
}

.btn.ghost {
  background: transparent;
}

.hero-meta {
  margin: 22px 0 0;
  color: var(--vp-c-text-3);
  font-family: var(--vp-font-family-mono);
  font-size: 0.78rem;
  line-height: 1.6;
}

/* A code window */
.window {
  overflow: hidden;
  border: 1px solid var(--vp-c-border);
  border-radius: 14px;
  background: var(--vp-code-block-bg);
  box-shadow:
    0 30px 60px -30px rgba(0, 0, 0, 0.45),
    0 0 0 1px rgba(255, 153, 0, 0.04);
}

.window-bar {
  display: flex;
  align-items: center;
  gap: 7px;
  padding: 11px 14px;
  border-bottom: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg-soft);
}

.window-bar i {
  width: 10px;
  height: 10px;
  border-radius: 50%;
  background: var(--vp-c-border);
}

.window-bar i:first-child {
  background: #e11d48;
}

.window-bar i:nth-child(2) {
  background: #f9562f;
}

.window-bar i:nth-child(3) {
  background: #ff9900;
}

.window-bar span {
  margin-left: 8px;
  overflow: hidden;
  color: var(--vp-c-text-3);
  font-family: var(--vp-font-family-mono);
  font-size: 0.75rem;
  text-overflow: ellipsis;
  white-space: nowrap;
}

.window-note {
  margin: 0;
  padding: 8px 24px;
  border-top: 1px solid var(--vp-c-divider);
  border-bottom: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg-soft);
  color: var(--vp-c-text-2);
  font-size: 0.8rem;
}

.window-note code {
  font-size: 0.78rem;
}

.window-body :deep(div[class*='language-']) {
  position: relative;
  margin: 0;
  border-radius: 0;
  background: transparent;
  overflow-x: auto;
}

.window-body :deep(pre) {
  margin: 0;
  padding: 16px 0;
  overflow-x: auto;
  background: transparent;
}

.window-body :deep(pre code) {
  display: block;
  width: fit-content;
  min-width: 100%;
  padding: 0 24px;
  font-family: var(--vp-font-family-mono);
  font-size: 0.8rem;
  line-height: 1.65;
}

.window-body :deep(.lang),
.window-body :deep(button.copy) {
  display: none;
}

.window-body :deep(.shiki span) {
  color: var(--shiki-light);
}

/* Stats */
.stats {
  border-bottom: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg-alt);
}

.stat-grid {
  display: grid;
  grid-template-columns: repeat(2, minmax(0, 1fr));
}

@media (min-width: 720px) {
  .stat-grid {
    grid-template-columns: repeat(3, minmax(0, 1fr));
  }
}

@media (min-width: 1000px) {
  .stat-grid {
    grid-template-columns: repeat(5, minmax(0, 1fr));
  }
}

.stat {
  display: flex;
  flex-direction: column;
  gap: 6px;
  padding: 26px 18px 26px 0;
  color: inherit;
  text-decoration: none;
}

.stat-value {
  display: flex;
  align-items: baseline;
  flex-wrap: wrap;
  gap: 0 8px;
  font-size: clamp(1.7rem, 3.2vw, 2.3rem);
  font-weight: 800;
  letter-spacing: -0.03em;
  line-height: 1.1;
  font-variant-numeric: tabular-nums;
}

.stat-value small {
  color: var(--vp-c-text-2);
  font-size: 0.9rem;
  font-weight: 600;
  letter-spacing: 0;
}

.stat-label {
  max-width: 15rem;
  color: var(--vp-c-text-2);
  font-size: 0.86rem;
  line-height: 1.45;
}

.stat:hover .stat-value {
  color: var(--vp-c-brand-1);
}

/* Bands */
.band {
  padding: 72px 0;
}

.band.alt {
  border-top: 1px solid var(--vp-c-divider);
  border-bottom: 1px solid var(--vp-c-divider);
  background: var(--vp-c-bg-alt);
}

.kicker {
  margin: 0 0 10px;
  color: var(--vp-c-brand-1);
  font-size: 0.78rem;
  font-weight: 700;
  letter-spacing: 0.12em;
  text-transform: uppercase;
}

h2 {
  max-width: 46rem;
  margin: 0;
  font-size: clamp(1.7rem, 3.4vw, 2.4rem);
  font-weight: 800;
  letter-spacing: -0.025em;
  line-height: 1.15;
}

.lead {
  max-width: 44rem;
  margin: 16px 0 0;
  color: var(--vp-c-text-2);
  font-size: 1.05rem;
  line-height: 1.65;
}

.lead code,
.honest code {
  padding: 2px 6px;
  border-radius: 6px;
  background: var(--vp-c-default-soft);
  color: var(--vp-c-brand-1);
  font-family: var(--vp-font-family-mono);
  font-size: 0.88em;
}

.text-link {
  display: inline-block;
  margin-top: 22px;
  color: var(--vp-c-brand-1);
  font-weight: 600;
  text-decoration: none;
}

.text-link:hover {
  text-decoration: underline;
  text-underline-offset: 4px;
}

.panel {
  margin-top: 32px;
  padding: 22px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 16px;
  background: var(--vp-c-bg);
}

@media (min-width: 768px) {
  .panel {
    padding: 28px 30px;
  }
}

/* Features */
.features {
  display: grid;
  gap: 16px;
  margin-top: 36px;
}

@media (min-width: 680px) {
  .features {
    grid-template-columns: repeat(2, minmax(0, 1fr));
  }
}

@media (min-width: 1000px) {
  .features {
    grid-template-columns: repeat(3, minmax(0, 1fr));
  }

  /* A last card that would stand alone in its row takes the row. */
  .feature:last-child:nth-child(3n + 1) {
    grid-column: 1 / -1;
  }
}

.feature {
  display: flex;
  flex-direction: column;
  gap: 8px;
  padding: 22px;
  border: 1px solid var(--vp-c-divider);
  border-radius: 16px;
  background: var(--vp-c-bg-soft);
  color: inherit;
  text-decoration: none;
  transition: border-color 0.2s, transform 0.2s, box-shadow 0.2s;
}

.feature:hover {
  border-color: var(--vp-c-brand-1);
  transform: translateY(-2px);
  box-shadow: 0 16px 32px -24px rgba(0, 0, 0, 0.5);
}

.icon {
  display: grid;
  width: 42px;
  height: 42px;
  margin-bottom: 6px;
  border-radius: 12px;
  background: var(--ba-gradient-soft);
  color: var(--vp-c-brand-1);
  place-items: center;
}

.icon svg {
  width: 22px;
  height: 22px;
}

.feature-title {
  font-size: 1.05rem;
  font-weight: 700;
  letter-spacing: -0.01em;
}

.feature-text {
  flex: 1;
  color: var(--vp-c-text-2);
  font-size: 0.93rem;
  line-height: 1.6;
}

.feature-more {
  margin-top: 6px;
  color: var(--vp-c-brand-1);
  font-size: 0.86rem;
  font-weight: 600;
}

.wide-window {
  margin-top: 32px;
}

/* zio-aws */
.mapping {
  margin-top: 32px;
  overflow: hidden;
  border: 1px solid var(--vp-c-divider);
  border-radius: 16px;
}

.mapping-row {
  display: grid;
  grid-template-columns: minmax(0, 1fr);
  gap: 4px;
  padding: 14px 20px;
  background: var(--vp-c-bg-soft);
}

.mapping-row + .mapping-row {
  border-top: 1px solid var(--vp-c-divider);
}

.mapping-row code {
  font-family: var(--vp-font-family-mono);
  font-size: 0.84rem;
  line-height: 1.6;
  overflow-wrap: anywhere;
}

.mapping-row code:first-child {
  color: var(--vp-c-text-2);
}

.mapping-row code:last-child {
  color: var(--vp-c-text-1);
}

.mapping-head {
  display: none;
  background: var(--vp-c-bg-alt);
  color: var(--vp-c-text-3);
  font-size: 0.75rem;
  font-weight: 700;
  letter-spacing: 0.1em;
  text-transform: uppercase;
}

@media (min-width: 820px) {
  .mapping-row {
    grid-template-columns: minmax(0, 0.8fr) minmax(0, 1.2fr);
    gap: 28px;
  }

  .mapping-head {
    display: grid;
  }
}

/* The honest note */
.honest {
  display: grid;
  gap: 24px;
  padding: 28px;
  border: 1px solid var(--vp-c-warning-3);
  border-radius: 18px;
  background: var(--vp-c-warning-soft);
}

@media (min-width: 1000px) {
  .honest {
    grid-template-columns: minmax(0, 0.8fr) minmax(0, 1.2fr);
    gap: 16px 48px;
    padding: 36px 40px;
  }

  .honest-links {
    grid-column: 2;
  }
}

.honest .kicker {
  color: var(--vp-c-warning-1);
}

.honest ul {
  margin: 0;
  padding: 0;
  list-style: none;
}

.honest li {
  position: relative;
  padding-left: 22px;
  color: var(--vp-c-text-1);
  font-size: 0.97rem;
  line-height: 1.6;
}

.honest li + li {
  margin-top: 12px;
}

.honest li::before {
  position: absolute;
  top: 0.62em;
  left: 2px;
  width: 8px;
  height: 8px;
  border-radius: 50%;
  background: var(--vp-c-warning-1);
  content: '';
}

.honest-links {
  display: flex;
  flex-wrap: wrap;
  gap: 4px 28px;
  margin: 0;
}

.honest-links .text-link {
  margin-top: 0;
  color: var(--vp-c-warning-1);
}

.final {
  padding-bottom: 24px;
  text-align: center;
}

.final h2,
.final .lead {
  margin-left: auto;
  margin-right: auto;
}
</style>

<style>
/* Shiki writes both colours on every token; the code windows of the landing page follow
   the scheme like every other code block does. */
.dark .ba-home .window-body .shiki span {
  color: var(--shiki-dark);
}
</style>
