---
title: Coverage
description: Every AWS service model, the protocol it speaks, and what the generator makes of it.
aside: false
---

<script setup>
import CoverageTable from '../.vitepress/theme/components/CoverageTable.vue'
</script>

# Coverage

AWS publishes {{ $n($t.services) }} service models with {{ $n($t.operations) }} operations. The
generator writes a client for **{{ $n($t.generated_services) }} services** and
**{{ $n($t.generated_operations) }} operations**, {{ $pct($t.generated_operations, $t.operations) }}
of them, and [every one of those clients type-checks](/project/testing).

<ProtocolBars />

Worth knowing before reading the table:

- **Generated** means the client is written by the generator and compiles together with the runtime.
  CI does that for all of them on every push. It does not mean each operation was called: the
  {{ $facts.clients.length }} checked-in clients are called by tests, and
  {{ $word($facts.clients.filter((c) => c.in_examples).length) }} of them by the example programs
  against AWS Emulator as well.
- **Checked in** clients are in the repository, ready to depend on. Any other generated service
  [takes a moment to generate](/guide/generating). Since 0.7.0 that is
  [one command](/guide/your-project#any-service), which takes the directory of the table below, the
  sdkId or the title.
- The numbers are those of AWS's models of {{ $facts.measured.models.date }}, the snapshot
  `scripts/fetch-models.sh` pins.

## Every service

Search by name, narrow by protocol or by status, sort by a column. The directory is the service's
name in [aws/api-models-aws](https://github.com/aws/api-models-aws), which is what
`scripts/fetch-models.sh` and `scripts/generate.sh` take.

<CoverageTable />

## Checked-in clients

<ClientList />

`aws.s3control`, the client of Amazon S3 Control, is new in 0.6.0. [S3 Control](/guide/endpoints#s3-control) says where
its calls go.

## By protocol

A service's model says which protocols it speaks. The generator takes the first of its own list that
the service speaks: {{ $list($spoken) }}. [Protocols](/services/protocols) describes each.

<CoverageNumbers show="protocols" />

## Services that are refused {#services-that-are-refused}

The generator refuses a model it cannot serve whole, and says why.
<template v-if="$t.refused_services === 0">On these models it refuses none.</template>

<CoverageNumbers v-if="$t.refused_services > 0" show="refusals" />

## Operations that are skipped

An operation the generator cannot get right is left out, and the rest of its service is generated.
<template v-if="$t.skipped_operations === 0">On these models it skips none: {{ $n($t.generated_operations) }} of {{ $n($t.operations) }} operations are generated.</template>
<template v-else>It skips {{ $n($t.skipped_operations) }} on these models. The table above lists them service by service: choose
*Generated, with skipped operations*.</template>

Should a later model bring a form the generator does not take, the service file holds a comment with
the reason where the operation would be, and the table above and the client's page name it.

<CoverageNumbers v-if="$t.skipped_operations > 0" show="skips" />

[Limits](/project/limits#streaming) has the forms it does not take.

## Operations that answer as they arrive {#streams}

An answer can be [read as it arrives](/guide/streams) where the model says it is a stream:

- **Events**: {{ $n($t.event_stream_operations) }} operations in
  {{ $t.services_with_event_streams }} services return an `aws.Events`.
- **Bytes**: {{ $n($t.streamed_variants) }} operations in
  {{ $t.services_with_streamed_variants }} services have a second function, `<name>_stream`, that
  returns an `aws.Streamed`.

<CoverageNumbers show="streams" />

## Operations whose body is written piece by piece {#uploads}

A request body can be [written as it comes](/guide/streams#uploads) where the model says that the
payload of the input is a stream of bytes, in a REST service: request streaming.
{{ $n($t.upload_variants) }} operations in {{ $t.services_with_upload_variants }} services have a
second function for it, `<name>_upload`, that returns an `aws.Upload`.

<CoverageNumbers show="uploads" />

## Operations that are sent events while they answer {#duplex}

Where the model says that the input and the output of an operation are both streams of events, in
a restJson1 service, the operation is [a call that goes both ways](/guide/streams#duplex), over
HTTP/2: {{ $n($t.duplex_operations) }} operations in {{ $t.services_with_duplex }} services return
an `aws.Duplex`.

<CoverageNumbers show="duplex" />

{{ $n($t.http2_event_operations) }} more {{ $t.http2_event_operations === 1 ? 'operation asks' : 'operations ask' }}
for HTTP/2 without sending events, because the service sends its events over nothing else:
<template v-for="(s, at) in $facts.coverage.streams.http2" :key="s.model"><template v-if="at > 0">, </template>{{ s.title }} <template v-for="(name, i) in s.functions" :key="name"><template v-if="i > 0">, </template><code>{{ name }}</code></template></template>.

Generated means that the package type-checks against the runtime. None of these operations has
been sent to a service or to an emulator, and HTTP/2 has been spoken to peers the tests play,
without TLS, and to nothing else: see [Limits](/project/limits#streaming).

## Where these numbers come from

`scripts/generate.sh --all` generates every service and writes a report with one line for each model.
`docs/scripts/coverage.mjs` joins that report with the models themselves and writes
`docs/data/coverage.json`, which is checked in and which the coverage numbers on this site are read
from. See [This website](/project/website#numbers).
