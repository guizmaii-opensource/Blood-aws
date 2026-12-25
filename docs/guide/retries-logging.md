---
title: Retries, logging, your own layer
description: Layers that wrap every AWS call at once - aws.Call.Retry, the standard and adaptive retry strategies of the SDKs, aws.Call.Logged, and how to write one.
---

# Retries, logging, your own layer

Every client of every service sends its calls through one service, `aws.Call`. A layer that provides
`aws.Call` and also needs it wraps whatever was provided before it, and so sees every call of every
client. zio-aws calls this an aspect. Retries and logging come with the runtime, and writing one of your own
takes a dozen lines.

<<< @/.vitepress/excerpts/call.blood

## Retries

Without a retry layer a call is sent once. `aws.Call.Retry(policy)` sends it again when its error says
that can succeed:

<<< @/.vitepress/excerpts/call-retry.blood

- **What is retried.** Errors whose `retryable` is `true`: throttling, a 5xx answer, a connection that
  failed or timed out. [Errors](/guide/errors#retryable-errors) has the list. A refusal such as a
  validation error is not sent again. Since 0.5.0 an error
  [the model of the service marks as retryable](#model-marks) is `retryable` too, whatever its
  status, an error Amazon S3 sends [after it answered 200](#late-errors) is retried when its
  code is in the list, and so is a whole answer whose body does not have
  [the checksum it states](/guide/s3#checksums): `aws.Call.Live` fails that try as
  `ChecksumMismatch`.
- **Each try is a new request.** The layers underneath sign it afresh, so its signature carries the
  time of the try.
- **The idempotency token stays the same.** A client asks for the token once, before the first try, so
  the service can tell a retry from a second call. See [Idempotency tokens](/guide/idempotency).

### The policy

<<< @/.vitepress/excerpts/retry-policy.blood

<!--@include: @/.vitepress/excerpts/retry-policy.md-->

The pause before a try doubles from `base_delay_ms`, stops growing at `max_delay_ms`, and is then a
random value between half of that and all of it, so that many clients that failed together do not come
back together. With the defaults the second try waits 50 to 100 ms and the third 100 to 200 ms.

A policy is a value. Name only what differs from the defaults, or write them all:

<<< @/../examples/guide.blood#retry-policy{blood}

### Testing it without waiting

`aws.Call.Retry` sleeps on `std.sys.Clock`. A test provides `std.sys.Clock.Test`, on which sleeping
moves the clock's reading and returns at once:

<<< @/../examples/guide_tests.blood#test-retry{blood}

### What it is not

This is one simple policy, and every call stands alone. It has no retry quota, it does not read
`Retry-After`, and it never slows the sending down.

The retry strategies of the official SDKs are two layers of their own:
[The retry strategies of the SDKs](#sdk-strategies).

Nor does it put an answer back together that is [read as it arrives](/guide/streams). Such a call is
sent again until its response has begun. What fails after that fails a read, and the layer leaves
reads alone: it wraps the sending of a call, and nothing can send half an answer again.

And it does not retry an upload: a call whose body is
[written piece by piece](/guide/streams#uploads), with an `_upload` function. Such a request is sent
once. The bytes that went out are not kept, so there is nothing to send again, and the layer passes
the upload on to the layer underneath. A `write` or a `finish` that fails says whether another
upload could get past it, in `retryable`, and starting that one is the caller's. The plain
operation, `put_object` beside `put_object_upload`, has its body in memory and is retried as ever.

Nor does it retry a call that [goes both ways](/guide/streams#duplex), which is sent events while
it answers. It is sent once, and one that breaks is the caller's to start again from its first
event.

## The retry strategies of the SDKs {#sdk-strategies}

*New in 0.5.0.* Two more layers retry the way the AWS SDKs do:
`aws.Call.Retry.Standard(strategy)` and `aws.Call.Retry.Adaptive(strategy)`.

<<< @/.vitepress/excerpts/call-retry-sdk.blood

Either one is written where `aws.Call.Retry(policy)` would be, in its place. Both need
`std.sys.Random` beside the clock, for the jitter and for the id of a call. `aws.Call.Live` needs it
already, so a stack that has `aws.Call.Live` has it. A test provides `std.sys.Random.Fixed`, or a
layer of its own. This is a test of the runtime (<SourceLink path="aws/retry_tests.blood" />).
`RtScripted` is a fake `aws.Call` of that file, which plays answers back, and `RtDice(0)` gives
random bytes that are all zero, so every pause of the backoff is 0:

<<< @/.vitepress/excerpts/test-retry-adaptive.blood

What the two layers share with `aws.Call.Retry`:

- They retry the same errors: those whose `retryable` is `true`, and
  [an error after a 200](#late-errors).
- Each try is signed afresh, with the idempotency token of the first.
- A call that is [read as it arrives](/guide/streams) is sent again until its response has begun,
  and no read is retried. An [upload](/guide/streams#uploads) and a call that
  [goes both ways](/guide/streams#duplex) pass through untouched and are sent once.

What they add:

- **A pause with full jitter.** The pause before a retry is a random time below a bound. The bound
  is `base_delay_ms` for the first retry and doubles with each one after, up to `max_delay_ms`.
  With the defaults the second try waits less than 500 ms and the third less than 1000 ms. The
  pause can be 0.
- **The pause a service asks for.** A failed answer can say how long to wait: `x-amz-retry-after`
  in milliseconds, or `Retry-After` in seconds. The layer waits the longer of that and its own
  backoff, and never more than `max_delay_ms`. `x-amz-retry-after` is read first. A `Retry-After`
  that is a date is not read.
- **A retry quota**, described below.
- **Two headers on every try.** `amz-sdk-invocation-id` is a version 4 UUID, the same for every try
  of a call. `amz-sdk-request` is `attempt=N; max=M`, the number of the try and `max_attempts`.
  They are set before the request is signed, so they are signed like any other header. They are
  set by name: a header of that name the request already has is replaced where it stands,
  whatever its case, so a try carries each of the two once. With one of these layers above
  another, what is sent is what the layer next to the wire says. The layer copies the request
  once for all the tries of a call, body included, and the caller's request is not touched. An
  upload and a call that goes both ways carry neither.

### The strategy

<<< @/.vitepress/excerpts/retry-strategy.blood

<!--@include: @/.vitepress/excerpts/retry-strategy.md-->

A strategy is a value, like a policy. `aws.RetryStrategy {}` has the defaults, and
`aws.RetryStrategy { max_attempts: 4 }` changes one of them.

### The retry quota {#quota}

A client that retries every failed call multiplies its load on a service that is failing. The
quota is a count of tokens that retries draw on:

- It starts with `quota` tokens, 500 by default.
- A retry takes 5 tokens. After a failure to connect or a timeout it takes 10. A timeout the
  service reports, `RequestTimeout` or `RequestTimeoutException`, counts as a timeout.
- When fewer tokens are left than a retry costs, the retry takes what is left and is made.
- When no token is left, a failed call is not sent again. Its error is returned as it is.
- A call that succeeds at its first try gives 1 token back. A call that succeeds after retries
  gives back what its last retry took. A call that fails for good gives nothing back.
- The quota never holds more than it started with.
- `quota: 0` means no quota: every retry the other rules allow is made.

Each `provide` of the layer has its own quota. Under one `provide`, the calls of all tasks share
it, with one quota for each service, told apart by `Api.sdk_id`. So one service that fails does not
take the retries of another.

### The numbers

| | `aws.Call.Retry` | `aws.Call.Retry.Standard` | `aws.Call.Retry.Adaptive` |
|---|---|---|---|
| Tries in all, by default | 3 | 3 | 3 |
| `base_delay_ms`, by default | 100 | 500 | 500 |
| `max_delay_ms`, by default | 20,000 | 20,000 | 20,000 |
| Pause before the second try, by default | 50 to 100 ms | 0 to 499 ms | 0 to 499 ms |
| Pause before the third try, by default | 100 to 200 ms | 0 to 999 ms | 0 to 999 ms |
| `Retry-After`, `x-amz-retry-after` | Not read | Honoured, up to `max_delay_ms` | Honoured, up to `max_delay_ms` |
| Retry quota for each service | None | 500 tokens | 500 tokens |
| A retry takes | | 5 tokens, or 10 after a transport failure or a timeout | The same |
| A success gives back | | 1 token, or what its last retry took | The same |
| `amz-sdk-invocation-id`, `amz-sdk-request` | Not sent | On every try | On every try |
| Limit on the rate of sending | None | None | From the first throttling error of a service |
| Needs | `std.sys.Clock` | `std.sys.Clock`, `std.sys.Random` | `std.sys.Clock`, `std.sys.Random` |

The numbers of the quota and of the backoff are those of `aws-c-io`, AWS's own C library: 500, 5,
10 and 1 in `standard_retry_strategy.c`, 500 ms, 20 seconds and full jitter in
`exponential_backoff_retry_strategy.c`. One number differs: `aws-c-io` allows 5 retries by default,
and `RetryStrategy` allows 3 tries in all.

### Adaptive {#adaptive}

`aws.Call.Retry.Adaptive` is `aws.Call.Retry.Standard` with a limit on how fast calls are sent to a
service that throttles.

- The limit is off until the first throttling error of a service. A service that never throttles
  is sent to at once.
- From then on every try takes a token from a bucket, and waits while the bucket has none. That
  includes the first try of a call, so a call can wait before it is sent at all, without having
  failed.
- A token is taken only when one is there. A try that finds none takes nothing, sleeps for the
  time the rest of one token takes to come at the rate of that moment, and asks again. So the
  bucket is never in debt, and a rate that has grown back shortens the wait.
- No sleep is longer than `max_delay_ms`: a longer wait is slept in slices. That bounds each
  sleep, not their sum. How long a try waits for its token in all is not bounded: while a
  service throttles, tries go out at the rate the limit allows, and the tries of the tasks
  that wait at once go out one after the other.
- In a scope that is cancelled the wait ends at once, with no token taken.
- A clock that steps back fills nothing and takes nothing away.
- A throttling error cuts the rate the bucket fills at to 0.7 of the rate calls were sent at
  lately, or of the bucket's own rate when that is lower. While no throttling error comes, the rate grows back along a cubic curve. It is never above
  twice the measured rate of sending, and never under one token in two seconds.
- The limit is shared like the quota: by the calls to one service under one `provide` of the
  layer.
- A throttling error is one with status 429, one whose code the runtime knows for throttling, and
  one [the model marks as throttling](#model-marks).

In the test above the first try is throttled, so the second waits two seconds, the lowest rate.
With `max_delay_ms: 300`, another test of the runtime sees the same two seconds slept in seven
sleeps, none longer than 300 ms.

### What a model marks retryable {#model-marks}

*New in 0.5.0.* A model can mark an error as one another try can get
past, with the trait `smithy.api#retryable`, and say of it that it is throttling. The generator
reads the trait. On today's models 276 errors in 125 services carry it, 81 of them as throttling.

- The codes of the marked errors of a service are in its `@aws.api(...)`, under `retryable` and
  `throttling`, with a space between them. The client carries them in `aws.Api`, in the fields
  of the same names. DynamoDB has `retryable: "ReplicatedWriteConflictException"`.
- An error whose code is in `retryable` has `retryable: true`, whatever its status. So all three
  retry layers send its call again.
- An error whose code is in `throttling` counts as throttling for `aws.Call.Retry.Adaptive`.
- The statuses and codes the runtime knows count as before. A mark adds to them and takes
  nothing away.
- 27 errors in 21 services were not retried before, because neither their status nor their code
  said so. DynamoDB's `ReplicatedWriteConflictException`, a 400, is one of them.
- An error that ends [a stream of events](/guide/errors#in-a-stream) is marked through the union
  of the events: `aws.EventUnion.error_retryable`.
- [An error after a 200](#late-errors) is retried by the codes the runtime knows. The mark
  `retryable` is not read there.

### An error after a 200 {#late-errors}

*New in 0.5.0.* Amazon S3 answers some calls with status 200 and an error
document as the body, `CopyObject`, `UploadPartCopy` and `CompleteMultipartUpload` among them. The
client fails such a call when it reads the output, as 0.4.0 did. All three retry layers now count
such an answer as a failed try:

- The answer is whole, its status is a success, and its body is an XML document whose root is
  `<Error>` with a `<Code>`. A byte-order mark, an XML declaration and comments may stand before
  the root.
- The call is marked `late_errors` in its [`aws.Request`](#your-own-layer). A client of a
  restXml service sets the mark for an operation whose output is read from an XML document. A call that is not marked is left
  alone, whatever its answer holds: an object in S3 can be such a document.
- The error is retried when its code is a retryable one, such as `InternalError` or `SlowDown`. The
  status is 200, so only the code can say it. `AccessDenied` in such a document is returned at
  once.
- The quota of the two new layers counts it as a failure.
- When the tries are used up the call fails with that error, as it did before: `status` is 200 and
  `retryable` is `true`.

This test is in the examples. `Late(n)` stands in for S3 and answers the first `n` calls with such a
document:

<<< @/.vitepress/excerpts/test-retry-late.blood

### What is not verified {#not-verified}

- **Nothing here has met AWS.** The three layers run against scripted answers in the tests of the
  runtime and of the examples. No test has seen a service throttle, send `Retry-After`, or answer
  200 with an error.
- **The constants of the adaptive limiter were written from memory** of how the SDKs behave: 0.7,
  the scale of the cubic curve 0.4, the smoothing of the measured rate 0.8, the lowest rate 0.5
  tokens a second. They were not checked against the source of an SDK. The tests pin down what
  this code does with them, not that an SDK does the same.
- **The numbers of the quota and of the backoff were read in `aws-c-io`.** That an AWS SDK built on
  other code uses the same ones was not checked.
- **Which errors are retried comes from tables of statuses and codes** in the runtime, and from
  [the marks of the models](#model-marks). No test has seen a service send a marked error. The
  tests of the generator answer a call with DynamoDB's `ReplicatedWriteConflictException` from
  a fake.
- **How long the adaptive limiter makes a try wait in all is not bounded**, as
  [Adaptive](#adaptive) says. `max_delay_ms` bounds one sleep.
- **An independent review of this code was made** before 0.5.0, and what it found was fixed.
  [The roadmap](/project/roadmap#what-the-reviews-found) names the findings.

### Upgrading from 0.4.0 {#upgrading}

Code written for 0.4.0 compiles unchanged. What behaves differently:

- **`aws.Call.Retry` can send more requests than before.** A call that S3 answers with 200 and a
  retryable error is now sent again, up to `max_attempts` times. Nothing else about that layer
  changed: 3 tries, 100 ms, half of the pause jittered, no quota.
- **A layer that builds an `aws.Request` field by field** should copy `late_errors` from the
  request it was given. One that changes a clone of the request, as the layers of this page do,
  keeps it.
- **An error a model marks as retryable is now `retryable`**, so `aws.Call.Retry` sends its call
  again where 0.4.0 returned the error at once: see [What a model marks retryable](#model-marks).
- **A whole answer whose body does not have the checksum it states** fails its try inside
  `aws.Call.Live`, as `ChecksumMismatch`, and a retry layer sends the call again: see
  [Checksums](/guide/s3#checksums).
- **The headers `amz-sdk-invocation-id` and `amz-sdk-request` are sent only through the two new
  layers.** A stack with `aws.Call.Retry` sends neither, as before.
- **`Adaptive` can sleep before a first try**, once a service has throttled.
- **The quota and the limit belong to one `provide` of the layer.** A program that provides the
  layer in two places has two quotas. Under one `provide` they are kept for each service.

## Logging

`aws.Call.Logged` writes one line for each call through `std.Log`:

<<< @/.vitepress/excerpts/call-logged.blood

A call that succeeds is logged at `info` with the message `aws call`, a call that fails at `warn` with
`aws call failed`. The fields are `service`, `operation`, `status`, `ms` and, for a failure, `code`.
For an answer that is read as it arrives, the line is written when the response has begun, and `ms`
is the time to that moment. A call whose body is [written piece by piece](/guide/streams#uploads),
or that [goes both ways](/guide/streams#duplex), does not go through `send`. It has a line for its
beginning, `aws call begun` with `service` and `operation`, or `aws call failed` when it could not
begin. What becomes of it afterwards is not logged.

`std.Log` is a service like any other, so the program decides where the lines go. This layer writes
them to standard error:

<<< @/../examples/guide.blood#log-layer{blood}

<<< @/../examples/guide.blood#wiring-logged{blood}

## Order

Among wrapping layers, the one written last is outermost. Whether `Logged` is written before or after
`Retry` decides whether every try is logged or the call as a whole:
[Wiring a program](/guide/wiring#order) shows both, with the tests that pin them down.

## Your own layer

A wrapping layer implements `send` and leaves the other operations of `aws.Call` to the layer
underneath with `..`: `token`, the two that read and close a response that is still open,
`streams`, which says whether one may be asked for, the four of an upload, `uploads`, `begin`,
`write` and `finish`, and the four more of a call that goes both ways, `begin_events`, `frame`,
`end` and `answer`. Since 0.5.0 there is `presign` as well, and
a layer without the `..` [presigns nothing](/guide/s3#presigned): it fails as `NoPresigning`.
A layer without the `..` compiles all the same, since all but `send` and
`token` have bodies in `aws.Call`; every call through it is then
[answered whole](/guide/streams#whole-through-a-layer), every upload
[sent whole](/guide/streams#upload-layers), and a call that goes both ways
[fails](/guide/streams#duplex-layers), since it cannot be sent whole. This one reports every call to a service of your own:

<<< @/../examples/guide.blood#own-layer{blood}

What it is handed is an `aws.Request`: the call before it has a URL or a signature.

<!--@include: @/.vitepress/excerpts/request.md-->

In 0.4.0 the structure ended at `http2`: the fields after it are new in 0.5.0, each with a
default. A layer that looks for [an error after a 200](#late-errors) in an answer reads
`late_errors`. A layer that makes a new request from the one it was given should carry the new
fields over: without `checksum_answers`, for one, `aws.Call.Live` does not check a whole answer
against the checksum it states.

A layer can change the request too. This one adds a header to every call, before it is signed:

<<< @/../examples/guide.blood#own-header{blood}

Neither of these two sees a call whose body is [written piece by piece](/guide/streams#uploads):
such a call goes through `begin`, not `send`, and the `..` passes it on untouched. A layer that is
to count uploads, or to put its header on them, gives `begin` as well, the way `aws.Call.Bearer`
does (<SourceLink path="aws/call.blood" />). The same holds for a call that
[goes both ways](/guide/streams#duplex), with `begin_events`.

Things a layer of this shape can do: count calls, measure them, trace them, refuse some operations in
a test environment, record requests, or cache answers that never change. Only a whole answer is one
to keep: a response that came back open (`stream` is not 0) belongs to the one caller that reads it
and closes it.

### What a layer cannot see

A wrapping layer of `aws.Call` sees a call after the client has encoded it: `req.body` is bytes, not
the request structure. To act on requests and answers as the structures they are, wrap the client's
own service instead. Such a layer names the operations it cares about and leaves the others to the
layer underneath with `..`. It is written after the client's `Live`:

<<< @/../examples/guide.blood#own-typed{blood}
