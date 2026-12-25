---
title: Errors
description: aws.Error - its kinds, codes, the constants generated from the model, and what makes an error retryable.
---

# Errors

Every operation of every service fails with one type, `aws.Error`. It is an ordinary structure:

<<< @/.vitepress/excerpts/error.blood

<!--@include: @/.vitepress/excerpts/error.md-->

## Matching an error of the service

An error that AWS answered with has the kind `Service` and the service's own code. The generator
writes a constant for each code the model names, in the `error` namespace of the package:

<<< @/../examples/guide.blood#errors-match{blood}

`e.is(code)` is true only for an error of the kind `Service` with that code, so it never matches a
failure of the network that happens to carry the same text.

<<< @/.vitepress/excerpts/error-functions.blood

This is the file the generator writes for EventBridge Scheduler, whole:

<<< @/.vitepress/excerpts/generated-errors.blood

The doc comment of each operation lists the errors its model names, and the page of each
[checked-in client](/services/) shows them. A code that is not in the model, such as `AccessDenied`,
is matched by its text: `e.code == "AccessDenied"`.

## Kinds

The kind says which stage failed, and so who has to act:

<<< @/../examples/guide.blood#errors-kind{blood}

| Kind | Meaning |
|---|---|
| `Service` | AWS answered, with a status that is not 2xx. `code`, `message`, `status` and `request_id` are the service's |
| `Transport` | No answer: the connection could not be opened, broke, or ran out of time |
| `Credentials` | No credentials were found, or they could not be resolved in time; or a service that takes a bearer token was given none |
| `Signing` | The request could not be signed |
| `Serialization` | A request could not be written, or an answer was not what the model describes |
| `Config` | The client is not set up, or cannot make this call: no region, an endpoint that is not a URL, [no endpoint for the call](/guide/endpoints#errors), a task that calls after [its layer has ended](/guide/pagination-concurrency#tasks-and-layers) |

### Codes made on this side

An error whose kind is not `Service` was made by the runtime or the binding. These are all of them,
read from the sources when this site is built:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

## How a service's answer becomes an error

`aws.Call.Live` fails a call whose status is not 2xx, and reads the error out of the response the way
the service's protocol writes it:

- **JSON protocols** (awsJson, restJson1): the code is the `x-amzn-errortype` header, or else the
  `__type` or `code` of the body, without its namespace: `com.amazonaws.sqs#QueueDoesNotExist` is
  `QueueDoesNotExist`. The message is the body's `message`, `Message` or `errorMessage`.
- **XML protocols** (restXml, awsQuery, ec2Query): the `Code` and `Message` of the `Error` element.
- **rpcv2Cbor**: the `__type` of the CBOR body, without its namespace, and its `message`. The header
  and the `code` member that name an error in the JSON protocols are not read here.
- **A response with no body to read**, as the answer to a `HEAD` request is: a code that names the
  status. 404 is `NotFound`, 403 is `Forbidden`, 412 is `PreconditionFailed`.

The request id is the `x-amzn-requestid` or `x-amz-request-id` header, or the `RequestId` of an XML
error document. Quote it when you ask AWS about a failed call.

## Retryable errors

`retryable` says whether sending the same request again can succeed. It is `true` for:

- throttling: status 429, and the codes services use for it, such as `ThrottlingException`,
  `TooManyRequestsException`, `ProvisionedThroughputExceededException`, `RequestLimitExceeded` and
  `SlowDown`;
- failures of the service itself: status 500, 502, 503 and 504, and codes such as `InternalFailure`,
  `ServiceUnavailable` and `RequestTimeout`;
- failures of the transport: `Timeout` and `ConnectionError`. A call that was ended from outside, by
  a `with_timeout` around it or by the cancellation of its task, fails as `Cancelled`, which is not
  retryable. Neither is one that was made when its scope was cancelled already, and was not sent.

Nothing is retried unless [`aws.Call.Retry`](/guide/retries-logging) is in the stack. It reads this
field and nothing else.

## An error in the middle of an answer {#in-a-stream}

An answer that is [read as it arrives](/guide/streams) can fail after its call has returned. The
failure is then that of the read, `next()` or `read()`, and it is an `aws.Error` like any other:

- A service that ends a stream of events with an error fails the `next()` that meets it, with
  `kind: .Service` and the code of the error. `status` is `0`, because the response began as a
  success, and `request_id` is that of the response.
- A connection that breaks inside a body fails the read as `ConnectionError`, and a wait for more
  that runs out as `Timeout`, after which [the read can be asked again](/guide/streams#waiting).
  Both carry the `request_id` of the response, and no status.
- An event that cannot be read fails as `MalformedEvent`, a `Serialization` error.

`retryable` says whether making the call again can succeed, as for any error. An error the service
sends in a stream comes without a status, so the client goes by the one the model gives that error:
Bedrock's `internalServerException`, a 500 in the model, is as retryable in a stream as it is in the
answer of a call. `aws.Call.Retry` does not make the call again: it sends one again only until its
response has begun.

## Your own failures

Because `aws.Error` is a structure, your code can fail with one in the same channel:

<<< @/../examples/guide.blood#errors-own{blood}

## At the end of `main`

`describe()` gives one line for a log or for the last `catch` of a program. A program started without
a region prints:

```text
config error NoRegion: set AWS_REGION or AWS_DEFAULT_REGION
```

A service error also has its status and request id in that line.

## Testing how your code handles an error

A fake `aws.Call` can answer with any error, so the paths that are hard to reach against AWS are easy
to test:

<<< @/../examples/guide_tests.blood#test-error{blood}

[Testing your code](/guide/testing) shows the `Scripted` layer this uses.

## What is not there

Each operation's model lists the errors it can answer with. Here they are codes to match, not types:
a function's `fails` says `aws.Error` whatever it calls. See [Roadmap](/project/roadmap).
