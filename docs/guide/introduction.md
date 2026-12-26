---
title: Introduction
description: What blood-aws is, what is in it, and how far it goes.
---

# Introduction

blood-aws is a native AWS SDK for [Blood](https://github.com/anomalyco/blood),
in the spirit of [zio-aws](https://github.com/zio/zio-aws): one client for each AWS service, generated
from AWS's own service models, provided as a layer, on top of AWS's C runtime.

A function says which services it calls and how it can fail, and nothing else:

<<< @/../examples/guide.blood#hero{blood}

Which transport, signer, credentials and retry policy stand behind those two clients is decided
once, where the program starts:

<<< @/../examples/guide.blood#wiring-main{blood}

## What is in it

- **Clients.** The generator writes a client for {{ $n($t.generated_services) }} of AWS's
  {{ $n($t.services) }} services: {{ $n($t.generated_operations) }} of {{ $n($t.operations) }}
  operations, over the protocols {{ $list($spoken) }}. [Every one of them type-checks](/project/testing).
  {{ $facts.clients.length }} are checked into the repository, ready to depend on:

<ClientList />

  `aws.s3control` is new in 0.6.0. Any other client is [generated](/guide/generating). Since
  0.7.0 [one command](/guide/your-project#any-service) generates it, in a clone or in a project
  of your own.

- **A runtime**, in Blood: errors, configuration, the protocols, an XML and a CBOR reader and writer, retries,
  idempotency tokens, a Signature Version 4 signer, and the derivers that write a client from a
  declaration. See the [runtime API](/reference/api/).
- **A binding to the AWS Common Runtime (CRT)**, the C libraries under most official AWS SDKs. It does
  HTTP, TLS, signing and the default credential chain, through one C file and
  {{ $facts.native_functions }} functions. See [The C shim](/reference/shim).
- **A generator**, written in Blood, that turns the Smithy model of a service into a package of
  declarations. See [Generating a service](/guide/generating).
- **{{ $facts.examples.length }} example programs** that run end to end against AWS's own local
  emulator in CI. See [The example programs](/guide/examples).

## What the research found

The full write-up is on the [Research](/research) page. In brief:

- **C is the right target, but there is no AWS SDK for C.** The thing to bind is the AWS Common
  Runtime: the C libraries under most official AWS SDKs. It provides HTTP, TLS, SigV4 signing and the
  default credential chain.
- **Not the Rust SDK, and not the C++ one.** Neither has a C ABI. Each of the
  {{ $n($t.operations) }} operations in AWS's models would need a C wrapper and then a Blood binding,
  to reuse code that is itself generated from those models. Generating Blood from the models directly is less work.
- **Service clients come from AWS's Smithy models**, the way they do in the AWS SDKs for Swift and
  Kotlin. A generator written in Blood turns a model into a Blood package.
- **Blood's derivers do the rest.** A generated package holds only declarations: types, and a
  `service` whose operations carry an `@aws.op` attribute. The `aws.Client` deriver writes the client
  layer from that at compile time. A service declared by hand gets a client the same way, with no
  generator.
- **Blood's services and layers map onto ZIO's almost one to one**: `needs` is `R`, `fails` is `E`, a
  layer is a `ZLayer`, a layer wrapping the service it provides is an aspect. See
  [Coming from zio-aws](/project/zio-aws).

## What it is not

It is young, and the language under it is early pre-alpha:

- Blood makes no compatibility promise before 1.0. This was written against Blood
  {{ $facts.blood_version }}, and a later Blood may not compile it.
- Streaming is not proven. An answer can be [read as it arrives](/guide/streams), and a request
  body that is a stream of bytes [written piece by piece](/guide/streams#uploads): both have met
  AWS Emulator. An operation that sends a stream of events while it is answered is generated, and
  goes over HTTP/2: [such calls](/guide/streams#duplex) have met scripted peers only, without TLS,
  and no service.
- No request accepted by AWS itself has been verified with real credentials. The signatures rest on
  AWS's published test vectors and on AWS Emulator, which verifies every request it is sent.
- It runs on Linux and macOS. On Windows it builds and passes its tests inside a clone of this
  repository, and a program of your own cannot depend on it yet. The CRT is built from source by a
  script, or since 0.7.0 taken from [the archive of a release](/guide/your-project#crt-archive).

[Limits](/project/limits) has the whole list, and [Roadmap](/project/roadmap) what separates it from
an SDK you would run in production.

::: warning Unofficial
This project is not affiliated with, endorsed by or sponsored by Amazon Web Services or Anomaly. It
uses AWS's public API models and AWS's open-source C libraries.
:::

## Where to go next

| If you want to | Read |
|---|---|
| Run something | [Getting started](/guide/getting-started) |
| Understand the code above without knowing Blood | [Blood in ten minutes](/guide/blood-concepts) |
| Know what each layer of `provide` does | [Wiring a program](/guide/wiring) |
| Build requests and read answers | [Calling services](/guide/calling-services) |
| See whether a service is covered | [Coverage](/services/) |
| Know how it works inside | [Architecture](/project/architecture) |
