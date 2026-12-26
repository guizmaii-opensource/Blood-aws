---
title: Architecture
description: The layers of blood-aws, the packages they live in, and the path of one call from your code to AWS and back.
---

# Architecture

Layers of Blood over one file of C. Each level provides the services that the one above it needs, so
each can be replaced without the others noticing.

<ArchitectureDiagram />

## The layers

| Level | Package | What it is |
|---|---|---|
| Your code | yours | Functions that `needs { aws.s3.S3 }` and `fails { aws.Error }` |
| The client | `aws.s3`, `aws.sqs`, ... | Generated declarations. `@derive(aws.Client)` writes the layer `Live` from them when the package is compiled |
| `aws.Call` | `aws` | The one service every client calls through. `Call.Live(config)` sends a call; `Call.Retry` and `Call.Logged` wrap it |
| `aws.Signer`, `aws.Transport`, `aws.CredentialsProvider` | `aws` | Interfaces, in pure Blood |
| `aws.crt.Live` | `aws.crt` | Those three interfaces over the AWS Common Runtime, through one C file |

## The repository

| Path | Package | What it is | Lines |
|---|---|---|---:|
| `aws/` | `aws` | The runtime, in pure Blood: errors, configuration, the protocols, an XML and a CBOR reader and writer, an interpreter of the endpoint rules, retries, idempotency tokens, a SigV4 signer, and the derivers | {{ $n($facts.lines.runtime) }} |
| `aws/crt/` | `aws.crt` | The binding to the CRT: `crt.blood` and `shim.c` | {{ $n($facts.lines.crt_binding) }} of Blood, {{ $n($facts.lines.shim) }} of C |
| `aws/s3transfer/` | `aws.s3transfer` | <Badge type="warning" text="coming in 0.6.0" /> A [transfer manager](/guide/s3#transfer-manager) for Amazon S3, written by hand over the generated client. Not in v0.5.0 | |
| `aws/s3/`, `aws/ec2/`, ... | `aws.s3`, ... | {{ $facts.clients.length }} generated clients. Do not edit | {{ $n($facts.lines.clients) }} |
| `codegen/` | `aws.codegen` | The generator: Smithy JSON in, a Blood package out | {{ $n($facts.lines.generator) }} |
| `conformance/` | `aws.conformance` | A program that runs the endpoint tests the models carry, on the models and on the generated packages | {{ $n($facts.lines.conformance) }} |
| `examples/` | `examples` | {{ $facts.examples.length }} runnable programs, and the snippets of this site | {{ $n($facts.lines.examples) }} |
| `scripts/` | | Building the CRT, generating, and the checks | |
| `docs/` | | This website | |

The tests are not in those counts: {{ $n($facts.tests.total) }} tests, in files named `*_tests.blood`
next to what they test.

## One call, step by step

`aws.sqs.Sqs.send_message(request)`, with the stack of [Wiring a program](/guide/wiring):

1. **The client layer** (`aws.sqs.Sqs.Live`, written by the deriver in
   <SourceLink path="aws/client.blood" />) encodes the request for the service's protocol. For SQS
   that is awsJson: a JSON body and an `x-amz-target` header
   (<SourceLink path="aws/json_protocol.blood" />). If the operation has an idempotency token that the
   caller left unset, it asks `aws.Call.token()` for one first.
2. It hands an `aws.Request` to **`aws.Call.send`**. The request says which service and operation it
   is, and carries the method, the path, the headers and the body. It has no host yet, and no
   signature.
3. **Wrapping layers** see it, outermost first: `Call.Retry` will send it again if it fails with a
   retryable error, `Call.Logged` times it (<SourceLink path="aws/call.blood" />).
4. **`aws.Call.Live`** asks the endpoint rule set of the service where the call goes and what it is
   signed for, with its `aws.Config` as the parameters (<SourceLink path="aws/rules.blood" />; see
   [Where a call goes](/guide/endpoints)). It adds `host` and `user-agent`, and asks **`aws.Signer`**
   to sign the request with Signature Version 4. A request of a service that takes a bearer token, or
   of an operation the model leaves unsigned, is not signed: see
   [Credentials](/guide/credentials#unsigned).
5. **`aws.Transport`** sends the request and returns the whole response.
6. With `aws.crt.Live`, steps 4 and 5 go through <SourceLink path="aws/crt/shim.c" />. Signing is
   one call, which starts the CRT's asynchronous operation and waits for it. Sending starts the
   request and returns: the task waits for the end on a descriptor, with `std.sys.Poll`, and then takes
   the response. See [The C shim](/reference/shim#waiting).
7. Back in `aws.Call.Live`: a status that is not 2xx becomes an `aws.Error`, read from the response
   the way the protocol writes errors.
8. Back in the client layer: the body is decoded into the response structure.

An operation that returns an `aws.Streamed` or an `aws.Events` takes the same steps with one
difference: its request says `streamed`, so the transport returns when the response has begun, with
a number for the body that is still coming. It says so only when `aws.Call.streams()` answers yes,
which is the case when every layer between the client and the transport passes on the reading and
the closing of such a response. The client reads the output from the status and the
headers, or in the awsJson and rpcv2Cbor protocols from the first message of the stream, and hands
the body on as it is asked for it, through `aws.Call.read` and down to the transport. See
[Streams](/guide/streams).

An operation that returns an `aws.Upload` takes another way from step 2 on. Its request has no body
yet, so it does not go through `send`: the client asks `aws.Call.uploads()` whether a body can be
written piece by piece, and on a yes hands the request to `aws.Call.begin`. `aws.Call.Live` resolves
the endpoint and has the request signed as in step 4, with what the upload says of the body in
place of its hash, and the transport sends the request and its headers. Each `write` of the caller
then goes down through `aws.Call.write` to the transport, and `finish` ends the body and brings the
response back up, where it is decoded as in steps 7 and 8. The wrapping layers of step 3 pass all of
it on: nothing sends an upload twice. On a no, the upload keeps its pieces and `finish` sends them
through `send`, steps 2 to 8 as they are. See [Streams](/guide/streams#uploads).

An operation that returns an `aws.Duplex`, a call that is sent events while it answers, goes the
way of an upload with three differences. Its request asks for HTTP/2 (`http2`), which is what lets
a response come while the request is still being written. It is begun with `aws.Call.begin_events`,
where `aws.Call.Live` has the request signed with `STREAMING-AWS4-HMAC-SHA256-EVENTS` in place of a
hash of its body, and keeps the signature: each event the caller sends is then encoded as a message
of an event stream, given to `aws.Call.frame`, which has it signed after the one before it
(`aws.Signer.sign_event`), and written as a piece of the body. And `finish` is taken apart:
`aws.Call.answer` brings the response up without ending the body, to be read as the `aws.Events`
of the paragraph before last, and `aws.Call.end` ends the body when the caller has no more to say.
There is no way round a no from `aws.Call.uploads()` here: the call fails. See
[Streams](/guide/streams#duplex).

## The decisions behind it

### Generated code is declarations only

A service package holds structures, enums, error code constants and one annotated `service`. All
protocol logic is hand-written Blood in the `aws` package, in one place, tested once. Adding a protocol
changes what the generator writes by a few attributes, and by the lines under an enum's constants that
hand its text to the runtime.

Since 0.5.0 a package also holds functions the generator writes out, each a few lines that call
the runtime: `error.of`, the [pages](/reference/generated-packages#pages-blood) and the
[waiters](/reference/generated-packages#waiters-blood) of the model, and for Amazon S3 the
[presign functions](/reference/generated-packages#presign-blood). The protocol logic is still in
the runtime alone.

<<< @/.vitepress/excerpts/generated-service-json.blood

What the deriver writes from that is one call into the runtime for each operation. The generator
writes the same thing out for the services that are too large to derive, which is the easiest place to
read it:

<<< @/.vitepress/excerpts/written-out.blood

### One service under every client

A layer written by a deriver cannot hold state or fail while it starts. So the derived client holds
nothing: it delegates to `aws.Call`, a hand-written service that owns the configuration, and that in
turn needs a signer and a transport.

That one seam is also what makes the rest cheap. Retries, logging and your own layers wrap `aws.Call`
once for every service. A test replaces `aws.Call` once and every client talks to the fake.

<<< @/.vitepress/excerpts/call.blood

### The interfaces are pure Blood, the C is behind them

`aws.Transport`, `aws.Signer` and `aws.CredentialsProvider` are ordinary Blood services. `aws.crt.Live`
provides all three from the CRT, and nothing above it knows that.

<<< @/.vitepress/excerpts/transport.blood

There is a second signer, `aws.Signer.SigV4`, in pure Blood. The tests sign the same requests with both
and require identical output. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch the CRT's signer also signs
[Signature Version 4A](/guide/endpoints#sigv4a), which the one in Blood does not. It also makes a stack with no C in it, which is how the runtime's own
tests and the tests of this site's snippets run.

### C for the runtime, models for the clients

There is no AWS SDK for C. What exists in C is the AWS Common Runtime, the libraries under most
official AWS SDKs: HTTP, TLS, signing, the credential chain. It has a plain C ABI, which the Rust and
C++ SDKs do not.

The clients are the cheap part: they are generated from AWS's models in every SDK. Wrapping another
SDK would mean generating a C wrapper and a Blood binding for every operation, to reuse code that is
itself generated from the same models. Generating Blood from the models is less work.
[Research](/research#which-native-library) compares the candidates.

### The generator is a separate program

A deriver is pure: it cannot read a file, so it cannot read a model. The generator is a Blood program
that reads one model and writes one package, and its output is checked in. A program that uses a
client needs neither the models nor the generator to build.

The generator depends on the runtime, since 0.5.0: it reads the paths of a model's waiters with the runtime's own
`aws.jmespath`, so that it writes no waiter the runtime cannot follow.

## What each part is tested by

[What is tested](/project/testing) goes through it. In short: the runtime against a scripted transport,
the signers against AWS's test vectors and against each other, the binding against a local server, the
shim under sanitizers, every generated client by the type checker, and the examples against AWS
Emulator.
