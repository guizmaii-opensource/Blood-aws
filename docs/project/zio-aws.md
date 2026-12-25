---
title: Coming from zio-aws
description: How the ideas of zio-aws map onto Blood - layers, the environment, the error channel, aspects - and what is different.
---

# Coming from zio-aws

This project started from one question: can Blood have what
[zio-aws](https://github.com/zio/zio-aws) gives Scala? zio-aws is an AWS wrapper for ZIO for all AWS
services, built on the AWS SDK for Java. Its generator reads the service models and writes one module
for each service, each wrapping the Java SDK's client.

The shape carried over almost one to one, because Blood's services and layers are close to ZIO's.

## The mapping

| zio-aws | Here |
|---|---|
| `AwsConfig` | `aws.Config`, given to `aws.Call.Live(config)` |
| The HTTP client layer (`zio-aws-netty`, `-http4s`, `-crt-http`) | `aws.Transport`, provided by `aws.crt.Live(options)` |
| The credentials provider in `AwsConfig` | `aws.CredentialsProvider`: the CRT's default chain, or `CredentialsProvider.Static` |
| `Sqs.live` | `aws.sqs.Sqs.Live` |
| `Sqs.sendMessage(req): ZIO[Sqs, AwsError, ...]` | `aws.sqs.Sqs.send_message(req)` in a function that `needs { aws.sqs.Sqs } fails { aws.Error }` |
| `AwsCallAspect`, attached with `@@@` | Wrapping layers: `aws.Call.Retry(policy)`, `aws.Call.Logged`, your own |
| `AwsError` | `aws.Error`: kind, code, message, HTTP status, request id, retryable flag |
| A stub service for tests | Any other layer of the service, or a fake `aws.Call` under every service |
| `ZStream` for the bytes and the events of an answer | `aws.Streamed<O>` and `aws.Events<O, E>`, read with `next()` in a loop: see [Streams](/guide/streams) |
| `ZStream` for the bytes of a request | `aws.Upload<O>`, written with `write(piece)`: see [Streams](/guide/streams#uploads) |
| `ZStream` for the events of a request | `aws.Duplex<V, O, E>`, sent with `send(event)` while `answer()` gives the events of the service: see [Streams](/guide/streams#duplex) |
| The SDK's `S3Presigner` | Nothing in 0.4.0. On the branch of 0.7.0, in no release, `aws.s3.presign.get_object(request, seconds)` and its like, which need `aws.Call`: see [Presigned URLs](/guide/s3#presigned) |
| `ZStream` for pagination | A loop by hand in 0.4.0. On the branch of 0.6.0, in no release, `aws.Pages<I>` and a function for each paginated operation that gives the next page: see below |

## The same idea, in Blood's words

| ZIO | Blood |
|---|---|
| The environment `R` of `ZIO[R, E, A]` | `needs { ... }` on a function |
| The error channel `E` | `fails { ... }` on a function |
| `ZLayer` | `layer` |
| `ZLayer.make`, `provide` | `provide { ... } { ... }` |
| An aspect | A layer that provides a service and needs it too |

A function that calls two services and can fail:

<<< @/../examples/guide.blood#hero{blood}

The wiring, once, where the program starts:

<<< @/../examples/guide.blood#wiring-main{blood}

An aspect of your own:

<<< @/../examples/guide.blood#own-layer{blood}

## What is different

**There is no SDK underneath.** zio-aws wraps the AWS SDK for Java, which does the real work:
protocols, signing, credentials, endpoints, retries. Blood has no such SDK to wrap, so this project
supplies that layer itself: the protocols in Blood, and HTTP, TLS, signing and the credential chain
from AWS's C libraries. [Architecture](/project/architecture) shows where each part lives.

**The generator reads Smithy models, and writes declarations.** zio-aws generates wrappers around
client methods that exist. Here there is no client to wrap, so the generated package only declares the
service and its types, and derivers write the implementation when it is compiled.

**Effects are not values.** A ZIO is a description that you compose and then run. A Blood function runs
when it is called; `needs` and `fails` are checked by the compiler, and there is no `flatMap`. An
aspect is therefore not attached to one call with an operator: it is a layer, and it applies to every
call made inside the `provide` block that holds it.

**No fibers.** A call returns when AWS has answered, and the task that makes it is a thread that waits.
Calls made at once are spelled out with `std.tasks.for_n_bounded` or `fork`. See
[Pagination and parallel calls](/guide/pagination-concurrency).

**No stream type.** zio-aws gives pagination, byte streams and event streams as `ZStream`, with its
combinators. Here an answer that arrives in pieces is a linear value with a `next()`, read in a loop
and closed with `defer`: the bytes of a body, or the events of a stream. A request body that is a
stream of bytes is a linear value too, an `aws.Upload` with a `write(piece)`, where zio-aws takes a
`ZStream` of bytes. An operation that sends events while it is answered returns an `aws.Duplex`,
with a `send(event)` and an `answer()` that gives the events of the service, where zio-aws takes one
`ZStream` and returns another; such calls have met no service yet. A paginated operation is called
in a loop, with the token handed on by the caller in 0.4.0. On the branch of 0.6.0, in no release,
a generated function [gives the next page](/guide/pagination-concurrency#pages) at each call of
the loop, where zio-aws gives a `ZStream` of the items: the pages are not flattened into their
items. See [Streams](/guide/streams) and [Limits](/project/limits#streaming).

**One error type.** `aws.Error` plays the part of `AwsError`. The generated constants
(`aws.sqs.error.QUEUE_DOES_NOT_EXIST`) name the codes of each service, and an error is matched by
its code. On the branch of 0.5.0, in no release, `aws.sqs.error.of(e)` also gives the structure of
the error with its members, as a variant of one enum for the service. No signature says which
errors an operation has. See [Errors](/guide/errors).

**Coverage.** zio-aws covers every service the Java SDK does. Here the generator covers
{{ $n($t.generated_services) }} of {{ $n($t.services) }}: [Coverage](/services/).

## The CI is modelled on it too

The workflow here is modelled on zio-aws's: the core first, the examples against a local emulator, then
every generated client in parallel shards, and one final job to require. See
[Contributing and CI](/project/contributing#ci).
