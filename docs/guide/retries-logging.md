---
title: Retries, logging, your own layer
description: Layers that wrap every AWS call at once - aws.Call.Retry, aws.Call.Logged, and how to write one.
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
  validation error is not sent again.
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

This is one simple policy. The retry strategies of the official SDKs, with retry quotas shared between
calls and an adaptive mode, are not there. And an error that Amazon S3 sends after it answered 200
fails the call but is not sent again: the layer has seen a 200.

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
`end` and `answer`. A layer without the `..` compiles all the same, since all but `send` and
`token` have bodies in `aws.Call`; every call through it is then
[answered whole](/guide/streams#whole-through-a-layer), every upload
[sent whole](/guide/streams#upload-layers), and a call that goes both ways
[fails](/guide/streams#duplex-layers), since it cannot be sent whole. This one reports every call to a service of your own:

<<< @/../examples/guide.blood#own-layer{blood}

What it is handed is an `aws.Request`: the call before it has a URL or a signature.

<!--@include: @/.vitepress/excerpts/request.md-->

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
