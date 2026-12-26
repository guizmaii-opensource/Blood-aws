---
title: What is tested
description: The tests behind blood-aws - unit tests, SigV4 test vectors, the C shim under sanitizers, every generated client, the endpoint tests of the models, the examples against AWS Emulator - and the one thing that is not verified.
---

# What is tested

`blood test` runs {{ $n($facts.tests.total) }} tests, and none of them touches the network.

| Package | Tests |
|---|---:|
| `aws` (the runtime) | {{ $n($facts.tests.aws) }} |
| `aws.crt` (the binding) | {{ $n($facts.tests['aws.crt']) }} |
| `aws.s3transfer` (the transfer manager) | {{ $n($facts.tests['aws.s3transfer']) }} |
| `aws.codegen` (the generator, and the generated clients) | {{ $n($facts.tests['aws.codegen']) }} |
| `examples` (the snippets of this site) | {{ $n($facts.tests.examples) }} |

0.5.0 had 856 tests and eleven checked-in clients. `aws.s3transfer` and `aws.s3control`, the
twelfth client, are new in 0.6.0, which had 1,062 tests. What 0.7.0 adds is in the tests of the
generator, for its `add` and `list` and for the catalog.

With the other checks:

| Check | Command | What it shows |
|---|---|---|
| Runtime | `blood test aws` | Endpoint rules (Smithy's own tests of the rules language's functions among them), headers, error decoding, retry policy and timing, idempotency tokens, configuration and credentials from the environment, the protocols (members in the path, the query, the headers, a JSON, an XML or a CBOR body, payloads, forms), the XML and the CBOR reader and writer, the derivers, clients called from parallel tasks; answers read as they arrive, a body in pieces and a stream of events in each protocol that has one, through errors in the stream, a timeout, a connection that breaks and a stream that is closed early; request bodies written piece by piece, with a length, with a hash and with neither, through a service that refuses one half way, a transport that takes a body whole, and the layers around a call; calls that go both ways against a transport the tests play, their events signed each after the one before, unsigned under a token, refused by the service, ended and answered once, through a client declared for them and through a fake of it; the signatures of events against the vector of the CRT's own signer. The awsQuery, ec2Query and rpcv2Cbor tests are Smithy's own protocol tests, the CBOR reader also reads the examples of RFC 8949, and the event-stream codec reads the test vectors the AWS SDKs share and those of aws-c-event-stream. All against a scripted transport, with no network |
| SigV4 test vectors | `blood test aws`, `blood test aws/crt` | The signer written in Blood and the CRT's signer both reproduce AWS's published signatures, including the Amazon S3 examples, and agree with each other on SDK-shaped requests. `aws.sigv4.presign` gives the signature of the presigned `GET` in the Amazon S3 API reference and of eleven cases of the suite signed into the query string, the `query-*` files aws-c-auth checks its own signer against |
| CRT binding | `blood test aws/crt` | Requests over a real socket to a server inside the test, error mapping, refusal of malformed input; responses read as they arrive from a server that is still sending, by a reader that takes its time, through a timeout, a cancellation and the end of the layer, and a client that reads the events of an answer over a real connection; request bodies written piece by piece, with a length and in chunks, megabytes through a client, an upload the server refuses at once, and one nobody answers; HTTP/2 without TLS against a peer the tests play on the loopback address: a request and its answer, an exchange read while it is written, by one task and by two, a server that speaks HTTP/1.1 only, and a call that goes both ways whose signed events come back as the events of its answer |
| Generator | `blood test codegen` | Reading models, naming, breaking recursive structures, skipping what cannot be generated, rendering; the generated {{ $list($facts.clients.map((c) => c.sdk_id)) }} clients called against a fake `aws.Call`, with the requests and responses of the API references, with service answers recorded in botocore's test suite and, for EventBridgeV2, with answers written from its model; and where those clients send their calls and what they sign for, through the real `aws.Call.Live` |
| C shim under sanitizers | `scripts/check-shim.sh` | `shim.c` driven from C, concurrently, through its timeout and failure paths, past its limits, through its URL rules and the proxy variables, through responses read as they arrive and held back from a reader that takes nothing, through request bodies written piece by piece to servers that read, refuse, do not read or never answer, through HTTP/2 against a peer it plays (requests with and without a body on one connection, a response read as a stream and one nobody reads, an exchange written and read at once, one closed with its body open, an upload refused with the stream reset, a peer that reads nothing, and HTTP/2 asked of a server that speaks HTTP/1.1), under ASan with UBSan and under TSan, linked against CRT builds instrumented the same way. No reports, and no CRT thread left after a runtime is freed. Every server in it speaks plain HTTP: TLS is in the two end-to-end rows below |
| Every client | `scripts/generate.sh --all`, `scripts/check-clients.sh` | All {{ $n($t.generated_services) }} generated services type-check together with the runtime |
| Endpoint rules | `aws.conformance.main` | The {{ $n($facts.conformance.model_tests) }} endpoint tests the AWS models carry pass on the rule set of each of the {{ $n($facts.conformance.models) }} models, and the {{ $n($facts.conformance.package_tests) }} of the generated services pass again on the rule set each generated package carries. Every generated operation is then asked where it goes: [see below](#endpoints) |
| End to end | `scripts/integration.sh` | The {{ $facts.examples.length }} examples against AWS Emulator, where each protocol is spoken by at least one of them |
| AWS itself, without an account | `scripts/check-real-aws.sh` | One request to the real Amazon SQS, signed with credentials AWS does not know. AWS answers `UnrecognizedClientException`: the name was resolved, TLS verified against the system's trust store, the request read and the error decoded |
| From another project | `scripts/check-consumer.sh` | A program outside the workspace adds the runtime, the binding and a client with `blood pkg add`, is refused until it grants their capabilities, then type-checks, builds against an installed CRT and sends a signed request. CI runs it twice on every push: from a tag of a repository made out of the checkout, and from the pushed commit as GitHub serves it. For a pushed tag it runs a third time, by the tag's name |
| The client of any service | `scripts/check-add-client.sh` | New in 0.7.0. The client of Amazon Kinesis is generated into a program outside the workspace, by `scripts/add-client.sh` and by `add` from a clone. A second run changes nothing, a run over an older client says what changed, and the refusals come with their exit statuses, from the generator and through `scripts/add-client.sh`. With the models of a checkout, a model whose shape name is Blood source is refused. The program is type-checked, built against an installed CRT and run against a port nothing listens on: it gets as far as the connection, and no request is sent. In the clone itself the client of KMS is generated as a package |
| The CRT archives | `scripts/package-crt.sh --build`, `scripts/check-prebuilt.sh --install` | New in 0.7.0. The CRT is built and packed the way a release does it, for Linux x86-64 and arm64, macOS arm64 and Windows x86-64. On another machine the installer refuses what it must: a changed archive, changed sums, links, names that lead outside, a manifest that does not match, a system that is too old. Its questions to `gh` are checked against a script that plays `gh`, not against GitHub. Then the archive is installed under `/usr/local`, and a program outside the workspace links against it and runs. Last, `--vendor` unpacks it into the clone, and an example built on it sends one request to the real Amazon SQS. On Windows only the refusals and the `--vendor` steps run. Outside CI, on the pre-release `v0.7.0-rc.1`: the release workflow built, attested and attached the four archives and `SHA256SUMS`, the installer installed the one for Linux x86-64 and a program outside the checkout linked against it, and `gh attestation verify` passed for the archives of Linux, macOS and Windows and refused a wrong tag. No install from the archive of a release has been run on macOS or on Windows outside CI |
| This site's snippets | `blood test examples` | Every snippet of the guide compiles, and the functions they show do what the pages say |

Two of those checks cover the
[pages and the waiters](/guide/pagination-concurrency#pages). `blood test aws` runs the pages and a
waiter of a service written by hand, on a clock that sleeps for no time, and the JMESPath evaluator
on expressions of the waiters of the models. `blood test codegen` reads the marks of a model, and
calls the pages of seven operations and ten waiters of the generated DynamoDB, S3, IAM and EC2
clients against a fake `aws.Call`. No other generated page or waiter is called by a test. The list
example calls the pages of SQS `ListQueues` and DynamoDB `ListTables` against the emulator; no
waiter has met it, and nothing of either has met AWS.

CI runs all of it on every push: see [Contributing and CI](/project/contributing#ci).

## End to end

The examples run against [AWS Emulator](https://github.com/aws/aws-emulator), AWS's own local
emulator. They reach it the way they reach AWS: over TLS, trusting the certificate it publishes
(`AWS_CA_BUNDLE`), with the keys it makes for the run, which the CRT's default chain reads from a
shared credentials file.

It verifies every signature itself, with the signer of the AWS SDK for Rust, and the run ends with a
request signed with another secret, which it has to refuse.

It also enforces what the services enforce, and that found real gaps:

- EventBridge Scheduler there refuses a schedule group without an idempotency token. That was a gap in
  the client, and is why [the client fills tokens in](/guide/idempotency).
- It refuses a schedule whose role does not exist or cannot be assumed by `scheduler.amazonaws.com`.
  That was a gap in the example.
- SNS there delivers to no queue whose policy does not let the topic send.
- STS lets nobody assume a role that does not trust them.

Each protocol is spoken there by at least one example. rpcv2Cbor was the last one to be: the
[EventBridgeV2 example](/guide/examples#eventbridgev2) has run there since AWS Emulator 1.0.1386, and
its calls are the only ones of this protocol that a service has answered. The emulator made the event
bus in the state `CREATING` and showed it `ACTIVE` half a second later, gave back its description and
the time of its creation, listed it, kept its tag, took an event and answered `PUBLISHED`, refused a
second bus of that name with `ResourceAlreadyExistsException` and the status 409, and deleted the
bus. The client took no change for it. That is an emulator's answer, and not AWS's: see
[Limits](/project/limits#protocols).

Answers that are read as they arrive have met the emulator in both forms. The S3 example reads an
object of five megabytes back piece by piece over TLS and compares its SHA-256 with what it sent.
The Bedrock example reads the events of `ConverseStream` and of `InvokeModelWithResponseStream`:
the emulator runs no model, and frames a text of its own in the events of the service.

The S3 example also presigns a `GET` of its first object for
a minute and fetches the URL with the transport of the client, with no key and no header of its
own. The emulator answers 200 with the object, in CI. The same example sends the
[checksum headers](/guide/s3#checksums) with its `PutObject`, `UploadPart` and
`GetObject`, and a CRC32 in place of the `Content-MD5` of 0.4.0 with its `PutObjectTagging` and
`DeleteObjects`, and the emulator takes them. Whether the emulator states a checksum in an answer,
so that one was checked there, has not been looked at. The checksums and the presigned URLs are
otherwise tested against scripted transports: <SourceLink path="aws/checksum_tests.blood" />,
<SourceLink path="aws/checksum_call_tests.blood" />, <SourceLink path="aws/presign_tests.blood" />
and <SourceLink path="codegen/generated_checksum_tests.blood" />.

A request body that is written piece by piece is in the S3 example as well: it writes an object of
3 MiB with `put_object_upload`, in pieces of 64 KiB, reads it back as it arrives and compares the
SHA-256 of what it read with that of what it wrote. No other `_upload` function is called against a
service, and none against a scripted transport: their tests go through a client declared in the
test, in the runtime and in the binding.

Since 0.6.0 that upload ends with [its checksum in a trailer](/guide/s3#trailer-checksums),
since the emulator is reached over TLS, and the emulator takes it. The example also moves an object
of 5 MiB and eleven bytes through the [transfer manager](/guide/s3#transfer-manager): up in two
parts and back in three ranges, checked against the CRC32 S3 states for the whole object. The CI
run of the commit that brought the transfer manager shows both. Nothing else of what is
[new in 0.6.0](/project/limits#met) has met the emulator: no call signed with SigV4A, no
directory bucket, no bucket in another region, no optional endpoint discovery, no call of
`aws.s3control`, no SSO or login profile that is answered with credentials, no copy from another
region.

No call that [goes both ways](/guide/streams#duplex) and no request over HTTP/2 has met the
emulator, or any service: no example makes one. What stands behind them is the transport against
peers the tests play, on the loopback address and without TLS, and the clients against scripted
transports. HTTP/2 over TLS, which is asked for in the handshake, has not been run.

Those two operations of Amazon Bedrock Runtime are the only ones with events that a service has
answered. Amazon S3 `SelectObjectContent` is refused there with `405 MethodNotAllowed`, as S3
refuses it to an account that S3 Select is closed to. No operation of the awsJson and rpcv2Cbor
protocols, where the output of the call comes in a first message, has been sent to it. For those,
and for a stream that falls silent or fails half way, the events have met a scripted server on a
real connection, and no service.

## Endpoint rules {#endpoints}

Where a call goes is decided by the [endpoint rule set](/guide/endpoints) of its service, and the
models carry tests of their rule sets: parameters, and the endpoint or the error they must give. The
package `aws.conformance`, in <SourceLink path="conformance/main.blood" />, is a program that runs
them with the interpreter the clients use, `aws.rules`:

```sh
scripts/fetch-models.sh /tmp/api-models-aws
scripts/generate.sh --all --no-check /tmp/api-models-aws/models /tmp/clients
blood build aws.conformance.main --release -o /tmp/conformance
/tmp/conformance /tmp/api-models-aws/models /tmp/clients
```

It does three things, and fails when any of them finds a difference:

1. **The models' tests on the models.** {{ $n($facts.conformance.model_tests) }} tests on the rule
   sets of {{ $n($facts.conformance.models) }} models: the URL, the properties and the headers of the
   endpoint, or the error.
2. **The same tests on what was generated.** The generator rewrites a rule set when it writes it next
   to a client: without its documentation, with the parameters the model fixes for single operations.
   So the {{ $n($facts.conformance.package_tests) }} tests of the
   {{ $n($facts.conformance.packages) }} generated services run again on the rule set each package
   carries.
3. **Every operation, asked the way a client asks.** Each generated operation is asked where it goes
   for a client that knows its region and nothing else, as `aws.Call.Live` would ask:
   {{ $n($facts.conformance.operations_asked) }} operations by name.
   {{ $n($facts.conformance.services_reaching_every_operation) }} of the
   {{ $n($facts.conformance.services_asked) }} services reach an endpoint for every operation.

The program does a fourth thing, since 0.5.0. A test of a model may list
operation inputs (`operationInputs`): calls, each with the input of an operation, the settings of the
client and the built-ins, that must reach the endpoint of the test. The program runs each as a call.
It finds the parameters the way a client does: what the model fixes for the operation, the members of
the input it binds, what its paths find in the input, read by the runtime's own function for
`operationContextParams`, and the built-ins, the account of the credentials among them. The models
have 656 such inputs in their 14,917 tests. The engineer who wrote this reports that 656 of 656 reach
what their test expects, and that 566 did before the account and the paths were handed over. The
14,917 tests pass as before. `docs/data/conformance.json`, which the other numbers of this page come
from, does not hold the count of the inputs.

An operation that reaches no endpoint that way, and hands the rules members of its input, is asked
again with the values the model's own tests use for them. Some operations are reached only so, as
those of S3 Control, which have the account in their address:

<ul>
<li v-for="entry in $facts.conformance.input_needed" :key="entry.service"><code>{{ entry.service }}</code>: {{ $n(entry.operations) }} operations</li>
</ul>

<template v-if="$facts.conformance.not_reached.length > 0">

And these are not reached, each for a reason the program knows:

<ul>
<li v-for="entry in $facts.conformance.not_reached" :key="entry.service + entry.why"><code>{{ entry.service }}</code>, {{ $n(entry.operations) }} operations: {{ entry.why }}</li>
</ul>

</template>

A service with an operation that reaches no endpoint fails the run.

The numbers of this section are from a CI run of the `main` branch before 0.6.0 was tagged.
With 0.5.0, {{ $n($facts.conformance.services_asked - 1) }} of the
{{ $n($facts.conformance.services_asked) }} services reached an endpoint for every operation: the six
operations of CloudFront KeyValueStore are signed with SigV4A alone, which 0.5.0 did not sign.
See [Limits](/project/limits#sigv4).

CI runs the program in the job that generates every
client: [Contributing and CI](/project/contributing#ci).

## Not verified {#not-verified}

One thing is still **not** verified: a signed request accepted by AWS itself.

The project has no AWS credentials. What CI does on every push, on each platform, is send one request
to the real Amazon SQS with credentials AWS does not know: [`check-real-aws.sh`](/reference/scripts#check-real-aws).
AWS answers `UnrecognizedClientException`, which exercises TLS, the request format and error decoding
against the real service. That the signatures are right rests on the published test vectors, and on
AWS Emulator verifying the requests that are actually sent.

Running `examples.list.main` with real credentials would close that gap. It only reads:

```sh
AWS_REGION=eu-west-1 blood run examples.list.main
```

## What "generated" does and does not mean

{{ $n($t.generated_services) }} clients are generated and type-check. {{ $facts.clients.length }} of
them are called by tests, against a scripted `aws.Call`, and
{{ $word($facts.clients.filter((c) => c.in_examples).length) }} of those by the examples against the
emulator: {{ $list($facts.clients.filter((c) => c.in_examples).map((c) => c.sdk_id)) }}.
For the others, what is known is that the declarations compile against the runtime, that the
runtime's handling of each protocol is tested, and that [their endpoint rules](#endpoints) give the
endpoints the models' own tests expect. Whether every member of every operation of every service
travels as that service expects is not something a type checker can show.

The same holds for the {{ $n($t.event_stream_operations) }} operations that answer with a stream of
events, with one thing to add. The clients with such an operation that tests call are those of
Bedrock Runtime, Lambda and Amazon S3, which speak restJson1 and restXml. No client of an awsJson or
an rpcv2Cbor service with one is checked in. For those two protocols the tests cover the runtime,
which reads the output from the first message of the stream, and what the generator writes, as
text. No test calls a generated client of that kind.

And for the {{ $n($t.duplex_operations) }} operations that are sent events while they answer, less
is known still. One client with such an operation is checked in, Bedrock Runtime: a test writes an
event of that operation into a message and sees the call refused by an `aws.Call` that takes a body
whole, and no test carries the call through. The tests cover the runtime through a client declared for them, and what the
generator writes for a model written for the purpose. The same goes for Kinesis `SubscribeToShard`,
the one operation that asks for its events over HTTP/2: the attribute is tested on a client declared
in a test, and no Kinesis client is checked in.
