<script setup lang="ts">
// How a call travels at run time, and where the client comes from at build time.
// Two drawings of the same thing: a wide one, and a tall one for narrow screens.
import { data as facts } from '../data/facts.data'

const functions = facts.native_functions
const summary =
  `At run time, your code needs a service such as aws.s3.S3. Its layer, aws.s3.S3.Live, is derived at compile time and ` +
  `sends every operation through aws.Call, which is provided by Call.Live and wrapped by Call.Retry and Call.Logged. ` +
  `aws.Call asks aws.Signer to sign a request and aws.Transport to send it; aws.CredentialsProvider says where the keys ` +
  `come from. aws.crt.Live provides all three through ${functions} blocking C functions of aws/crt/shim.c over the AWS ` +
  `Common Runtime. At build time, aws.codegen turns a Smithy model into a package of declarations, and the aws.Client ` +
  `deriver writes the layer from them.`
</script>

<template>
  <figure class="arch">
    <svg class="wide" viewBox="0 0 1000 640" role="img" :aria-label="summary" xmlns="http://www.w3.org/2000/svg">
      <defs>
        <linearGradient id="arch-brand" x1="0" y1="1" x2="1" y2="0">
          <stop offset="0" stop-color="#e11d48" />
          <stop offset="0.55" stop-color="#f9562f" />
          <stop offset="1" stop-color="#ff9900" />
        </linearGradient>
        <marker id="arch-arrow" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
          <path d="M0 0L10 5L0 10z" class="arrowhead" />
        </marker>
      </defs>

      <text x="60" y="34" class="heading">AT RUN TIME</text>
      <text x="660" y="34" class="heading">AT BUILD TIME</text>

      <!-- Which language each part is written in. -->
      <path d="M32 60v334" class="rail" />
      <text transform="translate(22 227) rotate(-90)" class="rail-label" text-anchor="middle">Blood</text>
      <path d="M32 420v154" class="rail rail-c" />
      <text transform="translate(22 497) rotate(-90)" class="rail-label" text-anchor="middle">C</text>

      <!-- The run-time stack. -->
      <g>
        <rect x="60" y="60" width="520" height="64" rx="12" class="box box-you" />
        <text x="84" y="88" class="title">your code</text>
        <text x="84" y="109" class="sub mono">needs { aws.s3.S3 } fails { aws.Error }</text>

        <path d="M320 124v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="60" y="150" width="520" height="64" rx="12" class="box box-derived" />
        <text x="84" y="178" class="title mono">aws.s3.S3.Live</text>
        <text x="84" y="199" class="sub">the client: written by a deriver at compile time</text>

        <path d="M320 214v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="60" y="240" width="520" height="64" rx="12" class="box" />
        <text x="84" y="268" class="title mono">aws.Call</text>
        <text x="84" y="289" class="sub mono">Call.Live(config) · Call.Retry(policy) · Call.Logged</text>

        <path d="M320 304v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="60" y="330" width="520" height="64" rx="12" class="box" />
        <path d="M192 342v40M334 342v40" class="rule" />
        <text x="84" y="358" class="title mono small">aws.Signer</text>
        <text x="84" y="379" class="sub">Signature V4</text>
        <text x="208" y="358" class="title mono small">aws.Transport</text>
        <text x="208" y="379" class="sub">HTTP over TLS</text>
        <text x="350" y="358" class="title mono small">aws.CredentialsProvider</text>
        <text x="350" y="379" class="sub">the default chain, or your keys</text>

        <path d="M320 394v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="60" y="420" width="520" height="64" rx="12" class="box box-c" />
        <text x="84" y="448" class="title mono">aws.crt.Live</text>
        <text x="84" y="469" class="sub">aws/crt/shim.c: {{ functions }} blocking C functions</text>

        <path d="M320 484v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="60" y="510" width="520" height="64" rx="12" class="box box-c" />
        <text x="84" y="538" class="title">AWS Common Runtime</text>
        <text x="84" y="559" class="sub">aws-c-http · aws-c-auth · aws-c-io · s2n-tls · AWS-LC</text>

        <path d="M320 574v28" class="wire" marker-end="url(#arch-arrow)" />
        <text x="320" y="626" class="sub" text-anchor="middle">signed HTTPS requests to AWS</text>
      </g>

      <!-- Where the declarations come from. -->
      <g>
        <rect x="660" y="60" width="300" height="64" rx="12" class="box" />
        <text x="684" y="88" class="title">Smithy model</text>
        <text x="684" y="109" class="sub">one JSON file for each AWS service</text>

        <path d="M810 124v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="660" y="150" width="300" height="64" rx="12" class="box" />
        <text x="684" y="178" class="title mono">aws.codegen</text>
        <text x="684" y="199" class="sub">the generator, a Blood program</text>

        <path d="M810 214v24" class="wire" marker-end="url(#arch-arrow)" />

        <rect x="660" y="240" width="300" height="84" rx="12" class="box box-derived" />
        <text x="684" y="268" class="title">package <tspan class="mono">aws.s3</tspan></text>
        <text x="684" y="289" class="sub">structures, enums, error codes and</text>
        <text x="684" y="307" class="sub">one annotated <tspan class="mono">service</tspan>: no logic</text>

        <path d="M660 282C620 282 628 182 588 182" class="wire dashed" marker-end="url(#arch-arrow)" />
        <text x="684" y="350" class="note"><tspan class="mono">@derive(aws.Client)</tspan> writes the layer</text>
        <text x="684" y="369" class="sub">when your program is compiled</text>
      </g>

      <!-- The other clients share everything under aws.Call. -->
      <g>
        <rect x="660" y="420" width="300" height="154" rx="12" class="box box-quiet" />
        <text x="684" y="448" class="title small">One runtime, many clients</text>
        <text x="684" y="472" class="sub">Every client is a layer over the same</text>
        <text x="684" y="490" class="sub"><tspan class="mono">aws.Call</tspan>: one connection pool, one</text>
        <text x="684" y="508" class="sub">set of credentials, one retry policy.</text>
        <text x="684" y="536" class="sub">A test swaps one layer: a fake</text>
        <text x="684" y="554" class="sub"><tspan class="mono">aws.Call</tspan>, a virtual clock.</text>
      </g>
    </svg>

    <svg class="tall" viewBox="0 0 360 868" role="img" :aria-label="summary" xmlns="http://www.w3.org/2000/svg">
      <defs>
        <marker id="arch-arrow-tall" viewBox="0 0 10 10" refX="8" refY="5" markerWidth="7" markerHeight="7" orient="auto-start-reverse">
          <path d="M0 0L10 5L0 10z" class="arrowhead" />
        </marker>
      </defs>

      <text x="12" y="22" class="heading">AT RUN TIME</text>

      <rect x="12" y="34" width="336" height="62" rx="12" class="box box-you" />
      <text x="28" y="60" class="title">your code</text>
      <text x="28" y="80" class="sub mono tiny">needs { aws.s3.S3 } fails { aws.Error }</text>
      <path d="M180 96v20" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="118" width="336" height="62" rx="12" class="box box-derived" />
      <text x="28" y="144" class="title mono">aws.s3.S3.Live</text>
      <text x="28" y="164" class="sub">the client, derived at compile time</text>
      <path d="M180 180v20" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="202" width="336" height="80" rx="12" class="box" />
      <text x="28" y="228" class="title mono">aws.Call</text>
      <text x="28" y="248" class="sub mono tiny">Call.Live(config)</text>
      <text x="28" y="266" class="sub mono tiny">Call.Retry(policy) · Call.Logged</text>
      <path d="M180 282v20" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="304" width="336" height="98" rx="12" class="box" />
      <text x="28" y="330" class="title mono small">aws.Signer</text>
      <text x="28" y="352" class="title mono small">aws.Transport</text>
      <text x="28" y="374" class="title mono small">aws.CredentialsProvider</text>
      <text x="28" y="392" class="sub">interfaces, in pure Blood</text>
      <path d="M180 402v20" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="424" width="336" height="62" rx="12" class="box box-c" />
      <text x="28" y="450" class="title mono">aws.crt.Live</text>
      <text x="28" y="470" class="sub">aws/crt/shim.c: {{ functions }} blocking C functions</text>
      <path d="M180 486v20" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="508" width="336" height="80" rx="12" class="box box-c" />
      <text x="28" y="534" class="title">AWS Common Runtime</text>
      <text x="28" y="554" class="sub">aws-c-http · aws-c-auth · aws-c-io</text>
      <text x="28" y="572" class="sub">s2n-tls · AWS-LC</text>
      <path d="M180 588v20" class="wire" marker-end="url(#arch-arrow-tall)" />
      <text x="180" y="628" class="sub" text-anchor="middle">signed HTTPS requests to AWS</text>

      <text x="12" y="672" class="heading">AT BUILD TIME</text>

      <rect x="12" y="684" width="336" height="44" rx="12" class="box" />
      <text x="28" y="711" class="title small">Smithy model <tspan class="sub">(JSON, one per service)</tspan></text>
      <path d="M180 728v18" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="748" width="336" height="44" rx="12" class="box" />
      <text x="28" y="775" class="title mono small">aws.codegen <tspan class="sub">a Blood program</tspan></text>
      <path d="M180 792v18" class="wire" marker-end="url(#arch-arrow-tall)" />

      <rect x="12" y="812" width="336" height="48" rx="12" class="box box-derived" />
      <text x="28" y="833" class="title small">package <tspan class="mono">aws.s3</tspan>: declarations only</text>
      <text x="28" y="850" class="sub mono tiny">@derive(aws.Client) writes S3.Live</text>
    </svg>
  </figure>
</template>

<style scoped>
.arch {
  margin: 0;
}

svg {
  display: block;
  width: 100%;
  height: auto;
  font-family: var(--vp-font-family-base);
}

.tall {
  display: none;
  max-width: 420px;
  margin: 0 auto;
}

@media (max-width: 767px) {
  .wide {
    display: none;
  }

  .tall {
    display: block;
  }
}

.heading {
  fill: var(--vp-c-text-3);
  font-size: 12px;
  font-weight: 700;
  letter-spacing: 0.12em;
}

.box {
  fill: var(--vp-c-bg-soft);
  stroke: var(--vp-c-border);
  stroke-width: 1.2;
}

.box-you {
  fill: var(--vp-c-bg);
  stroke: var(--vp-c-text-2);
  stroke-dasharray: 5 4;
}

.box-derived {
  stroke: var(--vp-c-brand-1);
  stroke-width: 1.6;
}

.box-c {
  fill: var(--vp-c-default-soft);
}

.box-quiet {
  fill: none;
  stroke: var(--vp-c-divider);
}

.title {
  fill: var(--vp-c-text-1);
  font-size: 16px;
  font-weight: 600;
}

.title.small {
  font-size: 14px;
}

.sub {
  fill: var(--vp-c-text-2);
  font-size: 13px;
  font-weight: 400;
}

.mono {
  font-family: var(--vp-font-family-mono);
}

.sub.mono {
  font-size: 12.5px;
}

.sub.tiny,
.tiny {
  font-size: 11.5px;
}

.note {
  fill: var(--vp-c-brand-1);
  font-size: 12.5px;
  font-weight: 600;
}

.wire {
  fill: none;
  stroke: var(--vp-c-text-3);
  stroke-width: 1.4;
}

.wire.dashed {
  stroke: var(--vp-c-brand-1);
  stroke-dasharray: 5 4;
}

.rule {
  fill: none;
  stroke: var(--vp-c-border);
  stroke-width: 1;
}

.arrowhead {
  fill: var(--vp-c-text-3);
}

.rail {
  fill: none;
  stroke: var(--vp-c-brand-1);
  stroke-width: 3;
  stroke-linecap: round;
}

.rail-c {
  stroke: var(--vp-c-text-3);
}

.rail-label {
  fill: var(--vp-c-text-2);
  font-size: 12px;
  font-weight: 600;
  letter-spacing: 0.06em;
}
</style>
