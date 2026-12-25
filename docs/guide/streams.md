---
title: Streams
description: Reading an answer as it arrives and writing a request body as it comes - an object of any size piece by piece, both ways, and the events of Bedrock, Lambda and the other services that answer with a stream of them.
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

Both read what a service **sends**. The same holds the other way for one kind of request:

- **A request body of any size.** An operation whose input holds a stream of bytes, Amazon S3
  `PutObject` first among them, has a second function that takes the body piece by piece:
  {{ $n($t.upload_variants) }} of them in {{ $t.services_with_upload_variants }} services. Other SDKs
  call this request streaming, or a streaming upload: see [a request body, piece by piece](#uploads).

Events that a program sends are not there yet: see [what is not there](#not-there).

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

## A request body, piece by piece {#uploads}

`put_object` takes the object in an `aws.Blob`, whole. `put_object_upload` takes the same request
with its `body` left unset, and an `aws.UploadOptions`. It sends the request with everything the
input says, and returns an `aws.Upload<PutObjectOutput>` that the body is written to. This is the
function of the [S3 example](/guide/examples#s3) that does it, and then reads the object back to
compare:

<<< @/.vitepress/excerpts/upload-example.blood

| | |
|---|---|
| `upload.write(piece)` | Hands over the next bytes of the body. It returns when the transport has taken them |
| `upload.finish()` | Ends the body, waits for the answer and returns the output of the operation, here a `PutObjectOutput`. An operation without an output gives an `aws.NoOutput`. An upload answers once |
| `upload.written()` | How many bytes were written so far |
| `upload.close()` | Closes the upload. Before `finish` that gives the request up, and its connection with it: the service gets no end of the body. After `finish` nothing is lost |

What is in memory is the piece in hand, whatever the size of the body.

**It has to be closed**, as an answer that is read as it arrives has to be, and for the same reason:
a request under way holds a connection. `aws.Upload` is linear, and `defer upload.close()` right
after the call covers every way out. **Writing needs `aws.Call`** next to the client, as reading
does, and an upload stays with the task that has it.

**A slow service slows the writer down.** One piece is on its way at a time, of
{{ $size($facts.shim.stream_window_bytes) }} at most: `write` cuts a larger one up. The next is taken
when that one is on the wire, so `write` waits while the connection takes no more, and memory stays
bounded however slowly the service reads. The task waits on a descriptor, as it does
[for a response](/reference/shim#waiting), and keeps no worker of Blood's pool meanwhile.

### What the upload is told first {#upload-options}

<<< @/.vitepress/excerpts/upload-options.blood

<!--@include: @/.vitepress/excerpts/upload-options.md-->

**The length.** With `length`, or with a `content_length` in the input, the request goes out with a
`Content-Length`, and the body is exactly that many bytes. A `write` past them fails as
`InvalidRequest`, and so does a `finish` before them. Where both are given they have to agree.
Without a length the body goes out in chunks, with `Transfer-Encoding: chunked`, which not every
service takes. Amazon S3 wants the length before the body starts: give `length` for S3.

**The signature.** A request is signed before its body is there, so the signature cannot be made of
the body the usual way. What it says of the body instead depends on the service:

| The service | What is signed | `sha256` |
|---|---|---|
| Amazon S3 and what signs like it: the signing names `s3`, `s3express`, `s3-outposts` and `s3-object-lambda` | `UNSIGNED-PAYLOAD`: the signature covers the request and its headers and not the body, which TLS protects on its way | Not needed |
| An operation whose model says `aws.auth#unsignedPayload`, in any service | The same | Not needed |
| Any other service signed with Signature Version 4 | The SHA-256 of the body, which the service checks the body against | Required: the hash of the whole body, in 64 lowercase hex digits |

Without the hash where it is required, the call fails before anything is sent, as a `Config` error
with the code `InvalidRequest`. The doc comment of each `_upload` function says whether its service
wants it. A hash that is given is what the signature says, for Amazon S3 as well. A service that
takes a [bearer token](/guide/credentials#bearer) signs nothing, and needs none.

The `body` of the input stays unset: an input that holds one is refused, as `InvalidRequest`. And
the client sends no `Content-MD5` with an upload, since that takes the whole body: a service that
wants a checksum is given one in a header of the input.

### When the service answers early {#refused-upload}

A service can answer before the body is through, as one that refuses the upload with a 403 does.
The upload then ends with that answer: the `write` that finds out fails with the `aws.Error` of the
service, its code, its status and its request id, and the rest of the body is not sent. A success
that comes before the body was whole is no success: it fails as `UploadCut`, a `Transport` error.

After a `write` or a `finish` that failed, the upload is over, and `close` is what is left.

### What the layers do with an upload {#upload-layers}

An upload does not go through `send`. `aws.Call` has four operations for it, which `aws.Call.Live`
hands on to the transport: `uploads`, which says whether a body can be written piece by piece here,
`begin`, `write` and `finish`.

| Layer | With an upload |
|---|---|
| [`aws.Call.Retry`](/guide/retries-logging) | Passes it on. An upload is sent once: the bytes that went out are not kept, so nothing can send them again. A failure says whether another upload could get past it (`retryable`), and starting that one is the caller's. The plain operation, whose body is in memory, is retried as ever |
| [`aws.Call.Logged`](/guide/retries-logging#logging) | Passes it on, and logs nothing: it logs what goes through `send` |
| `aws.Call.Bearer` | Puts its token on the request that is begun, as it does on one that is sent |
| A layer of your own that wraps `send` and ends in `..` | Does not see an upload: the `..` passes `begin`, `write` and `finish` on. To see uploads, give `begin` as well |
| A layer of your own that does not end in `..` | Gets the body whole, in `send`: see below |

**A layer without `..`**, and a fake in a test that gives `send` alone, answers no to `uploads`:
the four operations have bodies in the declarations of `aws.Call` and `aws.Transport`, so such a
layer compiles as it did. The upload then keeps the pieces, and `finish` sends them in one ordinary
request, through `send`. Nothing breaks, and nothing is saved either: the body is in memory, up to
{{ $size(1073741824) }}, past which `write` fails as `InvalidRequest`. That request is like any
other: it is signed over its body, so no `sha256` is needed, and a retry layer may send it again.
[Testing your code](/guide/testing#uploads) shows a fake of each kind.

### Waiting for an upload {#upload-waiting}

[`request_timeout_ms`](/guide/configuration#timeouts) bounds one wait here too, and not the whole
upload: the wait for a connection, the wait for a piece to go out, and the wait for the answer once
the body is whole. The time starts again with each piece that is handed over, and what the program
takes to bring the next piece does not count. An upload may take hours, as long as it keeps going.

A `write` that the service took nothing of for that long fails as `Timeout`, and the request is
closed, unfinished. That is the end of the upload, unlike [a read that timed out](#waiting): a body
in chunks that was ended there would pass for whole. A task that is cancelled fails its `write` or
its `finish` as `Cancelled`, and `defer` closes the upload on the way out.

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

Nor does it for code that writes a body piece by piece: a fake that gives `send` alone is sent the
body whole, in one request. See [Testing your code](/guide/testing#uploads).

## What is not there {#not-there}

- **Events in a request.** The {{ $n($t.skipped_operations) }} operations that are still left out
  all have an event stream the program would have to send, or one the service sends over HTTP/2 only:
  [Limits](/project/limits#streaming) lists them.
- **A checksum of a body that is written piece by piece.** The client computes none: no trailer
  behind the body (`aws-chunked`), and no `x-amz-checksum-*` or `Content-MD5` of its own making.
  One that the caller knows goes in a header of the input.
- **A body that is no payload.** Only an operation of a REST service whose input holds a stream of
  bytes has an `_upload` variant. A document that the client encodes is whole in memory.
- **An operation without input** has no `_stream` variant.
- **Putting a broken stream back together.** A download that breaks is started again by the caller,
  from where it stopped if the service takes a range. An upload that breaks is started again from
  its first byte, or [in parts](/guide/s3#multipart-upload), where only the part is.

[Roadmap](/project/roadmap) has the plan for the first.
