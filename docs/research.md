# Research: a native AWS library for Blood

The question was whether Blood can have what Scala has in [zio-aws](https://github.com/zio/zio-aws):
a client for every AWS service, generated from AWS's own service models, that feels native to
the language. And if so, which AWS native library to wrap: the C one, or the Rust one.

Short answers:

- **Yes.** The library in this repository calls S3, EC2, IAM, STS, SQS, SNS,
  DynamoDB, Lambda, Bedrock Runtime, EventBridge Scheduler and EventBridgeV2 from Blood
  through clients generated from AWS's Smithy models, and KMS through a client declared by
  hand. The same generator writes a client for every one of AWS's 459 services, with 99.9%
  of all operations, and all 459 type-check.
- **Wrap C, but not an "AWS SDK for C": there is none.** The right target is the **AWS Common
  Runtime (CRT)**, the C libraries most official AWS SDKs sit on. It supplies the transport,
  TLS, request signing and credential resolution.
- **The Rust SDK is the wrong target**, and so is the C++ one. Neither has a C ABI, so each of
  their roughly 21,000 operations would need a hand-made C wrapper.
- **The CRT has no service clients.** Those are generated from the Smithy models into Blood,
  which is how the AWS SDKs for Swift and Kotlin are built too.
- **Blood's metaprogramming does half of the generation.** Derivers write the client from a
  `service` declaration, and the code that puts each member of a request in its place, at
  compile time. The generated packages hold declarations only.

Everything below was checked against Blood 0.0.19, which the first release was written against,
and the sources named in [Sources](#sources). The project moved to Blood 0.0.22 after that, and
then to 0.0.23: what [the first move](#what-blood-0-0-22-changed) and
[the second](#what-blood-0-0-23-changed) changed is one short section each.

## Blood, as far as this project needs it

Blood is a systems language by Anomaly, MIT licensed, that compiles to native code and
WebAssembly. Its README opens with a warning that matters for any decision made on it: Blood is
*early pre-alpha*, will change with no backward compatibility before 1.0, its ownership checker
has known gaps, and its own cryptography and TLS are unaudited.

Three features carry this project, and a fourth decides how it can be handed out.

**Services and layers.** A function lists the services it uses and the errors it can fail
with. A `service` declares operations, a `layer` implements them, and `provide` wires layers
together at the edge of the program:

```blood
fn greet(queue_url: str) needs { aws.sqs.Sqs } fails { aws.Error } {
    let _ = aws.sqs.Sqs.send_message(aws.sqs.SendMessageRequest {
        queue_url: queue_url.clone(),
        message_body: "hi",
    })?
}
```

This is ZIO's `R` and `E` with compiler support: `needs` is the environment, `fails` the error
channel, a layer is a `ZLayer`, and a layer that needs the service it provides is an aspect.

**Derivers.** Blood's metaprogramming is a trait marked `@deriver(...)` whose implementation
is an ordinary Blood function from a reflected declaration (`std.meta.Schema`) to new items
(`std.meta.DerivePlan`). A deriver can reflect on a `service` or a structure, read attributes
on its operations and members, and emit functions, trait implementations and layers.
`blood show --expanded` prints what it wrote. Three limits shaped the design:

- A deriver is pure. It cannot read a file, so it cannot read a Smithy model. Turning models
  into Blood declarations takes a separate program.
- A layer written by a deriver cannot hold state or fail while starting, so the derived client
  delegates to a hand-written service (`aws.Call`) that can.
- A trait method is pure too: it cannot ask for a service. Code derived into a trait
  implementation can compute, but it cannot draw a random number. That decided how
  [idempotency tokens](#idempotency-tokens) are made.

**C FFI.** An `extern service` binds C symbols. The package manifest lists the symbols it may
bind, its C sources and its link flags, and a program must grant the capability explicitly
(`Dep { name: "aws.crt", allow_ffi: true }`). Slices cross as pointer and length, handles as
`std.ffi.MutPtr<u8>`. A layer of an FFI package can only be provided from `main` or a test of
a package that granted the capability. A C call keeps the worker thread it runs on until it
returns.

**Packages.** Blood has no registry. A dependency is a Git repository at a tag, a branch or
a commit (`blood pkg add github:owner/repo@v1.0.0`, with `--path` for a folder of it), and
publishing a library is pushing it and tagging it. Packages travel as source: `blood pkg`
puts the files under `.blood/pkgs/` of the program, `package.lock` pins the commit and a
BLAKE3 hash of them, and the compiler builds them with the program. The hundred or so
packages of Blood's own repository (`http`, `tls`, `cbor`, `csv`) come the same way, at the
tag of the compiler; only the standard library ships compiled. A fetched package has no
capability it was not handed: reading the clock or the environment takes a `caps` entry on
the `Dep` that names the package, on every edge of the dependency graph, and C code takes
`allow_ffi`. C sources are compiled on the user's machine, against libraries that have to
be there already, inside the package or under a few system trees such as `/usr/local/lib`.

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
| **AWS CRT** (`aws-c-common`, `-cal`, `-io`, `-http`, `-auth`, `-sdkutils`, s2n-tls, AWS-LC) | HTTP/1.1 and HTTP/2 client with connection pools and proxy support, TLS, SigV4 and SigV4A signing, the default credential chain (environment, profiles, assume-role, web identity, ECS, IMDS), endpoint rule engine, retry strategies | C99 with a plain C ABI and reference-counted handles. Callback driven. **Chosen.** |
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

So the question's premise was right in spirit: C is the target. The correction is that the C
libraries give a runtime, not clients.

## Where the clients come from

AWS publishes the model of every service as Smithy JSON in
[`aws/api-models-aws`](https://github.com/aws/api-models-aws). The snapshot used here (commit
`b62fee3`, 2026-12-22) holds:

- 459 services, 20,978 operations, 154,086 shapes
- 4,088 paginated operations, 262 operations with waiters, 1,332 unions, 71 document shapes,
  41 event stream unions, 26 streaming blobs, 36 operations with HTTP checksums
- authentication: SigV4 for 457 services, SigV4A for 6, bearer tokens for 5

A client has to speak the wire protocol its service declares. Taking for each service the
protocol the generator prefers, which leaves rpcv2Cbor to the services that speak nothing
else:

| Protocol | Services | Operations | Generated here |
|---|---:|---:|---|
| restJson1 | 274 (59.7%) | 10,755 (51.3%) | **274 services, 10,755 operations** |
| awsJson1_1 | 102 (22.2%) | 5,655 (27.0%) | **102 services, 5,655 operations** |
| awsJson1_0 | 55 (12.0%) | 1,720 (8.2%) | **55 services, 1,720 operations** |
| restXml | 4 (0.9%) | 462 (2.2%) | **4 services, 462 operations** |
| awsQuery | 15 (3.3%) | 1,197 (5.7%) | **15 services, 1,197 operations** |
| ec2Query | 1 (0.2%) | 869 (4.1%) | **1 service, 869 operations** |
| rpcv2Cbor only | 8 (1.7%) | 320 (1.5%) | **8 services, 320 operations** |
| **All** | **459** | **20,978** | **459 services, 20,978 operations (all of them)** |

The two awsJson protocols are one protocol with two content types: every operation is a
`POST /` with an `X-Amz-Target` header and a JSON body. The two REST protocols share everything
but the format of the body: an operation is a method and a path pattern, and each member of
its input and output has a place in the HTTP message. A label of the path, a query parameter,
a header, the status code, the whole body, or one member of a JSON or XML document.

The form-encoded pair, awsQuery and ec2Query (IAM, STS, SNS, RDS, CloudFormation, EC2: 16
services and a tenth of all operations), is the oldest: every operation is a `POST /` whose
body is a form, `Action=CreateRole&Version=2010-05-08&RoleName=…`, with the members of nested
structures, lists and maps spelled into the keys (`Tags.member.1.Key`, `Filter.1.Value.2`).
The answer is XML, which the restXml reader already reads. The two differ in how they name
keys and number lists, and in the document an error comes in.

The newest is rpcv2Cbor, Smithy's own RPC protocol: a `POST` to
`/service/{Service}/operation/{Operation}` with one CBOR map each way, and nothing in a
header or the query string. 49 services offer it, 41 of them next to awsJson, and the eight
that speak nothing else are new ones: EventBridgeV2, CloudWatch Omni, AWS Context.

Every operation is generated. The last one was SageMaker Runtime HTTP/2
`InvokeEndpointWithBidirectionalStream`, whose events carry members in the headers of their
message. A stream of events in an answer is read, in all of the protocols that have one, and the
ten operations that are sent events while they answer are generated as calls that go both ways,
over HTTP/2. None of those ten has been sent to a service.

## The design

```text
        your code            needs { aws.s3.S3 }
            |
     aws.s3.S3.Live          derived at compile time from the service declaration
            |
        aws.Call             send(Request) -> HttpResponse, and token() -> str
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
        aws.internal.call_json<examples.handwritten.GenerateRandomRequest, examples.handwritten.GenerateRandomResponse>(api(), "GenerateRandom", "", "", v0)?
    }
    fn list_keys(v0: examples.handwritten.ListKeysRequest) -> examples.handwritten.ListKeysResponse fails { aws.Error } {
        aws.internal.call_json<examples.handwritten.ListKeysRequest, examples.handwritten.ListKeysResponse>(api(), "ListKeys", "", "", v0)?
    }
}
```

This split has a consequence zio-aws does not have: **a service can be declared by hand.**
`examples/handwritten.blood` declares two KMS operations and their shapes in about forty lines and
gets a working client, with no generator involved.

**A REST operation is declarations too.** Where a member travels comes from the model's
`@http*` traits. The generator carries them over as `@aws.Http(...)` attributes, and three
more derivers turn them into code: `aws.RestInput` writes `bind`, which puts each member of an
input in its place of the request, `aws.RestOutput` writes `unbind`, which reads each member
of an output from the response, and `aws.HttpValue` says how a value is written in a path, a
query string or a header.

```blood
@derive(aws.RestInput, Default)
pub struct DeleteScheduleInput {
    @aws.Http(label: "Name")
    pub name: str
    @aws.Http(query: "groupName")
    pub group_name: Option<str> = .None
    @aws.Http(query: "clientToken", token: true)
    pub client_token: Option<str> = .None
}

// in the service:
@aws.op(name: "DeleteSchedule", method: "DELETE", uri: "/schedules/{Name}")
fn delete_schedule(input: DeleteScheduleInput) -> DeleteScheduleOutput fails { aws.Error }
```

and what the deriver writes for it:

```blood
// @derive aws.scheduler.RestInput_for_DeleteScheduleInput
impl aws.RestInput for DeleteScheduleInput {
    fn bind(v0: DeleteScheduleInput, mut v1: aws.HttpParts) {
        aws.internal.put_label<str>(mut v1, "Name", v0.name)
        aws.internal.put_query<std.Option<str>>(mut v1, "groupName", v0.group_name);
        {
            let v2: std.Option<str> = aws.internal.or_token(mut v1, v0.client_token)
            aws.internal.put_query<std.Option<str>>(mut v1, "clientToken", v2)
        }
    }
}
```

**XML is S3's body format, and Blood's standard library has none.** The runtime has a reader
and a writer (`aws/xml.blood`) and an `aws.Xml` deriver that does for XML what `std.Json` does
for JSON: element names, attributes, namespaces, lists with or without an element around them,
maps. With the restXml protocol on top it comes to about 1,200 lines.

Blood's repository has an `xml` package, a token scanner, and a `cbor` package. The runtime
uses neither. It depends on no package at all, so a program that adds `aws` fetches one
thing; and the larger part of the work, a deriver that maps a structure onto elements or onto
a map, is in neither of them. Building the reader and the writer on those packages was not
tried.

**CBOR is the body format of rpcv2Cbor, and the standard library has none of that either.**
`aws/cbor.blood` reads and writes it (RFC 8949: the integers, floats of 16, 32 and 64 bits,
byte and text strings of definite and indefinite length, arrays, maps, tags, the simple
values, with a bound on nesting), and an `aws.Cbor` deriver makes a structure a map with one
pair for each member. A timestamp is tag 1 on epoch seconds and a blob a byte string, so the
`@http*`, `timestampFormat` and `jsonName` traits of a model mean nothing here, and the
generator ignores them for such a service. A thousand lines with the protocol, which is
small: one request shape, and an error named by the `__type` of its body. The protocol
cannot carry a document, and a model with a `bigInteger` or `bigDecimal` in a body would be
refused; no model of a CBOR service has either.

**How a call is authenticated is the model's to say.** `@aws.api(auth: ...)` carries it:
`sigv4`, which is what nearly every service takes; `bearer`, for the two services that take
a token in the `Authorization` header and nothing else, CodeCatalyst among them; and `none`
on the 49 operations a caller makes before having credentials (STS
`AssumeRoleWithWebIdentity`, the sign-in operations of Cognito and IAM Identity Center),
which are sent without a signature and without asking for credentials. A token comes from a
layer, `aws.Call.Bearer(signing_name, token)`, provided after `Call.Live` for one service: it
can also hand a token to a service that takes either a signature or a token, as Amazon
Bedrock does with its API keys. A token is only sent over HTTPS.

**S3 is where the general rules stop.** What it needed beyond restXml:

- The bucket is part of the address, not of the path: `bucket.s3.eu-west-1.amazonaws.com`
  when the name can be a host label, the first segment of the path when it cannot or when the
  endpoint is overridden. The client takes the bucket out of the path and hands it to S3's
  [endpoint rules](#endpoints), which decide.
- S3 computes a signature from the path as it was sent, where every other service tidies the
  path and encodes each segment once more, and it wants the SHA-256 of the body in a signed
  header. Both signers do that for S3's signing names.
- Some operations are refused without a checksum of the body. Up to 0.4.0 the client sent
  `Content-MD5` for those. Since 0.5.0 it sends a CRC32, as the AWS SDKs do, also with a request
  of an operation that takes a checksum and does not require one; it sends the checksum of the
  algorithm a request names, and checks the body of an answer against the checksum the answer
  states. Since 0.6.0 a body that is written piece by piece to S3 over HTTPS ends with its checksum in a
  trailer (`aws-chunked`).
- S3 answers some calls, `CompleteMultipartUpload` among them, with 200 and then an error
  document. That is the failure of the call, not its result. Up to 0.4.0 `Call.Retry` did not
  send such a request again: it had seen a 200. Since 0.5.0 a retry
  layer looks for such a document in the answer to a call whose output is read from XML, and
  sends the call again when the code of the error is a retryable one.
- An error may have no body at all (the answer to a `HEAD`), and then its status names it.

### Endpoints

The first versions built `https://{prefix}.{region}.{partition suffix}` and put an S3 bucket
in front. The endpoint tests in the models show how far that goes: for 102 of the 459
services it is the wrong host in some partition, and for 95 of them in the commercial one.
IAM, Route 53, CloudFront and WAF have one endpoint for a partition and are signed for a
fixed region; newer services live under `api.aws`; some have a region in their name that is
not the caller's.

Every model says where its service lives, as a `smithy.rules#endpointRuleSet`: a decision
tree whose conditions call a dozen functions (`isSet`, `stringEquals`, `aws.partition`,
`parseURL`, `aws.parseArn`, `substring`, `isValidHostLabel`, ...) and whose leaves are an
endpoint, with the URL, what to sign for and headers to add, or an error. The client now
evaluates them:

- **The interpreter is Blood**, `aws.rules`: 800 lines with the table of partitions. The CRT
  has an engine for the same language (`aws-c-sdkutils`), and binding it was the plan. An
  interpreter in the runtime won because it needs no FFI, so the endpoint of a call can be
  tested with a scripted transport like everything else in the runtime, and because the
  models bring their own tests to hold it to.
- **The rule set travels with the client.** The generator writes it into the package as a
  function returning the JSON document, without its documentation
  (`aws/sqs/endpoint_rules.blood`), and `@aws.api(..., endpoint_rules: aws.sqs.endpoint_rules)`
  names it. The 459 rule sets come to 2 MB; a program carries those of the services it uses.
- **`aws.Call.Live` asks the rules for every call.** `aws.Config` supplies what the SDKs call
  built-ins: the region, `use_fips`, `use_dual_stack` and `endpoint_url`. The answer is the
  URL, the region and the name to sign for when the endpoint names them, and headers. Since
  0.5.0 the account of the credentials and `account_id_endpoint_mode` are built-ins too.
- **Parameters that belong to one operation** come from the model in two ways. What it fixes
  (`smithy.rules#staticContextParams`: 413 values on 396 operations of 11 services, such as
  the control or the data plane of a Kinesis operation) the generator adds to the document,
  under `operationParams`. What it binds to a member of the input
  (`smithy.rules#contextParam`: 438 members in 12 services, all strings) becomes a generated
  function from the input to the parameters, which `@aws.op(..., endpoint_params: ...)` names
  and the client calls. A parameter no rule looks at is not passed: S3 binds `Key` and
  `Prefix`, and its rules use neither.
- **A host prefix the rules already apply is dropped.** S3 Control's operations carry the
  host prefix `{AccountId}.`, and its rules put the account in front of the host too. A
  client that did both would send to `account.account.s3-control...`; botocore removes the
  prefix for the same reason.
- **An endpoint the client cannot sign for is refused.** The rules offer ways of signing in
  their order of preference. Since 0.6.0 the client knows `sigv4`, `sigv4a` and
  `sigv4-s3express`. It takes `sigv4` where an endpoint offers it, the CRT signs SigV4A, and a
  layer, `aws.Call.S3Express`, asks for the session of a directory bucket. A way of signing of
  another name fails the call with `UnsupportedAuth` before anything is sent. Up to 0.5.0 that
  was what a Multi-Region Access Point and a directory bucket failed with.

Two choices differ from the SDKs. With `endpoint_url` an S3 bucket always goes in the path,
because an emulator or a proxy seldom answers under `bucket.its-host`; the SDKs would need
`forcePathStyle` for that. (Since 0.6.0 `s3_addressing_style: .Virtual` puts it in the host name.) And up to 0.4.0 the rules never got the account of the credentials
or an account endpoint mode, so DynamoDB and EventBridgeV2 stayed on their regional endpoints.
Since 0.5.0 they get both, and a call to DynamoDB, DynamoDB Streams,
EventBridgeV2 or Kinesis goes to the endpoint of the account when the credentials name one:
[The endpoint of an account](/guide/endpoints#account).

Up to 0.4.0 the cost was the JSON parser's: the document was parsed again for every call.
Measured on a release build, resolving took 7 microseconds for SQS (4 KB of rules), 21 for IAM
(17 KB), 82 for Kinesis (62 KB) and 150 for S3 (119 KB), of which the evaluation itself was 3 to
8. Next to a request over TLS it had not mattered.

Since 0.5.0 `Call.Live` parses a rule set once and keeps it. The engineer who wrote
that measured, in a release build on a sandbox with 4 CPUs, one call before and after: 11.4
microseconds and then 1.4 to 2.4 for SQS, 38.1 and 1.8 for IAM, 29.0 and 2.8 for DynamoDB,
172.7 and 11.7 to 13.3 for S3. `aws.rules.resolve`, which still parses for every call, got
slower: 531 to 559 microseconds for S3. A reviewer measured 16 to 24 microseconds for S3 from the
cache and 524 without it, on another machine: the numbers are an order of magnitude and no more.
[What it costs](/guide/endpoints#cost) has the rest.

### Idempotency tokens

Many operations take an idempotency token, a `ClientToken` the service uses to tell the retry
of a call from a second call. The models mark 1,668 such members, never more than one in an
input. An SDK fills the token in when the caller leaves it unset, and some services insist on
one. [AWS Emulator](#aws-emulator) refuses to create an EventBridge Scheduler schedule group
without it, as its source says the service does, and that is how the gap was found.

The token has to be the same for every try of one call, and random, so it cannot be made where
the request is retried or where it is serialized:

- `aws.Call` has a second operation, `token`. `Call.Live` answers with a version 4 UUID from
  `std.sys.Random`. A client asks for it once for a call, before `send`, so `Call.Retry` sends
  every try with the same token. A test provides `std.sys.Random.Fixed`, or a fake `aws.Call`
  that answers `token` itself.
- In an awsJson service the operation names the member's JSON key,
  `@aws.op(name: "TransactWriteItems", token: "ClientRequestToken")`, and the client adds the
  member to the body when the input does not have it. A query and an rpcv2Cbor service do
  the same, with the key of the form or of the CBOR map.
- In a REST service the member says it is the token (`token: true` above), wherever it
  travels: a body, the query, a header or the path. `bind` is a trait method, and a trait
  method cannot ask a service for anything. So `bind` notes in the request parts that a token
  is wanted, and the client binds the input a second time with one.

A token of the caller's is sent as it is. The generator makes a token member optional
whatever the model says, since the client makes the one a caller leaves out.

### The generator

**The generator is a Blood program** (`codegen/`), because a deriver cannot read files. It
reads a Smithy model and writes the package above. Its choices, briefly:

- A structure member is `Option<T>` unless the model marks it required. AWS adds members and
  union variants to live services, so a client must tolerate ones it does not know. A union was
  a structure of optional members up to 0.4.0. Since 0.5.0 it is an `enum` with one variant for
  each member and `Unknown(str)`, which is what a member the client does not know is read as.
- A string enum is an open newtype with named constants, not a closed `enum`, for the same
  reason.
- A generated structure never derives `Copy`, even when every member copies today: a model
  update that adds a string would otherwise break its callers. `blood-lint.json` turns the
  matching lint advice off.
- A structure that contains itself is broken up with `aws.Boxed<T>`.
- A timestamp is an `aws.Timestamp`, sent in the default form of the place it travels in
  (epoch seconds in a JSON body, RFC 3339 in an XML body, an HTTP date in a header), unless
  its model fixes a format; then it is an `aws.DateTime`, an `aws.HttpDate` or an
  `aws.EpochSeconds`, sent that way wherever it is. In a JSON body all four read a number of
  seconds or an RFC 3339 string.
- An answer that the model marks as a stream can be read as it arrives. An operation whose
  answer carries a stream of bytes has a second function, `get_object_stream` next to
  `get_object`, that returns an `aws.Streamed`: the output without its payload, and the
  payload piece by piece. One whose answer is a stream of events returns an `aws.Events`,
  which hands over one decoded event at a time.
- A request body that the model marks as a stream of bytes can be written as it comes. Such
  an operation has a second function too, `put_object_upload` next to `put_object`, that
  takes an `aws.UploadOptions` next to the input and returns an `aws.Upload`: the request
  goes out with what the input says, and the body is written to the upload piece by piece.
- An operation that the model gives a stream of events both ways returns an `aws.Duplex`:
  the request goes out with what the input says, over HTTP/2, `send` writes one event, signed
  after the one before it, and `answer` gives the output and the events of the service as an
  `aws.Events`, while the sending goes on.
- What the generator cannot get right it does not write: an operation whose events it cannot
  write is skipped, and a model it cannot serve is refused, each with the reason.

### Mapping to zio-aws

| zio-aws | Here |
|---|---|
| `AwsConfig` | `aws.Config` (region, endpoint override) given to `aws.Call.Live(config)` |
| HTTP client layer | `aws.Transport`, provided by `aws.crt.Live(options)` |
| credentials provider in `AwsConfig` | `aws.CredentialsProvider`; the CRT's default chain, or `CredentialsProvider.Static` |
| `Sqs.live` | `aws.sqs.Sqs.Live` |
| `Sqs.sendMessage(req): ZIO[Sqs, AwsError, ...]` | `aws.sqs.Sqs.send_message(req)` in a function that `needs { aws.sqs.Sqs } fails { aws.Error }` |
| `AwsCallAspect` with `@@@` | wrapping layers: `aws.Call.Retry(policy)`, `aws.Call.Logged` |
| `AwsError` | `aws.Error` with kind, code, message, HTTP status, request id, retryable flag |
| `ZStream` for the bytes of an answer | `aws.Streamed<Output>`: the bytes as they arrive, with `next()` or `read(most)` in a loop |
| `ZStream` for the events of an answer | `aws.Events<Output, Event>`: one event at a time, with `next()` in a loop |
| `ZStream` for the bytes of a request | `aws.Upload<Output>`: the body piece by piece, with `write(piece)`, then `finish()` |
| `ZStream` for the events of a request | `aws.Duplex<Sent, Output, Event>`: one event at a time, with `send(event)`, while `answer()` gives the events of the service |
| a stub service for tests | any other layer of the service, or a fake `aws.Call` underneath every service |

### The C boundary

It is one file, `aws/crt/shim.c`. The CRT is callback driven. The shim turns signing and
resolving credentials into one call each, which waits for the CRT with a deadline, and a
request into a start, a wait and a take. The points that needed care:

- The wait for a response is not inside a C call, which would keep a worker of Blood's task
  pool for as long as AWS takes. The shim gives each request a descriptor that it writes to
  at the end of the exchange, and the task waits on it with `std.sys.Poll`, which
  Blood's scheduler knows about. On Blood 0.0.22 and four processors, 48 requests to a local
  server that answers none before it has read them all are answered after 0.1 seconds; with
  the wait inside C the same takes 17 seconds, because the pool starts a thread for a task
  that is stuck only about every 0.4 seconds. A `with_timeout` around a call ends it, which
  no timeout does to a C call. Where the wait has to be inside C all the same (Windows, and a
  process with no descriptor to spare) it comes back every 20 milliseconds to ask Blood
  whether the task is still wanted.
- A runtime crosses the boundary as a number, not as an address. The shim keeps the list of
  the runtimes that are open, so a task that outlives its layer, which Blood allows because a
  task is a value, gets an error where an address would have pointed into freed memory.
- State shared with a CRT callback is reference counted, so a call that gives up at its
  deadline never frees memory a late callback will touch.
- Signing with the default chain keeps the secret key inside C. The access key id and the
  session token leave it the way any signed request shows them, and all three cross into
  Blood when a program asks for them.
- Header names and values are checked for line breaks on both sides of the boundary.
- `blood_aws_runtime_free` waits, for a bounded time, until the CRT's threads are gone.
  Without that, a program that exits right after its last call races the CRT's own exit-time
  cleanup.
- A runtime is a linear value in Blood: the compiler sees to it that it is closed exactly
  once.
- A response that is read as it arrives stays open across calls, so it crosses the boundary
  as a number too, and the same descriptor is written to each time there is more to read. The
  shim holds at most 256 KiB of a body that nobody has read yet: past that it stops opening
  the CRT's flow-control window, and the server waits. In Blood such a response is linear as
  well, so a function that forgets to close one does not compile.

**Two signers.** `aws.crt.Live` signs with the CRT. `aws.Signer.SigV4` signs in pure Blood
with `std`'s SHA-256 and HMAC. The tests sign the same requests with both and require
identical output, so each checks the other, and both are checked against AWS's published
SigV4 test vectors and the signed examples of the Amazon S3 API reference.

## What was verified

[What is tested](project/testing.md) lists the commands. In summary:

- 1,133 unit tests in 0.7.0, where 0.6.0 had 1,062 and 0.5.0 had 856: the runtime against a scripted transport, the binding against an in-test
  server, the transfer manager against a fake of the S3 client, the generator, the snippets of the website, and the twelve generated clients against a
  fake `aws.Call` with the requests and responses of the API references, with answers of STS,
  SNS and EC2 recorded in botocore's test suite, and for EventBridgeV2 with answers written
  from its model. The awsQuery, ec2Query and rpcv2Cbor tests of the runtime are Smithy's own
  protocol tests, the CBOR reader also reads the examples of RFC 8949, and the tests of the
  rules language's functions are Smithy's too. No network.
- The endpoint tests the models carry (`smithy.rules#endpointTests`), 14,917 cases: all pass
  on the rule sets of the 459 models, and all pass again on the rule sets the 459 generated
  packages carry. A copy of two models with six expectations changed by hand fails in exactly
  those six.
- Every operation of every generated service asked where it goes, the way `aws.Call.Live`
  asks, with a region and nothing else: 459 of 459 services reach an endpoint for every
  operation, in a CI run of the `main` branch before 0.6.0 was tagged. 100 operations of
  CloudFront KeyValueStore, S3 Control and S3 Tables do so only with the member of their
  input the rules ask for, with the values the models' tests use. With 0.5.0 it was 458 of
  459: the endpoints of CloudFront KeyValueStore are signed with SigV4A, which 0.5.0 did not
  sign.
- AWS's published SigV4 test vectors and S3 examples, on both signers.
- The shim driven from C under AddressSanitizer, UndefinedBehaviorSanitizer and
  ThreadSanitizer, linked against CRT builds instrumented the same way. ThreadSanitizer is what
  found the exit-time race described above.
- All 459 generated clients type-check with the runtime.
- A program outside the workspace (`scripts/check-consumer.sh`): it adds the runtime, the
  binding and the SQS client with `blood pkg add` from a tag of a scratch repository made of
  the checkout, is refused until it grants their capabilities, type-checks, builds against a
  CRT installed under `/usr/local`, and sends a signed request to a closed port. CI then
  does the same with the pushed commit, fetched from GitHub.
- Eleven examples end to end against AWS's own local emulator, below. Each protocol is spoken
  there by at least one of them.
- Requests to the real SQS and KMS endpoints through an HTTPS proxy with a custom CA bundle.
- GitHub Actions runs all but the last on every push, in about ten minutes once its caches
  are warm, and sends one request to the real Amazon SQS itself
  (`scripts/check-real-aws.sh`).

### AWS Emulator

The examples run end to end against [AWS Emulator](https://github.com/aws/aws-emulator), AWS's
own local emulator. It does what AWS does:

- It serves HTTPS with a certificate it publishes, and makes access keys for the run. The
  examples reach it the way they reach AWS: `AWS_CA_BUNDLE` for the trust, and the CRT's
  default chain reading the keys from a shared credentials file.
- It verifies every signature itself, with the signer of the AWS SDK for Rust. The run ends
  with a request signed with another secret, which has to be refused.
- It enforces what the services enforce. It refused two things in the Scheduler example: a
  schedule group created without an idempotency token, and a schedule whose role does not
  exist. The first led to [idempotency tokens](#idempotency-tokens); the second to an example
  that names a role of the calling account, which the script creates.

`scripts/install-aws-emulator.sh` installs AWS's Debian package after checking its signature
against the key AWS publishes, and `scripts/integration.sh` runs the emulator with its
telemetry off. The runs were made in GitHub Actions: the sandbox this was written in cannot
reach AWS's download host.

Up to commit `214521d` the examples also ran against [moto](https://github.com/getmoto/moto).
moto accepts any signature and both of the things above, so it ran behind a proxy that
recomputed the signature of every request with botocore, the signer of boto3 and the AWS CLI.
botocore agreed with all 53 requests of the last run. moto and the proxy were then removed:
AWS's own emulator checks the same thing, and more.

### What is not verified

A signed request accepted by AWS itself. The sandbox this was built in has no AWS credentials.
The real endpoints answered `UnrecognizedClientException`, which shows that TLS, the proxy
path, the request format and error decoding work against the real services. That the
signatures are right rests on the published test vectors, on AWS Emulator verifying the
requests actually sent, and on botocore having computed the same signatures while moto was
part of the runs.

## How far the generator carries

Twelve clients are checked in. `scripts/generate.sh --all` generates every service into a
scratch workspace, and `scripts/check-clients.sh` type-checks them. On the model snapshot
above:

- **All 459 services generate**: 20,978 operations, 76,038 structures and unions, 12,952
  enums and 6,057 error codes, in 1.88 million lines of Blood. Going through all 459 models,
  187 MB of JSON, takes a few seconds.
- **All 459 type-check**, together with the runtime, split over four jobs in CI. One package
  per service keeps that cost away from a program that uses three of them.
- **No service is refused.** The generator still refuses a model it cannot serve whole, with
  the reason: a protocol it does not speak, a way of authenticating other than a signature
  or a bearer token, a shape the protocol of the service cannot carry.
- **Four clients are written out instead of derived.** `@derive(aws.Client)` looks at every
  type the operations of a service reach, and Blood bounds the work of one derive
  (`schema impl work limit`, a constant of the compiler that `@budget` does not move). EC2,
  with 869 operations over 2,731 structures and 540 enums, is past it, and so is QuickSight;
  SageMaker and Connect are near it. Past 6,000 operations, structures, enums and members
  together, the generator writes the `Live` layer itself: the same calls into the runtime
  the deriver would write.
- **No operation is skipped.** A member of an event that travels as a header of its message is
  written and read. One operation of the models has such members, SageMaker Runtime HTTP/2
  `InvokeEndpointWithBidirectionalStream`.
- **33 services answer as they arrive**: 23 operations in 14 services answer with a stream of
  events, Kinesis `SubscribeToShard` over HTTP/2, and 29 operations in 21 services have a
  second function that hands the bytes of the answer over piece by piece.
- **10 operations in 7 services are sent events while they answer**, over HTTP/2: the four of
  Amazon Transcribe Streaming, Lex Runtime V2 `StartConversation`, Bedrock Runtime
  `InvokeModelWithBidirectionalStream`, Polly `StartSpeechSynthesisStream`, Connect Health
  `StartMedicalScribeListeningSession`, Amazon Q Business `Chat` and SageMaker Runtime HTTP/2
  `InvokeEndpointWithBidirectionalStream`. They type-check, and
  none has been called against a service.
- **14 operations in 10 services take their body as it comes**: each has a second function
  that the bytes of the request are written to piece by piece, Amazon S3 `PutObject` and
  `UploadPart` among them.
- **214 services have idempotency tokens**: 1,047 members of REST inputs (916 in a body, 81 in
  the query, 48 in a header, 2 in the path) and 619 operations of the other protocols (451
  awsJson, 120 awsQuery and ec2Query, 48 rpcv2Cbor).
- 37 members in 23 services close a cycle of structures and are boxed.
- 111 services have timestamps written as RFC 3339 text; they get `aws.DateTime`.
- 13 members, of IoT Data Plane and Lex Runtime Service, are JSON documents in a header.
  Smithy sends such a string in base64, and `@aws.Http(header: ..., base64: true)` says so.
- AWS member names often collide with Blood keywords: `type` 1,777 times, `region` 260,
  `namespace` 244, `scope` 224, `service` 117, `return` 66, `from` 36. They are written as raw
  identifiers (`r#type`).

**Wide structures.** `@derive(std.Json)` has a bound too, and no attribute in generated code
can raise it. On Blood 0.0.19, expanding it for a structure of about a hundred members ran
past the step budget of the JSON deriver (`@budget(max_steps: 2000000)` in
`std/meta/json.blood`). Blood 0.0.22 gives the deriver ten times the steps, and it stops at
about 240 members instead: what it writes nests deeper with every member, and the compiler
takes an expression no deeper than 512 levels. For a JSON structure wider than 200 members
the generator therefore writes `impl std.Json` out, one line for a member each way, with a
few functions of the runtime (`aws/json_object.blood`) that read and write what the
deriver's code would. One structure needs it today: QuickSight's `Capabilities`, with 659
members. On 0.0.19 the bound was 90 members and four more were written out, which are
derived now: Security Hub's `AwsSecurityFindingFilters` (107) and `ResourceDetails` (102),
and `AutonomousDatabase` and its summary (104 each) of Oracle Database@AWS, whose model is
titled `odb`. The derivers of this project run with a budget of their own, so a structure of
two thousand members derives `aws.Cbor`.

Width is no longer the only reason to write a structure's JSON out. Since 0.5.0
a JSON structure with a float among its members is written out too, 1,166
structures in 169 services, the unions aside: `std.json` writes a float that is NaN or infinite as `null`
where Smithy wants the strings `"NaN"`, `"Infinity"` and `"-Infinity"`, and its
`impl std.Json` for `f32` and `f64` cannot be replaced from a package. The float members go
through a trait of the runtime, `aws.JsonFloat` (`aws/json_float.blood`).

Known gaps in what is generated, beyond the protocols:

- Up to 0.4.0 a union was a structure of optional members, and nothing checked that exactly one
  was set. Since 0.5.0 it is an `enum`: today 1,371 unions in 180 services,
  of which 33 are the events of a stream that is read and 8 of one that is sent. Blood's
  derivers take no enum whose variants carry values, so the generator writes the `impl` of
  each format out, and the generated lines went from 1,675,193 to 1,728,574. In 0.5.0 the count was 1,369 unions in 179 services, and
  1,360 in 178 services before the structures of the errors were generated: 9 unions
  are reached by an error alone. A member the
  client does not know is read as `Unknown` with its name and without its content, and
  cannot be sent back.
- A required member missing from a response decodes as its zero value, not as an error.
  Since 0.5.0 it decodes as the model's default where the model
  gives one that is not the zero value, except as a member of a REST output itself or of a
  REST error.

## What Blood made easy, and what it made hard

Observed on 0.0.19; a pre-alpha language will move on most of these.

Easy:

- Services and layers fit an SDK well. Test doubles need no mocking library: the runtime's own
  tests replace `aws.Transport` with a scripted layer, `std.sys.Clock.Test` makes retry
  backoff run on a virtual clock, and `std.sys.Random.Fixed` makes the idempotency tokens of a
  test the same on every run.
- The derivers removed all per-operation and per-member code from the generated packages.
  Adding restJson1 and restXml changed what the generator writes by a few attributes.
- The C FFI was uneventful: slices, out-parameters and opaque handles map directly, and the
  manifest lists exactly which symbols a package may bind.
- The generator, a 2,900-line Blood program, turns the largest model (EC2, 7.4 MB, 869
  operations) into a package in 115 milliseconds.

Hard:

- **A deriver cannot read files, and a derived layer cannot hold state.** Hence the separate
  generator, and the `aws.Call` service underneath every derived client.
- **A trait method cannot need a service.** Binding a REST input is a trait method, so it
  cannot ask for a random token. Hence the second binding pass described above.
- **The JSON deriver's step budget** rules out structures of about a hundred members, as
  above, and the bound on one derive rules out the largest clients. Both are written out by
  the generator instead, which works and is code a deriver was meant to save.
- **`Box<T>` has neither `std.Json` nor `std.Default`**, so recursive structures needed a
  wrapper type in the runtime, `aws.Boxed<T>`.
- **There is no XML and no CBOR in the standard library.** S3 needed a reader, a writer and a
  deriver for the first, the rpcv2Cbor services for the second.
- **A C call keeps its worker thread**, and Blood has no way for a C thread to complete a
  task. The CRT is asynchronous underneath, so the shim hands each request a descriptor to
  wait on, as above. Signing and resolving credentials still wait inside C.
- **An FFI layer can only be provided from `main` or a test** of a package that was granted
  the capability. That is a sound rule, and it means a library cannot hide the CRT behind a
  convenience function: every program wires `aws.crt.Live` itself.
- **One file that does not parse refuses the whole workspace**, including the generator that
  would regenerate that file. `scripts/generate.sh` builds the generator in a workspace of
  its own for that reason.
- **`blood test` only type-checks what its tests reach.** `blood check` is the gate, and the
  scripts and CI run it.
- **A library is only usable from outside once it says what it needs.** Inside a workspace a
  package may use whatever its code asks for. Fetched from Git it gets nothing, so the
  manifests of the runtime, the binding and every client declare
  `caps: [.Clock, .Env, .Random]`, and the last two hand them on to the runtime: the
  generated ones too, although their own code needs none. And a fetched package cannot
  carry libraries built on the spot, so `aws.crt` names two places for the CRT: `vendor/`
  inside itself for this workspace, and `/usr/local/{include,lib}/blood-aws-crt` for everyone
  else, which `scripts/install-crt.sh` fills.
- **Blood's fetcher reads SHA-1 commit ids only.** This repository was first made with
  SHA-256 object ids, and `blood pkg add` could not fetch it from GitHub: it lists the
  remote, finds no id of forty hexadecimal digits and answers `Git revision ... not found`.
  The history was converted into a SHA-1 repository with `git fast-export` and
  `git fast-import`, which changed every commit id and nothing else, and Blood fetches
  that one.

### What Blood 0.0.22 changed {#what-blood-0-0-22-changed}

The move from 0.0.19 to 0.0.22 changed one expression of the runtime, one test, one number
of the generator and the way the generator writes an enum.

- **`std.Box` hides its storage.** `aws.Boxed<T>` read the field and reads the value through
  `Box.view()` now, which both versions take.
- **Two wrapping layers written as bare names stack in the order they are written**, as
  layers with arguments always did. On 0.0.19 Blood chose the order between such two
  itself. The test that pinned the old behaviour pins the new one.
- **The JSON deriver takes wider structures**, as said above, so the generator's bound went
  from 90 members to 200.
- **A constant whose type carries an attribute of a deriver is run by the compile-time
  VM.** 0.0.22 lays a constant that is written as a literal out directly when its type
  reaches nothing but plain structures and enums. `@std.Json(transparent: true)` on the
  type, or `@aws.Query(text: true)`, sends every constant of that type through the VM
  instead. A generated enum was such a type, and is mostly constants: the first type check
  of this workspace took 19 seconds on 0.0.19 and 101 on 0.0.22, on four processors, and
  the 3,579 enum values of EC2 alone took 236 seconds of processor time. The generator
  writes the traits of an enum out now, a few lines under its constants that say what the
  attribute said. The same check takes 18 seconds, and the generated code is 74,000 lines
  longer.
- **`BLOOD_THREADS` sets the width of the task pool.** On 0.0.19 it did not raise it past
  the number of CPUs. A C call keeps its worker on both: with eight calls of a second each
  made at once on four CPUs, four come back after one second on either version, and the
  last after two. On 0.0.22 the pool starts a thread for a task that waits behind them, the
  first after 0.2 seconds, so the fifth call is back after 1.2 seconds.
- **Blood publishes a Windows toolchain**, since 0.0.21, and calls it experimental. The
  workspace builds there and its tests pass, with the CRT on Schannel and BCrypt. A program
  that depends on `aws.crt` from Git does not link there: the directories outside itself
  that a package may name are trees of Linux and macOS.

Three things were looked at again and are as they were: the fetcher reads no SHA-256
repository, the compiler's bound on the work of one derive is the same number, so the four
largest clients are still written out, and `Box<T>` has neither `std.Json` nor
`std.Default`.

### What Blood 0.0.23 changed {#what-blood-0-0-23-changed}

The move from 0.0.22 to 0.0.23 changed one line, the pin in `workspace.blood`, and the
comments that name a version. The runtime, the binding, the generator and the clients are
compiled as they were, and the tests, the examples against AWS Emulator and the type check
of every generated client pass as they did. What changed is around the code:

- **A checkout that pins an older Blood is refused.** In a clone that pins 0.0.22, Blood
  0.0.23 stops before it reads a source file and names two ways on: raise the pin, or set
  `BLOOD_TOOLCHAIN=0.0.22`, which runs an installed 0.0.22. A program that depends on a
  release written against 0.0.22 is not stopped, because the pin that counts is its own: on
  0.0.23 a program outside the workspace fetches `v0.3.0`, and is checked, built and run.
- **The caches left the checkout.** Blood kept what it had compiled in `.blood/` at the root
  of a workspace, and the files of fetched packages in `.blood/pkgs/` of the program. 0.0.23
  keeps both in a cache of the user's account, `~/.cache/blood/v1`, and ignores a `.blood/`
  it finds. A program that moves to 0.0.23 fetches its packages once more, with
  `blood pkg fetch`, and its `package.lock` stays as it is.
- **The JSON deriver takes a slightly wider structure, and how wide depends on the
  members.** On 0.0.22 a structure of 242 members was derived and one of 243 refused,
  whatever they were. On 0.0.23 the widest that is derived has 253 members when they are
  required, 254 when they have a default, and 498 when they are optional. The generator's
  bound stays at 200.
- **A type check takes as long as before.** The first check of this workspace took 20
  seconds on 0.0.22 and 23 on 0.0.23, one after the other on the same four processors. The
  traits of an enum still have to be written out: with the attributes, the first check of
  the runtime and `aws.ec2` took 82 seconds on 0.0.23, and 13 without them.
- **A miscompilation of 0.0.21 and 0.0.22 is fixed**, which the release notes call
  "triangular pair loop miscompiles": a loop over pairs of indices in which the second
  starts after the first. The hand-written code has one loop with two such indices, where
  the signer joins the values of a header that is there more than once (`aws/sigv4.blood`).
  What it computes was right on 0.0.22 too: the tests compare it with AWS's test vectors,
  two of which are about such a header, and AWS Emulator checks the signature of every
  request of the examples. Generated clients hold no loops.

Looked at again and as they were: the fetcher reads no SHA-256 repository, the compiler
refuses the derive of EC2's client for the work it takes, `Box<T>` has neither `std.Json`
nor `std.Default`, a task pool lets 254 threads hold a task and starts one for a task that
waits behind C calls about every 0.4 seconds, and neither version compiles `v0.1.0`.

## What is left

Done since the first version of this document: restJson1, restXml with S3, awsQuery and
ec2Query, rpcv2Cbor, idempotency tokens, endpoint rules, bearer tokens and operations
without a signature, wide JSON structures, CI, the runs against AWS's own emulator, a
documentation website, a request that waits on a descriptor, and answers read as they
arrive. What remains, in rough order of value:

1. **A request accepted by AWS.** Nothing here has been run with real credentials. Every
   protocol has met AWS's own emulator, rpcv2Cbor last and for one service, EventBridgeV2:
   an emulator is not AWS. A read-only call for each protocol would settle it.
2. **The rest of streaming.** An answer is read as it arrives, bytes or events, a request
   body that is a stream of bytes is written piece by piece, and the operations that send a
   stream of events while they are answered are generated, over HTTP/2 (Amazon Transcribe's
   streaming, Bedrock Runtime `InvokeModelWithBidirectionalStream`, and Kinesis
   `SubscribeToShard`, which only receives). What is missing is the proof: no such call has
   met a service or an emulator, and HTTP/2 has been spoken to scripted peers without TLS
   only. Every operation is generated, the members of events that travel as headers
   included; a connection of HTTP/2 carries one exchange at a time; and the events are signed
   in Blood, where the CRT has a signer for them. A body that is written piece by piece
   carries a checksum in a trailer since 0.6.0, for S3 over HTTPS. The CRT also has `aws-c-s3`
   for parallel transfers. Since 0.6.0 there is a transfer manager written in Blood,
   `aws.s3transfer`, which does not use `aws-c-s3`.
3. **The rest of endpoint resolution.** Done in 0.6.0: SigV4A, which the CRT signs, for
   Multi-Region Access Points, CloudFront KeyValueStore and the global endpoints of EventBridge
   and SES; S3 Express session authentication; the settings of S3's and STS's endpoints; and the
   Outposts ARNs of S3 Control, with `aws.s3control` checked in to test them. A layer,
   `aws.Call.S3Redirect`, follows a bucket of S3 to its region. Three more were
   done in 0.5.0: the account of the credentials as a parameter
   of the rules, for the endpoints per account of DynamoDB and three other services;
   `smithy.rules#operationContextParams`; and a cache, so that a rule set is parsed once.
   And a layer, `aws.Call.Discovery`, asks `DescribeEndpoints` for the 32
   operations of Amazon Timestream that go to a discovered endpoint, and since 0.6.0 for the 46
   of DynamoDB that can, where `endpoint_discovery` asks for it. None of it has met AWS.
4. **Typed errors.** Each operation lists its errors in the model. Up to 0.4.0 an operation
   failed with one `aws.Error`, matched by code, and that was all. Since 0.5.0 each
   generated package has an enum of the errors of its model, each variant with the structure
   of its error, and `error.of(e)` reads the members from the response `aws.Error` keeps:
   6,051 errors in 456 services, and 1,833,222 generated lines where there were 1,728,574.
   The operations still fail with one `aws.Error`. A `fails { }` row for each operation is
   not what Blood 0.0.23 takes: `try` wraps one failure, a function cannot fail with a type
   it is given as a parameter, and `?` converts nothing between error types.
5. **Pagination and waiters**, generated from the `paginated` and `waitable` traits: 4,088
   and 262 operations. Done in 0.5.0: each
   generated package has a function that gives the next page for each paginated operation, and
   one for each of the 443 waiters those 262 operations have, whose JMESPath is read by an
   evaluator in Blood: 1,882,007 generated lines where there were 1,833,222. None has met AWS.
   Two page functions have met the emulator, in the list example, and no waiter has.
6. **The rest of the waiting.** A request waits for its response on a descriptor. Signing
   and resolving credentials still wait inside a C call, a request on Windows does too, and
   a task that waits is a parked thread: the CRT's callbacks should complete a Blood task
   instead.
7. **The rest of the CRT**: presigned URLs, flexible checksums, and the SSO and login
   credential providers. The first two came with 0.5.0, and both are written in Blood and not
   taken from the CRT: the checksums are computed
   in `aws.checksum`, without the CRT's aws-checksums, which this project does not build, and
   a URL is presigned by `aws.sigv4.presign`, whose signatures are those of eleven `query-*`
   vectors of aws-c-auth. A body written piece by piece carries a checksum in a trailer since 0.6.0, for S3 over HTTPS, and only Amazon
   S3 has generated functions that presign. Neither has met AWS. The CRT has both providers, but its default chain does not reach
   them yet: the profile provider in aws-c-auth 1.2.1 marks SSO and login profiles "not yet
   supported". Since 0.6.0 the shim reads such a profile itself and hands the CRT's SSO and login
   providers what they need. No such profile has been answered with credentials in a test. The
   standard and adaptive retry strategies with retry quotas were on this
   list. Since 0.5.0 they are layers
   written in Blood, `Call.Retry.Standard` and `Call.Retry.Adaptive`, with the numbers of
   `aws-c-io` for the quota and the backoff. The constants of the adaptive rate limiter were
   written from memory, not checked against the source of an SDK, and nothing of it has met
   AWS.
8. **A source of bearer tokens.** `aws.Call.Bearer` sends the token it is given. Done in
   0.6.0: a service `aws.TokenProvider`, which `aws.crt.Live` provides from the IAM Identity
   Center session of the profile and renews, and the layer `aws.Call.Bearer.WithProvider`.
9. **Windows for a program of your own.** The workspace builds there. A package fetched
   from Git has no place to find the CRT, and a request waits inside a C call: Blood's
   poller takes sockets only on Windows.
10. **Distribution.** There is no registry to publish to: a release is a tag, `v0.1.0` was
    the first, and Blood fetches this repository from GitHub at it. What is missing is the
    rest of the clients. Only twelve of the 459 are checked in: a repository or a branch
    holding every generated package of a release would put each service one command away,
    for 1.88 million lines in Git. Done in 0.7.0, another way: the clients are not published
    generated, and that is decided. One command, `add` of the generator, fetches the model of
    one service at the pinned commit, checks its size and its SHA-256 and writes the client
    into the project that asks for it. The CRT was a build from source on the user's machine.
    Since 0.7.0 a release also carries it built, as archives for Linux x86-64 and arm64, macOS
    arm64 and Windows x86-64, which `scripts/install-crt.sh --prebuilt` checks and installs.
    It stays a second step until Blood can ship native libraries with a package.

Smaller things known to be missing are on the [Limits](project/limits.md) page.

The main risk is Blood itself: pre-alpha, with an FFI and capability model that may change.
The split used here limits the exposure. The FFI surface is 35 C functions, the generated
packages contain no logic, and the generator's output format is the only contract between
them.

## Sources

- Blood: <https://github.com/anomalyco/blood> at tags `v0.0.19`, `v0.0.22` and `v0.0.23` (README, `docs/`, `std/`,
  `pkg/`, and the toolchain's bundled language reference; `docs/guide/packages.md` and the
  fetcher in `compiler/drive/pkg_git/` for how packages are published and fetched)
- zio-aws: <https://github.com/zio/zio-aws> (README, `docs/wrappers.md`, `docs/aspects.md`,
  and `.github/workflows/ci.yml`, which the CI here is modelled on)
- AWS service models: <https://github.com/aws/api-models-aws>
- The Smithy rules engine, for the language of the endpoint rule sets: its specification and
  standard library (`docs/source-2.0/additional-specs/rules-engine/`), the reference
  evaluator and functions (`smithy-rules-engine`, `smithy-aws-endpoints` with
  `partitions.json`) and its tests (`smithy-rules-engine-tests`), in
  <https://github.com/smithy-lang/smithy>; and botocore's `handlers.py`, for what an SDK does
  with S3 Control's host prefix
- The Smithy protocols, for what each one puts on the wire: the specifications of the AWS
  protocols, of Smithy RPC v2 CBOR and of the HTTP bindings under `docs/source-2.0/`, and the
  protocol tests (`smithy-aws-protocol-tests`, `smithy-protocol-tests`), which the tests of
  the awsQuery, ec2Query and rpcv2Cbor code here are taken from, in
  <https://github.com/smithy-lang/smithy>
- CBOR: RFC 8949, <https://www.rfc-editor.org/rfc/rfc8949>, whose appendix A is the reader's
  and the writer's test data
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
- AWS Emulator: <https://github.com/aws/aws-emulator> at `v1.0.1367` (its source, for what its
  EventBridge Scheduler requires), and its user guide,
  <https://docs.aws.amazon.com/emulator/latest/userguide/what-is-service.html>
- moto and botocore, which checked the signatures of the end-to-end runs up to commit
  `214521d`: <https://github.com/getmoto/moto>, <https://github.com/boto/botocore>
- The Amazon S3 API reference, for S3's signature examples and the requests and responses in
  the tests: <https://docs.aws.amazon.com/AmazonS3/latest/API/>
