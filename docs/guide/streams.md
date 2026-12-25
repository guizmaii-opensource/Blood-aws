---
title: Streams
description: Reading an answer as it arrives - an object of any size piece by piece, and the events of Bedrock, Lambda and the other services that answer with a stream of them.
---

# Streams

A call returns when the answer is whole in memory. For two kinds of answers that is the wrong
moment, and the generated clients have another:

- **A body of any size.** An operation whose answer holds a stream of bytes, Amazon S3 `GetObject`
  first among them, has a second function that hands the body over piece by piece:
  {{ $n($t.streamed_variants) }} of them in {{ $t.services_with_streamed_variants }} services.
- **Events.** An operation that answers with a stream of events returns them one at a time, as the
  service sends them: {{ $n($t.event_stream_operations) }} operations in
  {{ $t.services_with_event_streams }} services, Amazon Bedrock's `ConverseStream` and Lambda's
  `InvokeWithResponseStream` among them.

Both read what a service **sends**. What a program sends is whole in memory still: see
[what is not there](#not-there).

## A body, piece by piece {#bytes}

`get_object` returns the object in an `aws.Blob`. `get_object_stream` takes the same request and
returns as soon as the response has begun:

<<< @/../examples/guide.blood#stream-download{blood}

What it returns is an `aws.Streamed<GetObjectOutput>`:

| | |
|---|---|
| `object.output` | The output of the operation as the status and the headers give it: the length, the type, the ETag, the metadata. Its `body` stays `.None` |
| `object.next()` | The next piece, of {{ $size(65536) }} at most (`aws.PIECE`); `.None` when the body is over |
| `object.read(most)` | The next bytes, `most` of them at most |
| `object.rest()` | Everything that is left, in memory, and the answer closed, whether that succeeds or fails. More than {{ $size(1073741824) }} fails as `ResponseTooLarge`, as a response that comes whole does; `object.body.rest_within(most)` sets a bound of your own |
| `object.close()` | Closes the answer |

Three things follow from the body still being on the wire.

**It has to be closed.** An open response holds a connection. `aws.Streamed` is a linear type, so a
function that can leave without closing it does not compile, and `defer object.close()` right after
the call covers every way out.

**Reading needs `aws.Call`.** The bytes come through the same service the clients send through, so the
function that reads says `needs { aws.Call }` next to its client. A program that provides
`aws.s3.S3.Live` has provided `aws.Call` already.

**A slow reader slows the server down.** The transport reads no further ahead than
{{ $size($facts.shim.stream_window_bytes) }}, and stops reading from the connection until the program
has taken some. Memory stays bounded however large the object is and however slowly the file is
written. The limit of {{ $size($facts.shim.max_body_bytes) }} on an answer that is held whole does not
apply to one that is not.

An operation that fails still fails as a whole: a response that is not a success comes with its body,
and is the `aws.Error` of the call, as ever.

### Stopping early

Closing before the end is how to stop. Nothing more is read, and the connection is closed with the
answer, because the rest of the body is still on its way down it:

<<< @/../examples/guide.blood#stream-stop{blood}

A new connection costs a TCP and a TLS handshake. Where the part you want can be named, as with the
`range` of `GetObject`, asking for that part alone is cheaper than closing early.

## Events {#events}

An operation that answers with events returns an `aws.Events<Output, Event>`. This is a Lambda
function that streams its response:

<<< @/../examples/guide.blood#events-read{blood}

| | |
|---|---|
| `answer.output` | What the head of the response said: here the status and the version that ran |
| `answer.next()` | The next event; `.None` when the service has sent its last |
| `answer.rest()` | Every event that is left, in memory, and the answer closed, whether that succeeds or fails |
| `answer.close()` | Closes the answer. It is linear too |

An event is the union of the model as the generator writes every union: a structure of optional
members, of which the service sets one. So a loop over a stream is a chain of
`if event.member is .Some(x)`.

The same with a model on Amazon Bedrock, which answers `ConverseStream` a few words at a time:

<<< @/../examples/guide.blood#events-converse{blood}

[`examples.bedrock.main`](/guide/examples#bedrock) is a whole program around this call, and CI runs
it against AWS Emulator.

### What can come down a stream

| The service sends | `next()` |
|---|---|
| An event of the model | `.Some(event)` |
| An event this client does not know | Passes over it and waits for the next: AWS adds events to its streams over time |
| An error of the model, such as Bedrock's `throttlingException` | Fails with `kind: .Service`, the code of the error (`aws.bedrockruntime.error.THROTTLING_EXCEPTION`) and its message. The stream is over |
| An error the model does not have | Fails with `kind: .Service` and the code the service gave. The stream is over |
| An event whose payload cannot be read | Fails as `MalformedEvent`. The events after it can still be asked for |
| Bytes that are no event stream, or a damaged frame | Fails as `MalformedEvent`, and so does every `next` after it |
| Nothing more: the body ended as it should | `.None` |

Every failure of `next()` carries the request id of the response it came in, as `request_id`: an
error the service sent, an event that cannot be read, and a connection that broke or went quiet
alike.

The frames are checked as they are read: each message of `application/vnd.amazon.eventstream` carries
two CRC-32 checksums, and one that does not add up is refused. [`aws.eventstream`](/reference/api/eventstream)
is the codec, in pure Blood.

### When the call returns

The call returns with the first bytes of the body. The transport learns that the head of a response
is whole as it reads what comes behind it, so for a stream of events that moment is the first event.
With an awsJson or an rpcv2Cbor service, such as CloudWatch Logs `StartLiveTail`, the output of the
operation travels as the first message of the stream, and the call returns once that message is
read.

The time to the first event is therefore a wait like any other, with the bound the next section
describes. A model that thinks for longer than that before its first word needs a longer
`request_timeout_ms`.

## Waiting {#waiting}

[`request_timeout_ms`](/guide/configuration#timeouts) bounds one wait, not the whole answer: the wait
for the first byte of the body, and then each wait for more of it. A stream may run for hours, as long
as something comes within every `request_timeout_ms`, which is a minute unless
[`aws.crt.Options`](/guide/configuration#aws-crt-options) says otherwise.

A read that gets nothing in that time fails as [`Timeout`](/guide/errors), a `Transport` error. That
is not the end: the response is still open, and reading again waits again. A stream with long
silences, a live tail of logs for one, is read with that in mind:

<<< @/../examples/guide.blood#events-quiet{blood}

What the layers around a call do with one that streams:

| Layer | With a streamed call |
|---|---|
| [`aws.Call.Retry`](/guide/retries-logging) | Sends the call again until a response has begun, a call that timed out before its first byte included. It never retries a read: a stream that breaks in the middle is the caller's to start again |
| [`aws.Call.Logged`](/guide/retries-logging#logging) | Logs the call when its response has begun, with the time to that moment |
| A layer of your own that wraps `send` and ends in `..` | Sees the request, and the status and the headers of the response. The `..` passes the reading and the closing on |
| A layer of your own that does not end in `..` | Gets every answer whole: see below |
| A task that is cancelled | The read it waits in fails as `Cancelled`, and `defer` closes the answer on the way out |

### A layer without `..` {#whole-through-a-layer}

A layer that wraps `aws.Call` or `aws.Transport` passes on what it does not give by ending in `..`,
and the reading and the closing of an open response are among that. A layer that gives `send` and
stops there passes neither on. Every such layer written for 0.2.0 is one: `aws.Transport` had `send`
alone then, and `aws.Call` had `send` and `token`.

So a client asks before it asks for an open response: `aws.Call.streams()`, which `aws.Call.Live`
passes on to the transport. The answer is no unless every layer on the way passes the question on.
Through a layer without `..` the call is therefore answered whole, as every call was in 0.2.0, and
`next()` reads that answer from memory. Nothing breaks, and nothing arrives early either: an object
is held whole, up to {{ $size(1073741824) }}, and a stream that does not end runs into
`request_timeout_ms`. Ending the layer in `..` is the cure.

## Connections {#connections}

A response that is read to its end gives its connection back to the pool, and the next call uses it.
One that is closed before its end closes its connection.

Calls that may stream have connection pools of their own, beside those of the calls that do not: for
each endpoint, up to [`max_connections`](/guide/configuration#aws-crt-options) of each. So that many
streams to one endpoint can be open at once, and a program that holds them all open makes its next
streamed call to that endpoint wait for one to end. [The C shim](/reference/shim#streams) says why the
pools are apart.

## Testing code that reads a stream {#testing}

Nothing about a fake changes. A fake `aws.Call` answers whole, and the client reads that answer from
memory; a fake of the client answers with `aws.Streamed.of` or `aws.Events.of_events`.
[Testing your code](/guide/testing#streams) shows each.

## What is not there {#not-there}

- **Sending a stream.** A request body is whole in memory. An object too large for that is uploaded
  [in parts](/guide/s3#multipart-upload).
- **Events in a request.** The {{ $n($t.skipped_operations) }} operations that are still left out
  all have an event stream the program would have to send, or one the service sends over HTTP/2 only:
  [Limits](/project/limits#streaming) lists them.
- **An operation without input** has no `_stream` variant.
- **Putting a broken stream back together.** A download that breaks is started again by the caller,
  from where it stopped if the service takes a range.

[Roadmap](/project/roadmap) has the plan for the first two.
