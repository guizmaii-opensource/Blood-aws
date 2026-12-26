---
title: Streams
description: Reading an answer as it arrives and writing a request as it comes - an object of any size piece by piece, both ways, the events of Bedrock, Lambda and the other services that answer with a stream of them, and calls that send events while they are answered, over HTTP/2.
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

Both read what a service **sends**. The same holds the other way, for what a program sends:

- **A request body of any size.** An operation whose input holds a stream of bytes, Amazon S3
  `PutObject` first among them, has a second function that takes the body piece by piece:
  {{ $n($t.upload_variants) }} of them in {{ $t.services_with_upload_variants }} services. Other SDKs
  call this request streaming, or a streaming upload: see [a request body, piece by piece](#uploads).
- **Events, while the service answers.** An operation whose input and output are both streams of
  events is a call that goes both ways, over HTTP/2: {{ $n($t.duplex_operations) }} operations in
  {{ $t.services_with_duplex }} services, Amazon Transcribe's `StartStreamTranscription` among
  them. Other SDKs call this a bidirectional stream: see [a call that goes both ways](#duplex).

::: warning Not yet met by a service
The calls that go both ways, and HTTP/2 under them, came with 0.4.0. They have been run against peers the tests play, on the loopback address and without
TLS, and against no AWS service and no emulator: see [what has run](#duplex-tested).
:::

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

### A body with a checksum {#checked}

The body of an answer that states a checksum of it is checked as it is read. Of the generated
clients that is Amazon S3 `get_object_stream`, `get_object_annotation_stream` and `get_part_stream`,
which [ask for the checksum](/guide/s3#checksums) unless the request has a `range`. An answer that
is a range of an object is [not checked](/guide/s3#checksums). New in 0.5.0: 0.4.0 checked nothing.

The bytes are summed as they are handed over. At the end of the body the sum is compared with what
the answer stated, and the read that would say that the body is over fails instead, as
`ChecksumMismatch`. That failure has `retryable: false`, and no retry layer sees it: the bytes were
handed over already. A caller that asks again reads again from the first byte.

| | With a checksum that does not match |
|---|---|
| `next()`, `read(most)` | Hand every piece over as before. The call that would answer `.None` fails, and fails again each time it is asked |
| `rest()`, `rest_within(most)` | Fail, and hand nothing over. The answer is closed |
| `close()` before the end | Checks nothing |

So damaged bytes are learned of at the end and no sooner. What `next()` handed over is not known to
be right until `next()` has answered `.None`. A reader that acts on the bytes as they come, and
cannot take that back, reads the body whole first, with `rest()`. One that writes a file keeps the
file apart until the end. A body that is closed early is not checked at all.

This test of the generated S3 client reads an answer both ways, for each algorithm the client
computes:

<<< @/.vitepress/excerpts/test-checksum-get.blood

`aws.Body.checked(response, stated)` builds such a body, and `aws.Body.of` one that is not checked.
A fake of a generated client answers with `aws.Body.of_bytes`, which checks nothing.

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

An event is the union of the model as the generator writes
[every union](/guide/calling-services#unions): an `enum` with one variant for each event. So a loop
over a stream is a `match`, or `if event is .PayloadChunk(chunk)` for one event alone. The `enum` has
the variant `Unknown` as every union has, and a `match` needs an arm for it, or `_`. A stream does
not hand it over: an event this client does not know is [passed over](#what-can-come-down-a-stream).

::: warning Changed in 0.5.0
In 0.4.0 and the releases before it an event was a structure of optional members, of which the
service set one, and a loop over a stream was a chain of `if event.payload_chunk is .Some(chunk)`.
An event that is sent was built the same way: `AudioStream { audio_event: .Some(event) }`, where
0.5.0 has `AudioStream.AudioEvent(event)`. See
[Upgrading from 0.4.0](/project/limits#unions-upgrading).
:::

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
wants a checksum is given one in a header of the input. A body that is at hand whole is given
[a checksum](/guide/s3#checksums).

Since 0.6.0 an upload to an operation that takes a checksum ends with one, in a
trailer behind the body (`aws-chunked`), when its payload is not signed and the call goes over
HTTPS. That is Amazon S3 with its length given. With a `sha256` in the options, and over plain
HTTP, no checksum is sent, and an upload that names an algorithm or whose operation requires a
checksum is refused as `InvalidRequest`. Two tasks may not write to such an upload at once: the
second fails as `ConcurrentWrite`. [A checksum behind a streamed upload](/guide/s3#trailer-checksums)
has what is sent.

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
| [`aws.Call.Logged`](/guide/retries-logging#logging) | Passes it on, and logs its beginning: `aws call begun`, or `aws call failed` |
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

## A call that goes both ways {#duplex}

Some operations take a stream of events and answer with one, at the same time: audio goes up while
its transcript comes down. HTTP/1.1 cannot carry that, a response there follows its request. Such an
operation goes over [HTTP/2](#http2), and its function returns an
`aws.Duplex<Sent, Output, Event>`: the request goes out at once with what the input structure says,
in its path and its headers, and the events follow.

<<< @/.vitepress/excerpts/duplex.blood

| | |
|---|---|
| `call.send(event)` | Sends one event. It returns when the transport has taken it |
| `call.end()` | Says that there are no more events. The service then finishes its answer. Ending twice does nothing |
| `call.answer()` | The answer of the service, as an [`aws.Events`](#events): the output of the operation, from the head of the response, and the events as they come. It waits for the service to begin its answer, which some do at once and some after the first events. A call answers once |
| `call.sent()` | How many events were sent |
| `call.close()` | Ends the exchange, whatever was sent or read |

The three do not wait for each other: `answer` can be asked for before the first event is sent or
after the last. This test of the runtime goes through a client declared for it, against a transport
the test plays, and sends its three events before it asks for the answer:

<<< @/.vitepress/excerpts/test-duplex-client.blood

The test is in the package `aws` itself, so it writes `Duplex`, `Call` and `Error` where a
program writes `aws.Duplex`, `aws.Call` and `aws.Error`.

**What is sent** is the union of the model for the events of the input, as the generator writes
[every union](/guide/calling-services#unions): an `enum` with one variant for each event, of which the
program writes one. An `Unknown` is no event: `send` fails as `InvalidRequest`, and nothing goes
out.

**Two things have to be closed**: the call, and the `aws.Events` that `answer` returns. Both are
linear, and a `defer` right after each covers every way out. Closing either ends the exchange, for
the other as well, so close them when both are done. After `end` and the last event of the answer
nothing is lost; before, the transport cannot use the connection again. Sending, ending and
answering all need `aws.Call` next to the client.

**One sender, in one order.** Where the call is signed, each event is
[signed after the one before it](#event-signing), so the events of one call are sent by one sender.
After `end`, a `send` fails as `InvalidRequest`, and so does a second `answer`.

**A slow service slows the sender down**, as it does [an upload](#uploads): `send` returns when the
transport has taken the event, and waits while the connection takes no more. The events of the
answer are read under the same bound as [any stream](#bytes).

**Nothing is sent twice.** A call that goes both ways is sent once and never again:
[`aws.Call.Retry`](/guide/retries-logging) passes it on. A failure is the caller's to start again,
from the first event.

### When the service says no {#duplex-errors}

| What happens | What the program sees |
|---|---|
| The service answers with an error, before any event or instead of reading on | `answer` fails with the `aws.Error` of the service. A `send` that finds the exchange over fails with that error too, when the answer was not taken before |
| The service ends the exchange while events are still being sent, with a success or after its answer was taken | `send` fails as `StreamEnded`, a `Transport` error. `answer` still gives the events of the answer, which is where a service says why it stopped listening |
| A `send` or an `end` fails, for whatever reason | The sending is over: every later `send` and `end` is refused as `InvalidRequest`, since the events are signed one after the other. The answer can still be read |
| The credentials change while the call is open | The next `send` fails as `CredentialsChanged`: the events are checked with the key of the request. The call is begun again |
| The service sends an error in the stream of its answer | `next()` of the answer fails with it, as [for any stream of events](#events) |
| The endpoint, or a proxy on the way, speaks HTTP/1.1 only | A `Transport` error, and the request is not sent: no other version is settled for |
| The `aws.Call` in place takes a body whole | The call fails as `NoUploads`, a `Config` error: see [the layers](#duplex-layers) |

### How the events are signed {#event-signing}

The request is signed with `STREAMING-AWS4-HMAC-SHA256-EVENTS` (`aws.STREAMING_EVENTS`) where a
body's hash would be. Each event then goes out inside a message of its own that carries the time
and a signature, over the event, the time and the signature before it: that of the request for the
first event, then that of each event for the next. The stream ends with the signature of an empty
event, which is what `end` sends.

`aws.sigv4.sign_event` computes this in Blood, and [`aws.Signer`](/reference/api/sigv4) has
`sign_event` for it. The layers of `aws.crt` sign the request with the CRT, as they sign every
request, and the events in Blood with the credentials the CRT resolves. The five signatures of the
test vector of the CRT's own signer (aws-c-auth) come out the same in
<SourceLink path="aws/sigv4_tests.blood" />. A call under a [bearer token](/guide/credentials#bearer),
or one the model leaves unsigned, sends its events as they are.

The signature of an event covers the whole message inside, so the
[members that are headers](#event-headers) are signed with the payload.

The events carry no key id: the service checks them with the key that signed the request. So a
signer is told that key id with every event, and fails as `CredentialsChanged` when the credentials
it has by then are others, instead of sending events that the service would refuse. A call that
outlives its temporary credentials ends there, and is begun again.

### Events with header members {#event-headers}

A model can mark a member of an event as a header of its message (`smithy.api#eventHeader`). The
member is then sent as a header named after it, and not in the payload. One operation of AWS's
models has such members: SageMaker Runtime HTTP/2 `InvokeEndpointWithBidirectionalStream`.

The generated union and its structures look like any other. This is from
`aws.sagemakerruntimehttp2`, without the doc comments and the `@std.Json` attributes:

```text
pub struct RequestPayloadPart {
    pub bytes: Option<aws.Blob> = .None
    pub data_type: Option<str> = .None
    pub completion_state: Option<str> = .None
    pub p: Option<str> = .None
}

pub enum RequestStreamEvent {
    PayloadPart(RequestPayloadPart),
    Unknown(str),
}
```

The difference is in what writes an event into its message. `bytes` is the payload, and the three
other members are headers:

```text
.PayloadPart(e) => {
    let message = aws.eventstream.Message.event("PayloadPart", "application/octet-stream", aws.internal.sent_blob_opt(e.bytes))
    aws.internal.sent_header_opt<str>(mut message, "DataType", e.data_type)
    aws.internal.sent_header_opt<str>(mut message, "CompletionState", e.completion_state)
    aws.internal.sent_header_opt<str>(mut message, "P", e.p)
    message
},
```

An event of the answer is read the same way:

```text
"PayloadPart" => .Some(.PayloadPart(ResponsePayloadPart {
    bytes: .Some(aws.Blob.from_bytes(message.payload)),
    data_type: aws.internal.event_header<str>(message, "DataType")?,
    completion_state: aws.internal.event_header<str>(message, "CompletionState")?,
    p: aws.internal.event_header<str>(message, "P")?,
})),
```

A member that is not set sends no header, and a header that did not come leaves its member unset. A
header can be a boolean, an integer, a string, a blob, a timestamp or an enum. A value of more than
32,767 bytes fails the send, a timestamp has milliseconds, and a header of the wrong type fails
that event as `MalformedEvent`. [Limits](/project/limits#streaming) has the rest.

Nothing of this has run against SageMaker or an emulator. The tests of
<SourceLink path="aws/event_headers_tests.blood" /> send and read a union written as the generator
writes one, over transports that the tests play.

### HTTP/2 {#http2}

A request goes over HTTP/1.1 unless it asks for HTTP/2, and only these ask:

- a call that goes both ways, always;
- an operation that only answers with events, of an awsJson service whose model says that it sends
  its event streams over HTTP/2 and nothing else. One such operation is generated: Amazon Kinesis
  `SubscribeToShard`, which is called and read [as any stream of events](#events).

Over TLS the handshake asks for HTTP/2 and offers nothing else (ALPN `h2`). To an `http://`
endpoint, HTTP/2 is spoken from the first byte. An endpoint that speaks HTTP/1.1 only fails the
call: it is not sent the request in a form it was not asked for.

HTTP/2 is used here for what HTTP/1.1 cannot do, an exchange that is read and written at once, and
not to put many calls on one connection: a connection carries one exchange at a time. See
[connections](#connections).

### What the layers do with such a call {#duplex-layers}

It does not go through `send`. Besides the operations of [an upload](#upload-layers), `aws.Call`
has four more for it: `begin_events`, which signs and begins the request and returns what its
events are signed after, `frame`, which gives the bytes that go out for one event, `end`, which says
that the body is over, and `answer`, which waits for the response without ending the body. `end`
and `answer` are the two halves of `finish`, and `aws.Transport` has them too.

| Layer | With a call that goes both ways |
|---|---|
| [`aws.Call.Live`](/guide/wiring) | Signs the request, hands it to the transport, and frames each event: signed with `aws.Signer.sign_event` where the call is signed, as it is where it is not |
| [`aws.Call.Retry`](/guide/retries-logging) | Passes it on. It is sent once |
| [`aws.Call.Logged`](/guide/retries-logging#logging) | Passes it on, and logs its beginning: `aws call begun`, or `aws call failed` |
| `aws.Call.Bearer` | Puts its token on the request that is begun. The events then go out unsigned |
| A layer of your own that wraps `aws.Call` or `aws.Transport` and ends in `..` | Does not see the call: the `..` passes `begin_events`, `frame`, `write`, `end`, `answer`, `read` and `close` on |
| A layer of your own that does not end in `..` | The call fails as `NoUploads`, before anything is sent |

The last row is where this differs from an upload. An upload through a layer that takes a body
whole keeps its pieces and sends them at the end. A call that goes both ways has no such form: its
answer comes while it is being sent. So a layer has to pass these operations on, which ending in
`..` does, and a signer of your own has to give `sign_event`: without it a signed call fails as
`NoEventSigning` at its first event. A transport of your own has to answer yes to `uploads` and to
`streams`, give `begin`, `write`, `end`, `answer`, `read` and `close`, and carry a request whose
`http2` is set over HTTP/2.

### Testing code that makes such a call {#duplex-testing}

A fake of the client answers with `aws.Duplex.of_events`: the output, and the events the program
is to read. Such a call is on no wire. It takes the events it is sent and drops them, counting them
in `sent()`, and its `answer` gives the output and the events from memory.

<<< @/.vitepress/excerpts/test-duplex-fake.blood

The code under test still says `needs { aws.Call }`, and the test provides one that is never asked:
`aws.Call.Offline` here. A fake `aws.Call` that gives `send` alone cannot stand in for the service
in such a call, since it takes a body whole: fake the client, or play a transport as
<SourceLink path="aws/duplex_tests.blood" /> does.

### What has run, and what has not {#duplex-tested}

- **Against no AWS service, and no emulator.** No call that goes both ways, and no request over
  HTTP/2, has met a real service or AWS Emulator. No example program makes one.
- **Against peers the tests play, without TLS.** The transport's HTTP/2 is checked against a peer
  on the loopback address that speaks HTTP/2 from its first byte, by the
  [shim's own checks](/reference/shim#http2) and by the tests of `aws.crt`: an exchange read while
  it is written, by one task and by two, and an `aws.Duplex` whose signed events come back as the
  events of its answer. Over TLS, HTTP/2 is asked for in the handshake, and no test has made that
  handshake.
- **The signatures of events** are checked against the vector of aws-c-auth, and no service has
  verified one.
- **The generated operations** are covered by the generator's tests of a model written for them
  and by a derived client against a scripted transport. Of the generated clients, Bedrock Runtime
  is the one that is checked in: a test writes an event of its
  `invoke_model_with_bidirectional_stream` into a message, and sees the call refused by an
  `aws.Call` that takes a body whole. No test carries that call through.
- **Sending from one task while another reads the answer** is tested on the transport, with the
  numbers of the exchange. With an `aws.Duplex`, the tests send and read from one task, in turn.

The operations, by service:

<CoverageNumbers show="duplex" />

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

Calls over [HTTP/2](#http2) have pools of their own again. A connection of theirs carries one
exchange at a time, as one of HTTP/1.1 does: nothing is multiplexed. So a
[call that goes both ways](#duplex) holds a connection for as long as it is open, and that many of
them can be open to one endpoint at once.

## Testing code that reads a stream {#testing}

Nothing about a fake changes. A fake `aws.Call` answers whole, and the client reads that answer from
memory; a fake of the client answers with `aws.Streamed.of` or `aws.Events.of_events`.
[Testing your code](/guide/testing#streams) shows each.

Nor does it for code that writes a body piece by piece: a fake that gives `send` alone is sent the
body whole, in one request. See [Testing your code](/guide/testing#uploads).

A call that goes both ways is the exception: a fake of the client answers it with
`aws.Duplex.of_events`, and a fake `aws.Call` that gives `send` alone cannot carry it. See
[above](#duplex-testing).

## What is not there {#not-there}

- **A call that has met a service.** Calls that go both ways, and HTTP/2, have run against
  [scripted peers only](#duplex-tested).
- **An error with a member in the headers of its message.** An error that ends a stream is not read
  from headers. No model has such an error. [Events with header members](#event-headers) says what
  is read and written.
- **Events in a request that gets a plain answer**, or in a request of a protocol other than
  restJson1. No operation of AWS's models at the pinned commit has either.
- **Many calls on one HTTP/2 connection.** A connection carries [one exchange at a time](#http2).
- **A checksum behind every body that is written piece by piece.** Since 0.6.0 the client sends
  [a trailer](/guide/s3#trailer-checksums) (`aws-chunked`) where the payload is not signed and the
  call goes over HTTPS. What is left is a trailer behind a signed payload, and behind a body
  without a length where the service is not Amazon S3. There the client computes none: no
  `x-amz-checksum-*` and no `Content-MD5` of its own making. One that the caller knows goes in a
  header of the input.
- **A body that is no payload.** Only an operation of a REST service whose input holds a stream of
  bytes has an `_upload` variant. A document that the client encodes is whole in memory.
- **An operation without input** has no `_stream` variant.
- **Putting a broken stream back together.** A download that breaks is started again by the caller,
  from where it stopped if the service takes a range. An upload that breaks is started again from
  its first byte, or [in parts](/guide/s3#multipart-upload), where only the part is.

[Roadmap](/project/roadmap) has what is planned next.
