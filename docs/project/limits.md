---
title: Limits
description: What blood-aws does not do - a protocol that has met no service, signing other than SigV4, streaming, S3 features, the gaps in endpoint resolution, pagination, typed errors, platforms.
---

# Limits

blood-aws is complete enough to call most of AWS's APIs, and it is not finished. This page lists what
is missing, most important first. [Roadmap](/project/roadmap) says what each would take.

## Not verified against AWS itself {#not-verified}

No signed request has been accepted by AWS itself with real credentials: the project was built without
any. The signer is checked against AWS's published test vectors and against AWS Emulator, which
verifies every signature with the signer of the AWS SDK for Rust. A read-only program,
`examples.list.main`, run with real credentials would close that gap. See
[What is tested](/project/testing#not-verified).

## Blood is pre-alpha {#blood}

Blood itself is early pre-alpha and makes no compatibility promise. This was written against Blood
{{ $facts.blood_version }}; a later Blood may not compile it.

## Protocols {#protocols}

Every protocol of AWS's models is spoken, and no service is left without a client. One protocol is less
proven than the others:

- **rpcv2Cbor has met no service.** Its CBOR reader and writer pass the examples of RFC 8949 and the
  cases of Smithy's protocol tests, and the EventBridgeV2 client is called against a scripted
  transport. But no request of this protocol has been sent to AWS, and AWS Emulator has none of the
  {{ $word($facts.coverage.protocols.find((x) => x.name === 'rpcv2Cbor').services) }} services that
  speak nothing else. Each of the other protocols is spoken to the emulator by at least one of the
  [examples](/guide/examples).
- **No big numbers in CBOR.** The generator refuses a model with a `bigInteger` or a `bigDecimal` in a
  CBOR body. No model has one today. A document cannot travel in this protocol at all, by its
  specification.

## Only SigV4, and tokens you bring {#sigv4}

A request is signed with Signature Version 4, carries a bearer token, or is sent as it is: the model of
its service says which, and [Credentials](/guide/credentials#unsigned) shows each. What is missing:

- **Other signatures.** An endpoint that can be signed with nothing but SigV4A or a session is refused
  before anything is sent, with a `Config` error whose code is `UnsupportedAuth`:
  - every operation of CloudFront KeyValueStore, the global endpoints of EventBridge (`PutEvents`
    with an `EndpointId`), the multi-region endpoints of SES and the Multi-Region Access Points of
    S3, which all want SigV4A, the signature for more than one region;
  - the directory buckets of S3 Express, which sign with a session.
- **Finding a bearer token.** `aws.Call.Bearer` sends the token the program gives it and never
  refreshes it. Nothing reads one from an IAM Identity Center session.

## Nothing streams {#streaming}

A request or response body is whole in memory, an S3 object included (`aws.Blob`). An answer larger
than {{ $size($facts.shim.max_body_bytes) }} is refused.

The generator skips the operations it cannot get right, {{ $n($t.skipped_operations) }} in
{{ $t.services_with_skipped }} services:

<CoverageNumbers show="skips" />

Every one of them has an event stream: S3 `SelectObjectContent`, Lambda `InvokeWithResponseStream`,
Kinesis `SubscribeToShard`, Bedrock Runtime `ConverseStream` and the operations of Transcribe
Streaming among them.

## Amazon S3 is the plain path {#s3}

Requests to a bucket or an access point, addressed the way S3's endpoint rules say (virtual-hosted,
path-style, FIPS, dual stack), signed the way S3 wants, with `Content-MD5` where S3 requires a
checksum. [Where a call goes](/guide/endpoints#s3) shows the addresses.

Not there:

- presigned URLs;
- the flexible checksums (CRC32, SHA-256);
- directory buckets and Multi-Region Access Points, which are [refused](#sigv4) before anything is
  sent;
- transfer acceleration;
- following a redirect to the bucket's region;
- a transfer manager.

Access points on Outposts are untested, and S3 Control does not take an Outposts ARN apart the way the
SDKs do.

`WriteGetObjectResponse`, the answer of an S3 Object Lambda function, is generated and goes to the host
S3's rules name for it. Its model lets the body travel unsigned, and this client signs a hash of it
all the same, as it does for every request. No test has sent it to AWS, and AWS Emulator has no Object
Lambda.

With `aws.Config.endpoint_url` a bucket always goes in the path, the way emulators and most proxies
want it, where the SDKs would put it in the host name unless told otherwise.

An error S3 sends after answering 200 fails the call, but `aws.Call.Retry` does not send the request
again: it has seen a 200.

## Endpoints follow the rule sets, with three gaps {#endpoints}

Where a call goes is decided by the endpoint rule set of its service:
[Where a call goes](/guide/endpoints). Three things are missing there:

- **No endpoints per account.** The rules never learn the account of the credentials, so DynamoDB
  stays on its regional endpoints and never uses the ones per account.
- **No `operationContextParams`.** DynamoDB's batch and transaction operations do not hand the rules
  their table ARNs (`smithy.rules#operationContextParams`).
- **No cache.** The rule set is parsed again for every call, which costs
  {{ $facts.measured.endpoints.cost[0].microseconds }} microseconds for
  {{ $facts.measured.endpoints.cost[0].service }} and
  {{ $facts.measured.endpoints.cost.at(-1).microseconds }} for
  {{ $facts.measured.endpoints.cost.at(-1).service }}, whose rules are
  {{ $facts.measured.endpoints.cost.at(-1).kilobytes }} KB.

A service [declared by hand](/guide/endpoints#by-hand) without rules gets the regional pattern, which
knows no global service, no FIPS and no dual stack: a call that asks for a FIPS or a dual-stack
endpoint there is refused with `NoEndpoint` before anything is sent.

## No pagination helpers or waiters {#pagination}

An operation that answers in pages is called in a loop, and waiting for a resource is a loop too:
[Pagination and parallel calls](/guide/pagination-concurrency). The models mark
{{ $n($t.paginated_operations) }} operations as paginated and {{ $n($t.waitable_operations) }} as
something to wait for.

## Dates from 1677 to 2262 {#dates}

An instant is a number of nanoseconds since 1970 in an `i64`, like Blood's own
`std.time.Timestamp`, and that reaches from 1677-09-21 to 2262-04-11. A date beyond it, such as the
`9999-12-31T23:59:59Z` a service sends for "never", is read as the nearest end of the range:
`std.i64.MAX` or `std.i64.MIN` in the value's `ns`. Nothing fails, and the date that was sent is not
kept.

## Floats that are not numbers {#floats}

In a JSON body, a float that is NaN or infinite does not travel. Smithy has them written there as the
strings `"NaN"`, `"Infinity"` and `"-Infinity"`. The bodies are read and written by Blood's
`std.json`, which writes such a float as `null` and reads no string as a float. So a restJson1 input
leaves the member out, an awsJson input sends it as `null`, and an answer that holds one fails with
`MalformedResponse`. In a header, a query parameter, a form, an XML body and a CBOR body they travel
as Smithy says.

## Unions {#unions}

A union is a structure of optional members; nothing checks that exactly one is set.

## One error type {#errors}

Every operation fails with one `aws.Error`, matched by code. Per-operation error types are not
generated. See [Errors](/guide/errors).

## Calls block {#blocking}

A call holds a Blood worker thread until the CRT answers. Calls made at once are spelled out with
`std.tasks.par_map`, as <SourceLink path="examples/sqs.blood" /> does, or with `fork`.

## Credentials {#credentials}

Credentials come from the CRT's default chain or from static keys. SSO profiles need
[a workaround](/guide/credentials#sso).

## Retries {#retries}

One simple policy: exponential backoff with jitter, for errors marked retryable. The standard and
adaptive retry strategies of the official SDKs, with their retry quotas, are not there.

## Platform {#platform}

Linux on x86-64 and arm64, and macOS on arm64: the platforms Blood {{ $facts.blood_version }}
publishes a toolchain for. CI runs the tests on each of them. macOS came after
`v{{ $facts.library_version }}`, which links on Linux only.

There is no Windows. Blood {{ $facts.blood_version }} has no toolchain for it, where 0.0.21 and later
have one, and there the CRT rests on Windows's own TLS and cryptography, Schannel and BCrypt, which
`aws.crt` has no link settings for.

The CRT is built from source by a script, into the repository's own directory.

## Distribution {#distribution}

Blood has no registry: a library is a Git repository, fetched as source, and a release is a tag of
it. Blood {{ $facts.blood_version }} fetches this one from GitHub, and on every push a program
outside the workspace does so, and is checked, built and run. Two things remain: of the generated
clients only the checked-in ones can be named, and the CRT has to be built and installed on the
machine first. [In a project of your own](/guide/your-project#missing) has the details.

## Very large services {#large}

Not a limit for a caller, but worth knowing: Blood bounds the work of one derive, so for the largest
services ({{ $list($facts.coverage.written_out.clients.map((c) => c.title)) }}) the generator writes
the client's implementation out instead of leaving it to the deriver. See
[Generated packages](/reference/generated-packages#written-out).
