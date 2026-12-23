# Research: a native AWS library for Blood

The question was whether Blood can have what Scala has in [zio-aws](https://github.com/zio/zio-aws):
a client for every AWS service, generated from AWS's own service models, that feels native to
the language. And if so, which AWS native library to wrap: the C one, or the Rust one.

Short answers:

- **Yes.** The proof of concept in this repository calls SQS and DynamoDB from Blood through
  clients generated from AWS's Smithy models, and KMS through a client declared by hand.
- **Wrap C, but not an "AWS SDK for C": there is none.** The right target is the **AWS Common
  Runtime (CRT)**, the C libraries most official AWS SDKs sit on. It supplies the transport,
  TLS, request signing and credential resolution.
- **The Rust SDK is the wrong target**, and so is the C++ one. Neither has a C ABI, so each of
  their roughly 21,000 operations would need a hand-made C wrapper.
- **The CRT has no service clients.** Those are generated from the Smithy models into Blood,
  which is how the AWS SDKs for Swift and Kotlin are built too.
- **Blood's metaprogramming does half of the generation.** A deriver writes the client from a
  `service` declaration at compile time, so the generated packages hold declarations only.

Everything below was checked against Blood 0.0.19 and the sources named in [Sources](#sources).

## Blood, as far as this project needs it

Blood is a systems language by Anomaly, MIT licensed, that compiles to native code and
WebAssembly. Its README opens with a warning that matters for any decision made on it: Blood is
*early pre-alpha*, will change with no backward compatibility before 1.0, its ownership checker
has known gaps, and its own cryptography and TLS are unaudited.

Three features carry this project.

**Services and layers.** A function lists the services it uses and the errors it can fail
with. A `service` declares operations, a `layer` implements them, and `provide` wires layers
together at the edge of the program:

```blood
fn greet(queue_url: str) needs { aws.sqs.Sqs } fails { aws.Error } {
    aws.sqs.Sqs.send_message(aws.sqs.SendMessageRequest { queue_url, message_body: "hi" })?
}
```

This is ZIO's `R` and `E` with compiler support: `needs` is the environment, `fails` the error
channel, a layer is a `ZLayer`, and a layer that needs the service it provides is an aspect.

**Derivers.** Blood's metaprogramming is a trait marked `@deriver(...)` whose implementation
is an ordinary Blood function from a reflected declaration (`std.meta.Schema`) to new items
(`std.meta.DerivePlan`). A deriver can reflect on a `service`, read attributes on its
operations, and emit functions and layers. `blood show --expanded` prints what it wrote. Two
limits shaped the design:

- A deriver is pure. It cannot read a file, so it cannot read a Smithy model. Turning models
  into Blood declarations takes a separate program.
- A layer written by a deriver cannot hold state or fail while starting, so the derived client
  delegates to a hand-written service (`aws.Call`) that can.

**C FFI.** An `extern service` binds C symbols. The package manifest lists the symbols it may
bind, its C sources and its link flags, and a program must grant the capability explicitly
(`Dep { name: "aws.crt", allow_ffi: true }`). Slices cross as pointer and length, handles as
`std.ffi.MutPtr<u8>`. A layer of an FFI package can only be provided from `main` or a test of
a package that granted the capability. A blocking C call holds the worker thread it runs on.

Blood also ships an HTTP client (`pkg/http`). It was not used: it has no proxy support, and
its TLS stack is the unaudited one the README warns about.

## What zio-aws does

zio-aws is "an AWS wrapper for ZIO for all AWS services, built on the AWS Java SDK v2". Its sbt
code generator reads the service models in the `aws/aws-sdk-java-v2` repository and writes one
module per service. Each module wraps the Java SDK's async client:

| zio-aws | What it is |
|---|---|
| `AwsConfig` | One configuration layer shared by every service client |
| `zio-aws-netty`, `-http4s`, `-akka-http`, `-crt-http` | The HTTP client, chosen as a layer |
| `Ec2.live: ZLayer[AwsConfig, Throwable, Ec2]` | One generated service per AWS service |
| `Ec2.describeRegions(request): ZIO[Ec2, AwsError, ...]` | One wrapper per operation |
| `AwsCallAspect`, attached with `@@@` | Logging, metrics, retries around every call |
| `ZStream` | Pagination, byte streams, event streams |

The Java SDK underneath does the real work: protocols, signing, credentials, endpoints,
retries. Blood has no such SDK to wrap, so a Blood library has to supply that layer itself.
That is what makes the choice of native library the central question.

## Which native library

| Candidate | What it offers | As an FFI target |
|---|---|---|
| **AWS CRT** (`aws-c-common`, `-cal`, `-io`, `-http`, `-auth`, `-sdkutils`, s2n-tls, AWS-LC) | HTTP/1.1 and HTTP/2 client with connection pools and proxy support, TLS, SigV4 and SigV4a signing, the default credential chain (environment, profiles, assume-role, web identity, ECS, IMDS), endpoint rule engine, retry strategies | C99 with a plain C ABI and reference-counted handles. Callback driven. **Chosen.** |
| AWS SDK for C++ | Clients for every service | C++ ABI: mangled names, STL types, exceptions. Needs a C wrapper per operation. |
| AWS SDK for Rust | Clients for every service, generated by smithy-rs | No C ABI. Async on tokio. Needs a Rust wrapper crate exporting `extern "C"` functions per operation, and carries a second runtime into the process. |
| `aws-crt-ffi` | A thin C facade over parts of the CRT | Has credentials and signing, but no HTTP client and no default credential chain. Too thin. |
| Pure Blood | Blood's `pkg/http` and crypto | No proxy support; unaudited TLS. A SigV4 signer in pure Blood is cheap, and this repository has one. |

The CRT is what `aws-crt-java`, `aws-crt-python`, `aws-crt-swift`, `aws-crt-kotlin` and others
bind. Binding it puts Blood in the same position as those languages: the hard, security
sensitive parts are AWS's own code, kept current by AWS.

The Rust and C++ SDKs look attractive because they already have every service client. But the
client code is the cheap part: it is generated from models. Wrapping those SDKs means
generating a C wrapper *and* a Blood binding for every operation, marshalling every structure
across the boundary twice, to reuse code that is itself generated from the same models. It is
less work to generate Blood directly.

So the user's guess was right in spirit: C is the target. The correction is that the C
libraries give a runtime, not clients.

## Where the clients come from

AWS publishes the model of every service as Smithy JSON in
[`aws/api-models-aws`](https://github.com/aws/api-models-aws). The snapshot used here (commit
`b62fee3`, 2026-12-22) holds:

- 459 services, 20,978 operations, 154,086 shapes
- 4,088 paginated operations, 262 operations with waiters, 1,332 unions, 71 document shapes,
  41 event stream unions, 26 streaming blobs, 36 operations with HTTP checksums
- authentication: SigV4 for 457 services, SigV4a for 6, bearer tokens for 5

A client has to speak the wire protocol its service declares. Taking each service's preferred
protocol for an SDK without CBOR support:

| Protocol | Services | Operations | In this proof of concept |
|---|---:|---:|---|
| restJson1 | 274 (59.7%) | 10,755 (51.3%) | no |
| awsJson1_1 | 102 (22.2%) | 5,655 (27.0%) | **yes** |
| awsJson1_0 | 55 (12.0%) | 1,720 (8.2%) | **yes** |
| awsQuery | 15 (3.3%) | 1,197 (5.7%) | no |
| rpcv2Cbor only | 8 (1.7%) | 320 (1.5%) | no |
| restXml | 4 (0.9%) | 462 (2.2%) | no |
| ec2Query | 1 (0.2%) | 869 (4.1%) | no |

The two awsJson protocols are one protocol with two content types: every operation is a
`POST /` with an `X-Amz-Target` header and a JSON body. They cover 157 services and 7,375
operations (34% and 35% of the totals), including DynamoDB, SQS, KMS, ECS, Kinesis, Step
Functions, Secrets Manager, SSM and CloudWatch Logs. restJson1 is the largest gap; S3 is
restXml.

## The design

```text
        your code            needs { aws.sqs.Sqs }
            |
   aws.sqs.Sqs.Live          derived at compile time from the service declaration
            |
        aws.Call             one operation: send(Request) -> HttpResponse
            |                layers: Call.Live(config), Call.Retry(policy), Call.Logged
     +------+------+
     |             |
 aws.Signer   aws.Transport  pure Blood interfaces
     |             |
     +------+------+
            |
      aws.crt.Live           Blood over C: aws/crt/shim.c
            |
        AWS CRT              aws-c-http, aws-c-auth, s2n-tls, AWS-LC (static)
```

**Generated code is declarations only.** A service package holds structures, enums, error
code constants, and one annotated `service`:

```blood
@derive(aws.Client)
@aws.api(sdk_id: "SQS", endpoint_prefix: "sqs", signing_name: "sqs", protocol: "awsJson1_0",
         target_prefix: "AmazonSQS", version: "2012-11-05")
pub shareable service Sqs {
    @aws.op(name: "SendMessage")
    fn send_message(input: SendMessageRequest) -> SendMessageResult fails { aws.Error }
    // ...
}
```

The `aws.Client` deriver writes `Sqs.Live` from that: for each operation, a body that
serializes the input, sends it through `aws.Call` and decodes the output. All protocol logic
is hand-written Blood in the `aws` package, in one place, tested once. `blood show --expanded`
prints what the deriver wrote, here for the two-operation KMS service of
`examples/handwritten.blood`:

```blood
// @derive examples.handwritten.Kms.Live
layer Live: examples.handwritten.Kms needs { aws.Call } {
    fn generate_random(v0: examples.handwritten.GenerateRandomRequest) -> examples.handwritten.GenerateRandomResponse fails { aws.Error } {
        aws.internal.call_json<examples.handwritten.GenerateRandomRequest, examples.handwritten.GenerateRandomResponse>(api(), "GenerateRandom", v0)?
    }
    fn list_keys(v0: examples.handwritten.ListKeysRequest) -> examples.handwritten.ListKeysResponse fails { aws.Error } {
        aws.internal.call_json<examples.handwritten.ListKeysRequest, examples.handwritten.ListKeysResponse>(api(), "ListKeys", v0)?
    }
}
```

This split has a consequence zio-aws does not have: **a service can be declared by hand.**
`examples/handwritten.blood` declares two KMS operations and their shapes in about forty lines and
gets a working client, with no generator involved.

**The generator is a Blood program** (`codegen/`), because a deriver cannot read files. It
reads a Smithy model and writes the package above. Its choices, briefly:

- A structure member is `Option<T>` unless the model marks it required, and a union is a
  structure of optional members. AWS adds members and union variants to live services, so a
  client must tolerate ones it does not know.
- A string enum is an open newtype with named constants, not a closed `enum`, for the same
  reason.
- A generated structure never derives `Copy`, even when every member copies today: a model
  update that adds a string would otherwise break its callers. `blood-lint.json` turns the
  matching lint advice off.
- A structure that contains itself is broken up with `aws.Boxed<T>`.
- A timestamp is an `aws.Timestamp`, sent as epoch seconds, unless its model asks for the
  `date-time` format; then it is an `aws.DateTime`, sent as an RFC 3339 string. Both read
  either form.
- Operations that stream are skipped rather than generated wrongly, and a model the generator
  cannot get right is refused with the reason.

**Mapping to zio-aws:**

| zio-aws | Here |
|---|---|
| `AwsConfig` | `aws.Config` (region, endpoint override) given to `aws.Call.Live(config)` |
| HTTP client layer | `aws.Transport`, provided by `aws.crt.Live(options)` |
| credentials provider in `AwsConfig` | `aws.CredentialsProvider`; the CRT's default chain, or `CredentialsProvider.Static` |
| `Sqs.live` | `aws.sqs.Sqs.Live` |
| `Sqs.sendMessage(req): ZIO[Sqs, AwsError, ...]` | `aws.sqs.Sqs.send_message(req)` in a function that `needs { aws.sqs.Sqs } fails { aws.Error }` |
| `AwsCallAspect` with `@@@` | wrapping layers: `aws.Call.Retry(policy)`, `aws.Call.Logged` |
| `AwsError` | `aws.Error` with kind, code, message, HTTP status, request id, retryable flag |
| a stub service for tests | any other layer of the service, or a fake `aws.Call` underneath every service |

**The C boundary** is one file, `aws/crt/shim.c`. The CRT is callback driven; the shim turns
each operation into one blocking call with a deadline: start a runtime, send a request, sign a
request, resolve credentials, free. The points that needed care:

- State shared with a CRT callback is reference counted, so a call that gives up at its
  deadline never frees memory a late callback will touch.
- Signing with the default chain keeps the credentials inside C. They only cross into Blood
  when a program asks for them.
- Header names and values are checked for line breaks on both sides of the boundary.
- `blood_aws_runtime_free` waits until the CRT's threads are gone. Without that, a program
  that exits right after its last call races the CRT's own exit-time cleanup.

**Two signers.** `aws.crt.Live` signs with the CRT. `aws.Signer.SigV4` signs in pure Blood
with `std`'s SHA-256 and HMAC. The tests sign the same requests with both and require
identical output, so each checks the other, and both are checked against AWS's published
SigV4 test vectors.

## What was verified

The README lists the commands. In summary:

- Unit tests of the runtime against a scripted transport, with no network.
- AWS's published SigV4 test vectors, on both signers.
- The shim driven from C under AddressSanitizer, UndefinedBehaviorSanitizer and
  ThreadSanitizer, linked against CRT builds instrumented the same way. ThreadSanitizer is what
  found the exit-time race described above.
- The generated SQS and DynamoDB clients and the hand-declared KMS client, end to end against
  the moto emulator. moto accepts any signature, so the run goes through a proxy that
  recomputes each request's signature with botocore, the signer of boto3 and the AWS CLI, and
  refuses a mismatch.
- Requests to the real SQS and KMS endpoints through an HTTPS proxy with a custom CA bundle.

One thing could not be verified here: a signed request accepted by AWS. The sandbox this was
built in has no AWS credentials. The real endpoints answered `UnrecognizedClientException`,
which shows that TLS, the proxy path, the request format and error decoding work against the
real services. That the signatures are right rests on the published test vectors and on
botocore computing the same ones for the requests actually sent.

## How far the generator carries

Only SQS and DynamoDB are checked in. `scripts/generate.sh --all` generates every service the
generator supports into a scratch workspace and type-checks them together. On the model
snapshot above:

- **All 157 awsJson services generate**: 7,371 operations, 23,206 structures and unions,
  4,003 enums and 2,540 error codes, in 518,000 lines of Blood. The other 302 services are
  refused by protocol, with a message that says so. Going through all 459 models takes four
  seconds.
- **156 of the 157 type-check.** The exception is `odb` (Oracle Database@AWS). Two of its
  structures have 104 members, and expanding `@derive(std.Json)` for them runs past the step
  budget of Blood's JSON deriver (`@budget(max_steps: 2000000)` in `std/meta/json.blood`). No
  attribute in generated code can raise it. Across all 459 services five structures have more
  than a hundred members, in ODB, Security Hub and QuickSight, so an SDK needs either a larger
  budget upstream or hand-written JSON code for wide structures.
- Four operations are skipped, all event streams: CloudWatch Logs `GetLogObject` and
  `StartLiveTail`, HealthLake `UpdateProfileWithAgent`, Kinesis `SubscribeToShard`.
- 23 members in 13 services close a cycle of structures and are boxed.
- 17 services have timestamps in the `date-time` format; they get `aws.DateTime`.
- AWS member names often collide with Blood keywords: `type` 576 times, `region` 83, `scope`
  77, `service` 51, `namespace` 48. They are written as raw identifiers (`r#type`).
- Type-checking the 156 together takes two minutes on four cores. One package per service
  keeps that cost away from a program that uses three of them.

Known gaps in what is generated, beyond the protocols:

- 451 members are idempotency tokens, which an SDK fills in when the caller leaves them
  unset. Nothing fills them in here.
- A union is a structure of optional members. Nothing checks that exactly one is set.
- A required member missing from a response decodes as its zero value, not as an error.

## What Blood made easy, and what it made hard

Observed on 0.0.19; a pre-alpha language will move on most of these.

Easy:

- Services and layers fit an SDK well. Test doubles need no mocking library: the runtime's own
  tests replace `aws.Transport` with a scripted layer, and `std.sys.Clock.Test` makes retry
  backoff run on a virtual clock.
- The deriver removed all per-operation code from the generated packages.
- The C FFI was uneventful: slices, out-parameters and opaque handles map directly, and the
  manifest lists exactly which symbols a package may bind.
- The generator, a 1,700-line Blood program, turns the largest model (SageMaker, 4.3 MB, 454
  operations) into a package in 50 milliseconds.

Hard:

- **A deriver cannot read files, and a derived layer cannot hold state.** Hence the separate
  generator, and the `aws.Call` service underneath every derived client.
- **The JSON deriver's step budget** rules out structures of about a hundred members, as above.
- **`Box<T>` has neither `std.Json` nor `std.Default`**, so recursive structures needed a
  wrapper type in the runtime, `aws.Boxed<T>`.
- **A blocking C call holds its worker thread.** The CRT is asynchronous underneath, but the
  shim has to block until the CRT answers.
- **An FFI layer can only be provided from `main` or a test** of a package that was granted
  the capability. That is a sound rule, and it means a library cannot hide the CRT behind a
  convenience function: every program wires `aws.crt.Live` itself.
- **One file that does not parse refuses the whole workspace**, including the generator that
  would regenerate that file. `scripts/generate.sh` builds the generator in a workspace of
  its own for that reason.
- **`blood test` only type-checks what its tests reach.** `blood check` is the gate, and the
  scripts here run it.

## From proof of concept to SDK

In rough order of value:

1. **restJson1**, then restXml, awsQuery and ec2Query. Each is a new module beside
   `aws/json_protocol.blood` and new traits for the generator to carry over (`@http`,
   `@httpLabel`, `@httpQuery`, `@httpHeader`, `@httpPayload`). restJson1 alone takes coverage
   from 35% to 86% of operations.
2. **Endpoint rules.** The proof of concept builds `https://{prefix}.{region}.{suffix}`.
   Every model carries an endpoint rule set covering FIPS, dual stack and service quirks, and
   the CRT already has the engine that evaluates them (`aws-c-sdkutils`).
3. **Typed errors.** Each operation lists its errors in the model. Blood's `fails { }` rows
   could carry them per operation instead of one `aws.Error` matched by code.
4. **Streaming.** S3 object bodies and event streams need the transport to hand over bytes as
   they arrive instead of whole bodies. The CRT has `aws-c-event-stream` and `aws-c-s3`.
5. **Pagination and waiters**, generated from the `paginated` and `waitable` traits, and
   idempotency tokens filled in from the `idempotencyToken` trait.
6. **Non-blocking FFI.** A call currently holds a Blood worker thread until the CRT answers.
   The CRT's callbacks should complete a Blood task instead.
7. **The rest of the CRT**: standard and adaptive retry strategies with retry quotas, SigV4a,
   flexible checksums, and the SSO and login credential providers. The CRT has both
   providers, but its default chain does not reach them yet: the profile provider in
   aws-c-auth 1.2.1 marks SSO and login profiles "not yet supported".
8. **macOS and Windows.** Only the Linux link settings exist. The CRT supports all three.
9. **Distribution.** The CRT is built from source by a script today. Blood's package story
   for prebuilt native libraries is still forming.

The main risk is Blood itself: pre-alpha, with an FFI and capability model that may change.
The split used here limits the exposure. The FFI surface is twelve C functions, the generated
packages contain no logic, and the generator's output format is the only contract between
them.

## Sources

- Blood: <https://github.com/anomalyco/blood> at tag `v0.0.19` (README, `docs/`, `std/`,
  `pkg/`, and the toolchain's bundled language reference)
- zio-aws: <https://github.com/zio/zio-aws> (README, `docs/wrappers.md`, `docs/aspects.md`)
- AWS service models: <https://github.com/aws/api-models-aws>
- AWS CRT: <https://github.com/awslabs/aws-c-common>, <https://github.com/awslabs/aws-c-cal>,
  <https://github.com/awslabs/aws-c-io>, <https://github.com/awslabs/aws-c-compression>,
  <https://github.com/awslabs/aws-c-http>, <https://github.com/awslabs/aws-c-sdkutils>,
  <https://github.com/awslabs/aws-c-auth>, <https://github.com/aws/s2n-tls>,
  <https://github.com/aws/aws-lc>
- `aws-crt-ffi`: <https://github.com/awslabs/aws-crt-ffi>
- SDKs generated from Smithy models over the CRT: <https://github.com/awslabs/aws-sdk-swift>
  with <https://github.com/smithy-lang/smithy-swift> and
  <https://github.com/awslabs/aws-crt-swift>; <https://github.com/awslabs/aws-sdk-kotlin> with
  <https://github.com/smithy-lang/smithy-kotlin> and <https://github.com/awslabs/aws-crt-kotlin>
- moto, the emulator used for end-to-end runs: <https://github.com/getmoto/moto>
