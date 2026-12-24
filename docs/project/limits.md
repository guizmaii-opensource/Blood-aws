---
title: Limits
description: What blood-aws does not do - protocols, streaming, S3 features, endpoints, pagination, typed errors, platforms.
---

# Limits

This is a proof of concept. It is complete enough to call most of AWS's APIs and to be judged, and it
is not an SDK. This page lists what is missing, most important first. [Roadmap](/project/roadmap) says
what each would take.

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

**No rpcv2Cbor.** That leaves out the services that speak nothing else:

<CoverageNumbers show="refusals" />

The same table shows the other two reasons a service is refused: it is not signed with SigV4, or it has
a JSON structure wider than Blood's JSON deriver expands within its step budget.

## Every request is signed {#signing}

The few operations a caller makes without credentials, such as STS `AssumeRoleWithWebIdentity`, need
credentials here all the same.

## Nothing streams {#streaming}

A request or response body is whole in memory, an S3 object included (`aws.Blob`). An answer larger
than 1 GiB is refused.

The generator skips the operations it cannot get right, {{ $n($t.skipped_operations) }} in
{{ $t.services_with_skipped }} services:

<CoverageNumbers show="skips" />

Among the operations with an event stream are S3 `SelectObjectContent`, Lambda
`InvokeWithResponseStream` and Bedrock Runtime `ConverseStream`. The operation sent somewhere else is
S3's `WriteGetObjectResponse`, which goes to S3 Object Lambda.

## Amazon S3 is the plain path {#s3}

Requests to a bucket, signed the way S3 wants, with `Content-MD5` where S3 requires a checksum.

Not there: presigned URLs, the flexible checksums (CRC32, SHA-256), access points, Outposts, S3 Express
session authentication, multi-region access points (SigV4A), transfer acceleration, dual-stack and FIPS
endpoints, following a redirect to the bucket's region, and a transfer manager.

An error S3 sends after answering 200 fails the call, but `aws.Call.Retry` does not send the request
again: it has seen a 200.

## Endpoints {#endpoints}

*Everything this site says about where a call goes is in this section.*

A call goes to the regional endpoint of its service, or to the one address you give:

- **By default**, `https://{service}.{region}.{partition suffix}`: `https://sqs.eu-west-1.amazonaws.com`.
  The suffix follows the region's partition: `amazonaws.com`, or `amazonaws.com.cn` for a region
  whose name starts with `cn-`, and so on for the other partitions.
- **With an override**, the address in `aws.Config.endpoint_url`, which `aws.Config.from_env()` reads
  from `AWS_ENDPOINT_URL`. It replaces the endpoint of every service of the stack, which is how a
  program is pointed at an emulator.
- **For Amazon S3**, the bucket goes in front of the host name (`my-bucket.s3.eu-west-1.amazonaws.com`)
  when its name can be part of a host name, and into the path otherwise, or when an override is set.
- A region name that is not made of lower-case letters, digits and dashes is refused with a `Config`
  error, `InvalidRegion`, before anything is sent.

What is missing: the models carry an endpoint rule set for each service, and those rule sets are not
evaluated. So:

- Services with one global endpoint, such as CloudFront and Route 53, need
  `aws.Config.endpoint_url`.
- FIPS and dual-stack endpoints, account-based endpoints, and S3's access points and directory buckets
  are not resolved.

## No pagination helpers or waiters {#pagination}

An operation that answers in pages is called in a loop, and waiting for a resource is a loop too:
[Pagination and parallel calls](/guide/pagination-concurrency). The models mark
{{ $n($t.paginated_operations) }} operations as paginated and {{ $n($t.waitable_operations) }} as
something to wait for.

## Unions {#unions}

A union is a structure of optional members; nothing checks that exactly one is set.

## One error type {#errors}

Every operation fails with one `aws.Error`, matched by code. Per-operation error types are not
generated. See [Errors](/guide/errors).

## Calls block {#blocking}

A call holds a Blood worker thread until the CRT answers. Calls made at once are spelled out with
`std.tasks.par_map` or `fork`, as <SourceLink path="examples/sqs.blood" /> does.

## Credentials {#credentials}

Credentials come from the CRT's default chain or from static keys. SSO profiles need
[a workaround](/guide/credentials#sso).

## Retries {#retries}

One simple policy: exponential backoff with jitter, for errors marked retryable. The standard and
adaptive retry strategies of the official SDKs, with their retry quotas, are not there.

## Platform {#platform}

Linux only. The CRT is built from source by a script, into the repository's own directory.

## Very large services {#large}

Not a limit for a caller, but worth knowing: Blood bounds the work of one derive, so for the largest
services (EC2, SageMaker, Connect) the generator writes the client's implementation out instead of
leaving it to the deriver. See [Generated packages](/reference/generated-packages#written-out).
