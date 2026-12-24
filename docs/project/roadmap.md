---
title: Roadmap
description: What it would take to turn this proof of concept into an SDK, in rough order of value.
---

# Roadmap

Nothing here is scheduled. This is the list of what separates the proof of concept from an SDK, in
rough order of value, as the [research write-up](/research#from-proof-of-concept-to-sdk) has it.

## Done so far

The awsJson protocols, restJson1, restXml with Amazon S3, awsQuery and ec2Query; idempotency tokens;
endpoint rules; CI; the runs against AWS's own emulator; a client generated for
{{ $n($t.generated_services) }} of {{ $n($t.services) }} services.

## What remains

### 1. Operations without a signature

A handful of operations are called without credentials: STS `AssumeRoleWithWebIdentity` and
`AssumeRoleWithSAML`, which the models mark as optionally authenticated. Every request is signed here,
so they need credentials all the same.

### 2. Streaming

S3 objects travel whole in memory today, and the operations with event streams are skipped: Bedrock
Runtime `ConverseStream`, Amazon Transcribe's streaming, Kinesis `SubscribeToShard`. The transport has
to hand over bytes as they arrive. The CRT has `aws-c-event-stream` for event streams, and `aws-c-s3`
for parallel transfers.

<CoverageNumbers show="skips" />

### 3. The rest of endpoint resolution

The endpoint rule sets of the models are evaluated: [Where a call goes](/guide/endpoints). What is
left:

- SigV4A, which the CRT signs, for Multi-Region Access Points, CloudFront KeyValueStore and the global
  endpoints of EventBridge and SES;
- S3 Express session authentication;
- the account of the credentials as a parameter of the rules, for DynamoDB's endpoints per account;
- `smithy.rules#operationContextParams`;
- the Outposts ARNs of S3 Control;
- a cache, so that a rule set is parsed once.

[Limits](/project/limits#endpoints) says what a caller sees of each today.

### 4. Typed errors

Each operation lists its errors in the model. Blood's `fails { }` rows could carry them for each
operation, instead of one `aws.Error` matched by code.

### 5. Pagination and waiters

Generated from the marks in the models: {{ $n($t.paginated_operations) }} paginated operations and
{{ $n($t.waitable_operations) }} to wait for.

### 6. Non-blocking FFI

A call holds a Blood worker thread until the CRT answers. The CRT's callbacks should complete a Blood
task instead.

### 7. The rest of the CRT

Standard and adaptive retry strategies with retry quotas, presigned URLs, flexible checksums, and the
SSO and login credential providers. The CRT has both providers, but its default chain does not
reach them yet: the profile provider in aws-c-auth
{{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }} marks SSO and login profiles as not yet
supported.

### 8. rpcv2Cbor and wide structures

<CoverageNumbers show="refusals" />

### 9. macOS and Windows

Only the Linux link settings exist. The CRT supports all three.

### 10. Distribution

The CRT is built from source by a script today. Blood's package story for prebuilt native libraries is
still forming.

## The main risk

Blood itself: pre-alpha, with an FFI and a capability model that may change. The split used here
limits the exposure. The FFI surface is {{ $facts.native_functions }} C functions, the generated
packages contain no logic, and the generator's output format is the only contract between them.
