---
title: The C shim
description: The one C file between Blood and the AWS Common Runtime - its functions, its conventions, its limits, and how it is checked.
---

# The C shim

The only C in the project that is not AWS's is one file, <SourceLink path="aws/crt/shim.c" />:
{{ $n($facts.lines.shim) }} lines, {{ $facts.native_functions }} functions for Blood to call. It is a
small facade over the AWS Common Runtime (CRT) for the Blood package `aws.crt`.

## Why a shim

The CRT is asynchronous and driven by callbacks: aws-c-http runs requests on event-loop threads, and
aws-c-auth resolves credentials and signs on them too. Blood's FFI is at its best with plain calls that
take slices and return integers or opaque handles.

So no CRT type, no callback and no pointer arithmetic crosses into Blood, and every result is one the
caller copies out. Signing and resolving credentials are one call each: it starts the CRT operation and
waits for its callback on a condition variable, with a deadline. A request is several calls, because
[the wait for its response belongs to Blood](#waiting).

## The functions

Blood binds the shim's symbols in one `extern service`, <SourceLink path="aws/crt/crt.blood" />:

<<< @/.vitepress/excerpts/crt-native.blood

| Function | What it does |
|---|---|
| `runtime_new`, `runtime_free` | Start and stop one CRT: event loops, DNS cache, TLS context, connection pools, the default credential chain. A runtime is [a number](#handles) |
| `http_start` | Start one request and return at once, with a call and a descriptor that becomes readable when the exchange is over, or when the head of a [stream](#streams) is there. Two bits say how: that a response of success is wanted as a stream, and that the exchange is one of [HTTP/2](#http2) or fails |
| `http_left_ns` | How long the call still has, in nanoseconds |
| `http_wait` | Wait inside C until the exchange is over or the head of a stream is there, its time is up, or the slice of time it was given has passed: for a caller that has no descriptor |
| `http_take` | The outcome of a call: the whole response, or the reason there is none. Asked of a call that is still going, it ends it |
| `http_drop` | The end of a call, whatever became of it: closes the descriptor and ends an exchange that is still going |
| `http_open` | For a call that asked for its response as it arrives: the status and the headers, and a number for the body that is still coming. It says so where there is no such response, and `http_take` then has it whole |
| `stream_enter`, `stream_leave` | Begin and end one read from an open response, by its number. The first gives the descriptor to wait on |
| `stream_read` | The next bytes of the body, the end of it, that nothing has come since the last piece, or the failure that ended the exchange. It never waits |
| `stream_wait` | Wait inside C until there is something to read, or the slice of time it was given has passed: for a reader that has no descriptor |
| `stream_held` | How many bytes of the body wait to be taken, so that the reader makes room for them |
| `stream_close` | Close an open response. Before the end of its body that closes its connection. It closes an exchange that `exchange_begin` began as well, by the same number |
| `exchange_begin` | Start one request whose [body is written afterwards](#uploads), and return at once with a number for the exchange. The headers say how the body travels: with a `Content-Length`, exactly that many bytes; without one, in chunks |
| `exchange_write` | Hand over the next piece of the body, or say that the body is over. It answers that the piece was taken, that it is not taken now, that the exchange is over before its body, or why the piece is refused. It never waits |
| `exchange_write_fd` | The descriptor a writer waits on, which is not the reader's: an exchange that [goes both ways](#http2) has both at once |
| `exchange_ready` | Whether a piece would be taken now, or whether the exchange has an answer: what a writer asks when the descriptor has spoken |
| `exchange_wait` | Wait inside C until a piece would be taken or the exchange has an answer, or the slice of time it was given has passed: for a writer that has no descriptor |
| `exchange_left_ns` | How long the exchange still waits, in nanoseconds: for a connection, since the last piece went out, or for the answer |
| `exchange_answer` | The answer of an exchange: the whole response, or the head of one that is read as it arrives, under the number the exchange had. Asked before there is an answer, it ends the exchange. Over HTTP/2 the answer can be there, and be taken, while the body is still being written |
| `clock_ns` | The clock the shim's deadlines are read from, with which the binding bounds each wait for more of a body |
| `sign` | Sign one request with Signature Version 4, with the default chain's credentials or with the ones it is given. In v0.5.0 it is bound to `blood_aws_sign_as`. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch it is bound to `blood_aws_sign_how`, which takes one argument more, how to sign: Signature Version 4 for one region, Signature Version 4A for the regions it is given in place of one, or Signature Version 4 with the credentials of an S3 Express session, which it has to be given and whose token it writes in `X-Amz-S3session-Token`. Any other number is refused. It also takes `STREAMING-UNSIGNED-PAYLOAD-TRAILER` for a body that ends with a checksum of itself. Both take what the signature says of the body where the body is not at hand: its SHA-256 in 64 lowercase hex digits, or `UNSIGNED-PAYLOAD`, or `STREAMING-AWS4-HMAC-SHA256-EVENTS` for a body that is a stream of events. With none of them, it hashes the body it is given. It signs requests only: [the events of such a body](#events) are signed in Blood |
| `sigv4a_verify` | <Badge type="warning" text="coming in 0.6.0" /> Whether a Signature Version 4A signature is one of a string to sign, under a public key. The tests of the package check what `sign` made with it. No call path uses it |
| `sso_token_get` | <Badge type="warning" text="coming in 0.6.0" /> The bearer token of the IAM Identity Center session the selected profile names, renewed first when it has expired or is about to, and the second it expires at. It is what `aws.crt.Live` answers as an [`aws.TokenProvider`](/guide/credentials#token-provider) |
| `sso_look_in` | <Badge type="warning" text="coming in 0.6.0" /> For the tests: another configuration file, profile, cache directory and SSO OIDC address than the environment's. The address is taken only when it is one of this machine, since a client secret and a refresh token are sent there |
| `credentials_get` | Resolve credentials from the default chain. Since 0.5.0 it also gives the account the chain names for them, from `aws_credentials_get_account_id`, which is empty when the chain names none: `blood_aws_credentials_get` takes a buffer, its size and a length for it, before those of the error. An account that does not fit the buffer reads as empty: a cut one would name another account |
| `credentials_identity` | Whose the credentials of the default chain are: the access key id and the account, and nothing else. Neither is a secret, and the secret key and the session token are not copied out. It is what `aws.Signer.account_id()` and `aws.Signer.key_id()` of `aws.crt.Live` ask, bound to `blood_aws_credentials_identity`. New in 0.5.0 |
| `result_status`, `result_headers_len`, `result_body_len`, `result_copy_headers`, `result_copy_body`, `result_free` | Read a result out, and release it |
| `error_text` | The text of an error code |

Four more functions are there for the shim's own checks, and Blood does not bind them:
`blood_aws_runtime_pool_count`, `blood_aws_requests_held`, `blood_aws_streams_open`, and
`blood_aws_sign`, which is `blood_aws_sign_as` for a body that is at hand. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch
there are six: `blood_aws_sign_as` is one of them, kept as `blood_aws_sign_how` for Signature
Version 4, and `blood_aws_sso_asked_again` counts how often a runtime asked the chain of its
profile once more after the token of its session changed.

The count at the top of this page, and the trait above, are read from the `main` branch. v0.5.0
has 32 functions for Blood to call.

The package's manifest says which symbols may be bound, which C file is compiled, what is linked, and
where the libraries are looked for:

<<< @/.vitepress/excerpts/crt-package.blood

## How a request waits {#waiting}

A C call keeps the place its task has in Blood's pool until it returns, and a wait that Blood's
scheduler knows about does not: see [what blocks](/guide/pagination-concurrency#what-blocks-and-for-how-long).
So the binding does not wait for a response inside C:

1. `http_start` copies the request, takes a connection from the pool and returns. The exchange goes on
   on the CRT's event loop threads.
2. The task waits with `std.sys.Poll` on the descriptor of the call, for as long as `http_left_ns` says.
   The shim writes to that descriptor when the response is whole or the exchange has failed, and
   only after the connection has gone back to the pool, or has left it for good where it is
   [not used again](#answered-early): a task that asks again at once finds it there, or room for another.
   For a call that becomes a [stream](#streams) it writes when the head is there, with the connection
   still held, and again whenever more of the body has come.
3. `http_take` hands over the response. If the exchange is still going, it closes the connection and
   reports a `Timeout` when the time of the call is up, and `Cancelled` when it is not: the task was
   cancelled, or a `with_timeout` around the call ran out.
4. `http_drop` closes the descriptor and gives the call up. It runs however the task ends, a failure
   and a cancellation included.

The descriptor is an `eventfd` on Linux and a pipe on macOS. On Windows there is none that Blood's
poller could wait on, so the task waits in `http_wait`, inside C, as it does on any system when the
process has no descriptor left to give. That wait keeps the task's place in the pool, and Blood can
still end it: `http_wait` returns after {{ $n($facts.binding.wait_slice_ms) }} milliseconds, the
binding looks whether the scope of the task was cancelled, and waits again if it was not.

A request that is made in a scope that is cancelled already is not started. Blood's own waits end at
once there, so the exchange would be cut as soon as it had begun, at the price of its connection.

A call that is ended while its exchange is under way costs the connection, which is closed and not put
back in the pool. One that was still waiting for a connection costs none. Nothing waits for the CRT to
notice: the call is reference counted, and what the CRT still writes goes into memory that stays until
its last callback has run.

## A response as it arrives {#streams}

A call that is started as *streamed* may have its response handed over in pieces. Whether it does is
decided when the head of the response is there:

- **A status of success, 200 to 299**: the call becomes a stream. Its descriptor becomes readable,
  `http_open` hands over the status and the headers, and gives the body a number.
- **Any other status, and every failure before the head**: the call ends as one that was not
  streamed. The response is gathered whole, an error document included, and `http_take` hands it
  over.

The CRT says that the headers of a response are over as it reads the first byte behind them, not as
it reads the empty line that ends them. So a stream begins with the first byte of its body, or as a
response without a body ends, and a response that stops right after its head is, to the caller, one
that has not come.

A read is three calls, and none of them waits:

1. `stream_enter` looks the number up and gives what the next two take, and the descriptor of the
   call. Both stay valid until `stream_leave`, whoever closes the response meanwhile.
2. `stream_read` copies out what is there: bytes, or the end of the body. Where nothing has come
   since the last piece it says so, and the descriptor is quiet from that moment until something
   does. The task waits on it with `std.sys.Poll`, or in `stream_wait` where there is no descriptor,
   and asks again.
3. `stream_leave` ends the read.

How long a reader waits between two pieces is the binding's to decide. It waits
`request_timeout_ms` by the shim's own clock, and then fails the read as `Timeout`. The response
stays open, and the next read waits again.

**A slow reader holds the peer up.** The shim holds {{ $size($facts.shim.stream_window_bytes) }} of a
body at most for its reader. The CRT reads from the connection only as far as that window is open,
which each `stream_read` opens again by what it took. What the peer sends beyond that, and beyond
what the CRT and the system hold for the connection, waits at the peer.

That bounds the body, and not the lines that frame it: [the limits](#limits) say what holds for a
line that a peer never ends.

**The end of a body is what HTTP makes of it.** A body with a length or in chunks that stops short
fails the read, after everything that came. One with neither ends where its connection does, and
the CRT takes any end of the connection for it, a reset as well as a close: such a body can have
been cut off without the reader being told. The services of AWS frame their responses.

**Streamed calls have pools of their own.** The CRT decides for a whole connection, when it opens
it, whether what it reads waits for its taker. So for one endpoint a runtime keeps two pools: one
for the calls that are answered whole, and one for those that may be answered as a stream, each up
to `max_connections`. A streamed call whose response is handed over whole after all, as an error is,
opens the window itself as the body comes.

**An open response is a number**, as [a runtime is](#handles), and for the same reason: every
function looks it up, and one that names no open response of that runtime is refused, which the
binding turns into `ResponseClosed`. A response belongs to its runtime, and a runtime that is closed
ends the responses that are still open on it.

A response that is read to its end gave its connection back to the pool when its last byte came.
One that is closed before that closes its connection, because the rest of the body is still on its
way down it.

## A request body, piece by piece {#uploads}

`http_start` copies the whole body of a request. An exchange that `exchange_begin` starts has none
yet: the request goes out with its headers when a connection is there, and the body is what
`exchange_write` hands over afterwards. This is what `aws.Transport.begin`, `write` and `finish`
are made of, and so an [`aws.Upload`](/guide/streams#uploads).

**An exchange is a number from its first moment**, out of the same row as the open responses, and
for the same reasons. The number names the exchange through the writing of its body, the wait for
its answer and, where the answer is read as it arrives, the reading of it, until `stream_close`.
`stream_enter` and `stream_leave` begin and end each write as they do each read, and give the
descriptor to wait on.

**The headers say how the body is framed.** With a `Content-Length` the body is that many bytes,
written as they are. Without one the CRT sends chunks, with `Transfer-Encoding: chunked`. A request
that says both is refused, and so are two lengths that differ.

A write is a call that never waits, and what it answers decides the next step:

1. **Taken.** The piece is copied, handed to the CRT and on its way. The exchange's time starts
   anew.
2. **Not now.** There is no connection yet, or the piece before is not on the wire. The descriptor
   is quiet from that moment until that changes. The task waits on it with `std.sys.Poll`, asks
   `exchange_ready` when it has spoken, and writes again; where there is no descriptor it waits in
   `exchange_wait`, inside C, a slice at a time.
3. **Answered.** The exchange is over before its body: the peer answered early, or the exchange
   failed. `exchange_answer` says which, and nothing more is written.
4. **Refused.** A piece after the end, more bytes than the `Content-Length` said, an end before
   that many, or a piece larger than {{ $size($facts.shim.stream_window_bytes) }}: the caller's
   mistake, `InvalidRequest`.

The end of a body is said the same way, with a write that carries no piece. A body with a length is
over with the piece that fills it, and the shim says so with that piece, so the peer can answer
without waiting for a word more. A body in chunks ends in a chunk of its own.

<Badge type="warning" text="coming in 0.6.0" /> On the `main` branch a body whose `Content-Length` is 0 is made as a request without a
body: it is whole as its head goes out, and the CRT is not asked to wait for pieces of it. In
v0.5.0 a peer that answers such a request at once, as one on the same machine can, is taken for
one that [answered before the body was through](#uploads): the connection is closed, and the
next call opens another.

**One piece is in flight at a time.** The shim holds one piece, of
{{ $size($facts.shim.stream_window_bytes) }} at most, and takes the next when that one is on the
wire. A peer that reads slowly therefore slows the writer down instead of filling memory. The
binding cuts what it is given into pieces of that size. A piece is wiped before it is freed, like
every body the shim holds.

**The time starts again with each piece.** `timeout_ms` bounds each wait of the exchange, not the
exchange: the wait for a connection, the wait for a piece to be written, and the wait for the
answer once the body is whole. The deadline moves when a piece is handed over and when it has gone
out, so what the caller takes to bring the next piece does not count. A writer whose piece is not
taken for that long gets a `Timeout` from the binding, which closes the exchange unfinished: a
body in chunks that was ended there would pass for whole.

**A peer that answers before the body is through ends the exchange.** A service that refuses an
upload says so at once and does not read on. The CRT ends an exchange when both halves are over, so
the shim does not wait for it: when a response that says its length is whole while the body is
still being written, the shim closes the connection, the exchange ends with the answer it has, and
the rest of the body is never asked for. The next write answers *answered*. A response in chunks, or
one that ends with its connection, shows as whole only when the CRT says so: the writer goes on
until the peer has taken the body or closed, and gets the same answer then.

**The answer comes as the answer of any call.** `exchange_answer` hands over a whole response, and
the exchange is over; or, for an exchange that was begun as *streamed* and answered with a status of
success, the head of [a response that is read as it arrives](#streams), whose body is read under
the number of the exchange. Asked before there is an answer, it ends the exchange, as a `Timeout`
when its time is up and as `Cancelled` when it is not, as `http_take` does. Its message says what
the exchange was waiting for: a connection, the writing of the body, or the response.

A number that names no exchange of that runtime, because it was closed or never began, is refused,
which the binding turns into `UploadClosed`. A runtime that is closed ends the exchanges that are
still open on it. Closing is safe twice.

**Signing comes first.** The request is signed before `exchange_begin`, with no body to hash. `sign`
is told what the signature says of the body instead: the SHA-256 the caller gave, or
`UNSIGNED-PAYLOAD`, which is then also sent as `X-Amz-Content-Sha256`, whichever service it is for.
Anything else is refused. The shim adds no framing of its own to the body: no `aws-chunked`, and no
trailer. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch `sign` also takes `STREAMING-UNSIGNED-PAYLOAD-TRAILER`. The
chunks and the trailer of [such a body](/guide/s3#trailer-checksums) are written in Blood, by
`aws.Call.Live`, and the shim sends them as the bytes they are.

## HTTP/2, and an exchange that goes both ways {#http2}

Every exchange is one of HTTP/1.1 unless `http_start` or `exchange_begin` is told otherwise, with
the bit `BA_HOW_HTTP2`. This is what `aws.HttpRequest.http2` sets, and what a
[call that goes both ways](/guide/streams#duplex) is made of.

**HTTP/2 or nothing.** Over TLS the handshake offers `h2` and nothing else (ALPN). Without TLS
there is no handshake to ask in, and the connection speaks HTTP/2 from its first byte, which is
called prior knowledge. What the peer agreed to is read off the connection before the request is
made: a peer, or a proxy on the way, that did not agree to HTTP/2 is not sent the request, and the
exchange fails, with a message that says the operation needs HTTP/2.

**A pool of their own, and one exchange on a connection.** The connections that speak HTTP/2 are
pooled apart from the others, for the same endpoint. A connection of that pool carries one exchange
at a time, as one of HTTP/1.1 does, and is used again when its exchange is over: six exchanges in a
row take one connection in the shim's check. Nothing is multiplexed. What HTTP/2 is wanted for here
is an exchange that is read and written at once, not many on one connection.

**The answer before the end of the body.** Over HTTP/1.1 a response that is whole before its
request [ends the exchange](#uploads). Over HTTP/2 a peer may answer and go on reading: the head
of a response of success to a *streamed* exchange is handed over by `exchange_answer` while the body
is still open, its body is read with `stream_read`, and `exchange_write` goes on until the caller
says that the body is over. This is what `aws.Transport.answer` and `end` are, the two halves of
`finish`.

**A reader and a writer, each with a descriptor.** Such an exchange is waited on from two sides at
once, and each side quiets the descriptor it waits on when it finds no news. On one descriptor, the
one would take the other's news away. So an exchange that is written piece by piece has a second
one, `exchange_write_fd`, for whoever writes: it speaks when a piece can be handed over, when the
exchange has something to say first, and when the exchange ends or is closed.

<a id="events"></a>**The events of a body are not the shim's.** A call that sends a stream of events writes each as a
piece of the body. The shim does not know that they are events. It signs the request,
with `STREAMING-AWS4-HMAC-SHA256-EVENTS` where the hash of a body would be, which it also sends as
`X-Amz-Content-Sha256`. The signature of each event is computed in Blood, by `aws.sigv4.sign_event`,
with the credentials the CRT resolves, and checked against the test vector of the CRT's own signer.
The CRT's signer for events is not called.

**What has run.** The shim's checks and the tests of `aws.crt` play an HTTP/2 peer on the loopback
address, without TLS: see [how it is checked](#checked). The handshake that asks for `h2` has been
made by no check and no test, and no AWS endpoint or emulator has been spoken to over HTTP/2.

## Conventions

- A pointer and a length are a byte slice. Slices are never NUL-terminated and may be empty.
- A list of headers crosses as one blob of `name\nvalue\n` pairs. A name or a value that holds a line
  feed, a carriage return or a NUL byte is refused on both sides of the boundary: by the binding before
  anything crosses, as a `Config` error with the code `InvalidHeader`, and again by the shim.
- A call that fails returns a null handle or a negative code, writes a code where the caller asked for
  one, and writes a message into a buffer the caller gave it.
- A context that is shared with a CRT callback is reference counted, so a caller that gives up at its
  deadline never frees memory that a late callback still writes to.
- A runtime crosses as a number, and a call and a result as addresses: see [below](#handles).

### A runtime is a number {#handles}

`runtime_new` gives out a number, and the shim keeps the list of the runtimes that are open. Every
function that takes a runtime looks its number up first. One that is not in the list, because the
runtime was closed or the number never named one, is refused with a code of its own, which the
binding turns into `RuntimeClosed`. No number is given out twice.

An address would not do here. A task is a value in Blood, and one that is handed out of the `provide`
block of its layer still runs when the block ends and the layer closes its runtime. With an address,
what that task called next read memory that had been freed. With a number it gets an error.

`runtime_free` waits for the calls that are inside the shim with that runtime at that moment, on other
threads: a signature, a lookup of credentials, the start of a request. Each has a deadline of its own.
An exchange that was started does not need the runtime any more, and goes on to its own end. A
response that is still open is ended.

A call and a result are addresses. The binding takes each and releases it in one function, so neither
outlives the code that knows it.

## Errors

The shim has {{ $word($facts.shim.error_codes) }} codes. The binding turns each failure into an [`aws.Error`](/guide/errors) with a
kind, a code of its own and the CRT's message. The table lists every code made on this side of the
boundary, the runtime's included; the binding's are the rows made in `aws/crt/crt.blood`:

<!--@include: @/.vitepress/excerpts/error-codes.md-->

`Timeout` and `ConnectionError` are retryable, and nothing else is. A request the caller got wrong
(`InvalidRequest`, `InvalidHeader`), a response past a limit (`ResponseTooLarge`), a call on a
runtime that is closed (`RuntimeClosed`), a read from a response that is (`ResponseClosed`) and a
write to a request that is (`UploadClosed`) would fail the same way again, and nobody waits for a call that was `Cancelled`. Credentials that are not resolved in time fail as `NoCredentials`, not as
`Timeout`.

## What a request must look like {#requests}

The shim checks a request before the CRT sees it:

- The URL starts with `http://` or `https://`, in either case of the letters, and names a host of at
  most 255 bytes.
- It holds no user information (`user:password@host`) and no fragment (`#...`). Neither is ever sent,
  and a password in a URL ends up in logs. The message of the refusal does not repeat the URL.
- A port is a number from 1 to 65535.
- A query that follows the host directly, as in `https://host?x=1`, is sent and signed as
  `https://host/?x=1`.
- The method is not empty, and neither the method nor the URL holds a line break.
- A `Content-Length` that the caller writes is the length of the body. A caller need not write one:
  the shim does. For a request whose [body is written afterwards](#uploads) the header is the
  caller's alone: it says how many bytes will be written, and without it the body goes out in
  chunks.
- On its way through a proxy for `http` endpoints, the first colon of the path or query is not
  followed by a slash: see [Limits](/project/limits#proxies).

A request that breaks a rule fails with a `Config` error, code `InvalidRequest`. So does a request the
CRT will not write: one with a space in a header name or in the path, or one for a proxy to a host
that is an address of IP version 6. Such a request costs no connection: one that was taken from the
pool for it goes back.

The signer written in Blood refuses user information and a fragment too, with a `Signing` error of
the same code, and signs a query that follows the host directly the same way. The other rules are
the shim's alone: that signer signs any other URL it can read, and it is the transport that then
refuses the request.

An `endpoint_url` of [`aws.Config`](/guide/configuration#aws-config) is a URL like any other here: one
with user information or a fragment fails the first call.

## Limits built into it {#limits}

| Limit | Value |
|---|---|
| A response body that is handed over whole | at most {{ $size($facts.shim.max_body_bytes) }}; a larger one fails as `ResponseTooLarge` instead of being buffered. One that is [read as it arrives](#streams) has no limit |
| What is held of a body that is read as it arrives | at most {{ $size($facts.shim.stream_window_bytes) }}; the peer is not read from beyond that until the reader has taken some |
| What is held of a request body that is [written piece by piece](#uploads) | one piece, of at most {{ $size($facts.shim.stream_window_bytes) }}; the next is taken when that one is on the wire |
| A line behind the head of a response that is read as it arrives | no limit: the size of a chunk or a trailer that a server never ends is held as it grows, until the response is closed. The timeout of a read does not close it |
| The headers of a response | at most {{ $size($facts.shim.max_headers_bytes) }} all together; more fails as `ResponseTooLarge`. Whole lines are counted: one that a server never ends is bounded by the timeout of the request alone |
| The connection pools of a runtime | at most {{ $n($facts.shim.max_pools) }}: for each scheme, host and port, one for the calls that are answered whole and one for those that may be answered [as a stream](#streams), and the same two again for the calls over [HTTP/2](#http2); past that, the pool that was asked for longest ago is given up, and its idle connections close |
| One wait for a connection | a pool ends it after {{ $n($facts.shim.acquire_wait_seconds) }} seconds. A caller that is still there asks again, at the back of the queue; see [below](#leaving) for one that is not |
| A timeout | at most {{ $n($facts.shim.max_wait_hours) }} hours, whatever it is given |
| Stopping a runtime | waits up to {{ $n($facts.shim.stop_wait_seconds) }} seconds for the CRT's event loops, and as long again for its other threads; then leaves them to finish alone |
| TLS | version 1.2 or later with an endpoint; the connection to an `https://` proxy takes the CRT's defaults, which go down to 1.0 |

The first six are constants at the top of the file, or follow from one. `scripts/check-shim.sh` builds the shim with
much smaller ones, so that its checks go past each of them with kilobytes, a handful of servers and
a second.

### Deadlines

A deadline is taken from a monotonic clock, and the shim looks at that clock again after every wake,
because the CRT's condition variables wait on the wall clock. A wall clock that is set forward ends no
wait early. One that is set back while a call waits can lengthen that wait by as much as it was set
back.

A task that waits for a response on a descriptor waits on the poller's clock, which is not the
shim's. The binding goes by the shim's: when a wait ends with nothing to read, it asks the shim how
much time is left and waits again for that long. Only Blood saying that the scope of the task is
cancelled ends the wait before then.

### A caller that leaves {#leaving}

A call that is ended while it still waits for a connection, because its time is up or its task was
cancelled, gives up its copy of the request at once. Its wait stays behind: the CRT has no way to take
one back. Such a wait ends in one of three ways. The pool hands it a
connection, which goes straight back to the pool, from a task of the connection's own thread. An
attempt to connect fails, which ends one wait. Or the pool ends the wait itself,
{{ $n($facts.shim.acquire_wait_seconds) }} seconds after it began.

The task matters. A pool that gets a connection back gives it to the next wait in the same call, so a
row of callers that left would otherwise be served one inside the other. Some 1,100 of them were
enough to run a CRT thread with a stack of 1 MiB out of it, and some 9,000 with one of 8 MiB.

What a wait keeps is small, and it keeps its pool. A runtime that is stopped while such waits are left,
as after an endpoint that took no connection for a while, waits for them for as long as the table says.

A connection goes back the same way, from a task, when the CRT will not write the request it was
taken for: a row of waiting calls with such requests is the same row.

### A peer that answers twice {#two-responses}

HTTP/1.1 has one response for each request. When a peer sends two, and the second is there before the
CRT has noted that the request was written, the CRT reads the second into the same exchange: the
status of the second, the headers of both, the bodies one after the other. Behind a request with a
large body that is likely, and behind any request it can happen.

The shim hands no such answer over. The call fails as `ConnectionError`, with the message
`the peer answered one request with two responses`, and the connection is closed, because what
comes next on it belongs to nobody.

The CRT does not say where a response begins, so the shim goes by what a second one brings:

- a header after the end of the headers, where the body is not chunked. A chunked body may end in
  trailers, which the CRT hands over like any header. Those of a response that is handed over whole
  are kept among its headers; those of one that is read as it arrives come after its head has been
  handed over, and are read and dropped;
- among such trailers, a `Content-Length` or a `Transfer-Encoding`, which no trailer may be;
- another status than the one the headers came with;
- more body than `Content-Length` announced, or a body after the trailers of a chunked one.

Three second responses are not seen, each with the status of the first:

- after a chunked response, one that brings a body and no header. It reads as more chunks, and the
  caller gets both bodies as one;
- after a chunked response, one that brings headers that say nothing of a body, and no body. Its
  headers read as trailers;
- a status line and nothing else. The caller gets the first response, which is the right one.

### A response that is there before its request is written {#answered-early}

What the CRT reads behind a response can stay with the connection. After a status line that no header
follows, it waits for a body that ends when the connection does, and it would take the answer to the
next request on that connection for that body. aws-c-http
{{ $facts.crt.find((l) => l.name === 'aws-c-http').tag }} as it is released also reads through a null
pointer when such a connection goes down while no request waits on it, which ends the process.

So a connection is used again only if the CRT had noted the request as written before the response
ended. The CRT keeps both times for every exchange, and the shim reads them. In that order the CRT has
read nothing behind the response, and it takes whatever comes while no request waits as the end of the
connection. In the other order the shim closes the connection the moment the exchange is over, on the
connection's own thread. The caller gets its response either way.

How many connections that costs depends on how soon the peer answers. Measured three times with a C
program on Linux x86-64 with four processors, against a server on the same machine, for requests with
a body of 200 bytes whose callers wait on the descriptor, the connections that were opened beyond one
for each caller:

- one caller, 400 requests: 1 to 4 where the server answers at once, none where it takes 0.2 ms;
- 8 callers at once, 1,600 requests: 703 to 752 where it answers at once, none where it takes 0.2 ms,
  up to 6 where it takes 1 ms, none where it takes 5 ms;
- 64 callers at once, 3,840 requests: 2,110 to 2,219 where it answers at once, 1,230 to 1,668 where it
  takes 0.2 ms, 153 to 226 where it takes 1 ms, at most one where it takes 5 ms.

Over a network, where an answer takes several milliseconds or more, that is next to nothing. Against a
server on the same machine that answers at once, with several callers at once, about half of the
requests open a connection of their own.

The shim's closing does not always come first. A peer can send a status line behind its response
while the request is still being written, and end the connection in the very turn of the event loop in
which the CRT notes the request as written. The CRT then takes the connection down before it gets to
the shim's closing, and reads through that null pointer. The check that is missing there is
aws-c-http's: that a request waits before the body it is reading is ended.

So the CRT is built with that check.
<SourceLink path="aws/crt/patches/aws-c-http/shutdown-without-a-stream.patch" /> is one line, and
[`build-crt.sh`](/reference/scripts#build-crt) applies it to the pinned sources of aws-c-http before
it builds them. Measured with a C program on Linux x86-64 with four processors, against a peer on the
same machine that does the above a thousand times in a run: 5 of 60 runs ended in that crash without
the line, and none of 60 with it. <SourceLink path="aws/crt/crt_check.c" /> drives the CRT alone,
without the shim and so with nothing that closes the connection first, through such an exchange: a CRT
that was built without the line ends it in a crash.

[Limits](/project/limits#http) has what else HTTP/1.1 leaves open.

### A peer that leaves behind its response {#left-behind}

The CRT tells the shim that a response is over, and the shim gives the connection back to its pool.
Twice the CRT says so while it is still taking the connection down, and notes it as closed only
afterwards. A pool that got the connection back at that moment would keep it, and hand it to the
next call as it goes down: that call would fail as `ConnectionError` before a byte of it was sent.

- A response with neither a length nor chunks has a body that ends where its connection does. The
  CRT ends it from inside the closing of the connection.
- A connection of a [pool for streamed calls](#streams) reads no faster than its reader takes. A
  peer that closes behind a response whose end still waits to be taken has its closing held back
  until the reader has caught up, and the CRT then says that the response is over as it hands over
  the last of it.

In both cases, and so for every call of a pool for streamed calls, the shim gives the connection
back from a task of its own on the connection's thread, which runs once the CRT is through. The pool
then sees what became of the connection, and keeps the one that is still open.

What no client can see is a peer that closes a connection that sits idle in the pool, at the moment
the next request goes out on it. That request fails as `ConnectionError`, which
[`aws.Call.Retry`](/guide/retries-logging) sends again.

### A failed TLS handshake is reported late {#tls-failure}

When a handshake fails (a certificate the trust store does not know, an expired one, a name that does
not match), s2n holds the connection for a random 10 to 30 seconds before it lets go of it, and the CRT
reports the failure only then. The delay is deliberate: it keeps an attacker from timing where the
handshake stopped.

So a call to such an endpoint fails with `ConnectionError`, and a message that names the TLS error,
only after that long. With a `request_timeout_ms` shorter than the delay it fails with `Timeout`
instead, and the cause is not in the message. A runtime that is stopped inside the delay waits its
{{ $n($facts.shim.stop_wait_seconds) }} seconds and leaves the threads of that connection to finish
alone.

## Starting and stopping

`aws.crt.Live` starts one runtime when its `provide` block begins and frees it when the block ends.

`runtime_free` waits for the CRT's event loops to stop and then, when no other runtime is left in the
process, for the CRT's remaining threads, each for no longer than the table above says. Without that,
a program that exits right after its last call races the CRT's own cleanup at exit. A stop normally
takes milliseconds.

A runtime does not start in three cases, and says which in the message of a `Config` error whose code
is `CrtStartFailed`:

- no `ca_file` is given and the machine has no CA certificates where the CRT looks for them. That holds
  even for a program that only signs, or only talks plain HTTP;
- `proxy_from_env` is on and the variable `AWS_PROXY_NO_VERIFY_PEER` is set at that moment: see
  [Proxies](/guide/configuration#proxies);
- the system's source of random numbers cannot be opened, as in a process that has no descriptor to
  spare. The CRT opens it the first time it needs a random number, which is for the first connection
  pool, and ends the process when it cannot. So the shim opens it while the first runtime starts, where
  a failure is an error.

## What stays in C {#credentials}

When a request is signed with the default chain, the credentials are resolved and used inside C, and
the secret key does not cross into Blood. There is one exception: the events of a
[call that goes both ways](/guide/streams#event-signing) are signed in Blood, so for each of them the
credentials are asked of the chain, and the secret key is in Blood's memory while the event is signed.
The access key id and the session token do, as in any signed
request: inside `Authorization` and as `X-Amz-Security-Token`. All three cross when a program asks for
them, through `aws.CredentialsProvider.credentials()`.

What the shim holds of a call is wiped before it is freed, and each time a buffer moves to grow: the
body of a request, and the headers and the body of a result, which is where a session token or an
answer of Secrets Manager passes. The binding wipes the buffers it copies keys through. That covers
what the two of them own: not what the CRT keeps inside its providers and its connections, and not the
values a program holds.

## Threads

One runtime serves every worker of a program: requests can be sent from several threads at once, which
the shim's own checks do under ThreadSanitizer.

In Blood the layers are how several tasks share one. `aws.crt.Runtime`, the value behind them, is
linear: it is closed exactly once, and it stays with the task that opened it.

A request does not keep its task's place in the pool while it waits: see [How a request waits](#waiting).
Signing and resolving credentials do, for as long as each takes: see [Roadmap](/project/roadmap).

## How it is checked {#checked}

<SourceLink path="aws/crt/shim_check.c" /> is a C program of
{{ $n($facts.lines.shim_check) }} lines that drives the shim directly, without Blood, so that it can run
under sanitizers. `scripts/check-shim.sh` runs it four times: plain, plain again with the end of every
exchange held up on its event loop thread, under AddressSanitizer with UndefinedBehaviorSanitizer, and
under ThreadSanitizer. The sanitizer runs link copies of the CRT built with the same sanitizer, so the
checks reach into the CRT. Each of the four starts with
<SourceLink path="aws/crt/crt_check.c" />, which drives that copy of the CRT alone through what
[its patch](#answered-early) is there for, and fails if the exchange did not get that far.

The held run is there for what depends on which thread is first. The shim hands a connection back to
its pool as an exchange ends, the caller asks for the next one a moment later, and what the CRT still
does to that connection in between shows on a slow machine only. With the end of each exchange held
for 30 ms, it shows every time: that is how a connection that was going down, and was handed out
again, was found.

<Badge type="warning" text="coming in 0.6.0" /> On the `main` branch the same hold comes at a second place: between the moment an
exchange is over and the moment its connection is back in the pool. A caller that first asks for
its outcome in that moment is kept waiting until the connection is back. Let through, it would ask
for its next connection while the pool is without this one, and the pool would open another.

It covers:

- starting and stopping, and what a runtime refuses to start with;
- a runtime that is closed: every function refuses its number, and a number that never named one,
  and closing waits for a lookup of credentials that is under way on another thread;
- the first request of a process that cannot open one more descriptor: an error, not the end of the
  process;
- signing: AWS's published test vectors and signed examples of the Amazon S3 API reference, bad input,
  signing again, the headers a caller writes by hand, and a host that is an address of IP version 6;
- requests to a local server from many threads at once;
- a server that never answers, which is the deadline path, and a connection that cannot be had in time;
- a refused connection;
- a call the caller abandons, and stopping the runtime right after;
- the steps of a request taken apart: many exchanges waited for by one thread on their descriptors, a
  call asked for its outcome early, a response taken twice, a wait inside the shim that is given a
  slice of time, and calls dropped at every moment of an exchange;
- three hundred requests one after the other on one processor, which take one connection;
- <Badge type="warning" text="coming in 0.6.0" /> a caller that comes for its outcome when the exchange is over and its connection is not
  back in the pool yet, for a call and for an upload: one connection too;
- that no descriptor and no open response is left at the end;
- a pool whose only connection is busy: four thousand callers that leave, on CRT threads with a small
  stack, one that waits longer than the pool lets a wait last, and what all of them cost, which is one
  connection, and no request kept for a caller that left;
- callers that leave while no connection can be had: the pool ends their waits itself, and the
  runtime then stops in time and leaves no thread;
- six thousand calls that wait for the only connection with requests the CRT will not write, on CRT
  threads with a small stack;
- a peer that answers a request with a body of megabytes at its head: twice, in ten shapes that are
  refused; with a status line behind its response, or with one response, where the caller gets that
  response and the connection is not used again; and, for a response that comes late, that it is;
- three thousand callers that leave at about the moment such an exchange ends, with a status line
  behind the response: the connection is let go of behind its closing. Taken out, that ends the program
  in a crash, in most of its runs;
- a response in chunks that ends in a trailer, which is one response, however the chunks are announced;
- responses read as they arrive: bodies of many lengths in pieces of many sizes, with a length, in
  chunks and with neither, waited for on the descriptor and inside the shim; megabytes sent to a
  reader that takes nothing, of which a window's worth is held and not a byte more; a response that
  is not a success, which comes whole; one that is closed before its end, never read, closed under
  its reader from another thread, or asked for by another runtime; a connection that ends inside a
  body; a head that does not come in time; many at once from many threads; and two responses to one
  request, of which the reader never gets a byte of the second;
- request bodies written piece by piece: with a length, in pieces of every size on one connection,
  and without one, in chunks; an empty body both ways; an answer that is read as it arrives, under
  the number the exchange had from its start; what a writer may not do, a piece behind the end and
  a write to what is no such exchange among it; a server that answers before the body and closes,
  whose answer is what the exchange ends with; a server that does not read, where the writer is
  told to wait long before the body is through; a server that never answers; nobody listening; an
  exchange closed at every moment, and twice; and a runtime that is closed with exchanges open;
- HTTP/2 without TLS, against a peer the program plays: a request with a body and one without on
  one connection, bodies written in pieces of every size, a response read as a stream and one that
  nobody reads, an exchange written and read at once and one closed with its body open, an upload
  refused with the stream reset, a peer that reads nothing, and HTTP/2 asked of a server that
  speaks HTTP/1.1;
- a body and headers at exactly their limit, and one byte past it;
- URLs: what is sent for each shape, and what is refused;
- a `Content-Length` that is not the body's, and an interim response before the real one;
- more endpoints than a runtime keeps pools for, from several threads;
- proxies named by the environment, for requests and for the credential chain, and what a proxy cannot
  be asked for;
- a machine with no local port left, which is not a mistake in a proxy URL. This one is left out, and
  says so, where the program may not open as many sockets as there are local ports;
- the default credential chain: keys in the environment, none anywhere, a container endpoint, and one
  that never answers a signature, which then keeps nothing of the request;
- that a freed runtime leaves no CRT thread behind.

It does not cover TLS: every server in it speaks plain HTTP. `scripts/integration.sh` and
`scripts/check-real-aws.sh` go through TLS, against AWS Emulator and against AWS, and both verify the
certificate they are shown. No check makes a handshake fail, and none goes through a proxy over TLS.
Both speak HTTP/1.1: HTTP/2 over TLS, where the handshake asks for it, is covered by nothing.

CI runs it on every push. The Blood side has its own tests in the package `aws.crt`: against a local
server, the CRT's signatures compared with those of the signer written in Blood, and HTTP/2 against
a peer the tests play (<SourceLink path="aws/crt/http2_tests.blood" />).

## Two signers

`aws.crt.Live` signs with the CRT. `aws.Signer.SigV4` signs in pure Blood, with the SHA-256 and HMAC of
Blood's standard library. The tests sign the same requests with both and require identical output, so
each checks the other, and both are checked against AWS's published SigV4 test vectors and the signed
examples of the Amazon S3 API reference.

Both treat the headers a caller writes the same way:

- A header that a signature writes (`Authorization`, `X-Amz-Date`, `X-Amz-Security-Token`,
  `X-Amz-Content-Sha256`) is dropped before signing, so a signed request can be signed again, as a
  retry does.
- `Connection` and `Expect` are sent but not signed, because a proxy may rewrite them. So are
  `User-Agent`, `X-Amzn-Trace-Id`, `Upgrade`, `Transfer-Encoding` and the WebSocket headers.
- A `Host` that the caller writes is signed and sent as written. Without one, each signer writes its
  own from the URL: the CRT as the URL spells the host, with the port if the URL names one; the signer
  written in Blood in small letters, and without a port that is the scheme's own. `aws.Call.Live`
  always writes the header, so the two agree on every call of a client.

## What is built underneath

`scripts/build-crt.sh` builds these libraries as static libraries. Each is pinned by its tag and by
the commit that tag named when it was pinned, and a checkout that is another commit is refused:

<table>
  <thead><tr><th>Library</th><th>Tag</th><th>Commit</th></tr></thead>
  <tbody>
    <tr v-for="lib in $facts.crt" :key="lib.name">
      <td><a :href="lib.repository" target="_blank" rel="noreferrer">{{ lib.name }}</a></td>
      <td><code>{{ lib.tag }}</code></td>
      <td><a :href="lib.repository + '/commit/' + lib.commit" target="_blank" rel="noreferrer"><code>{{ lib.commit.slice(0, 12) }}</code></a></td>
    </tr>
  </tbody>
</table>

Nothing in that build is specific to Blood: it is the same chain of dependencies that the CRT bindings
for Python, Java and Swift build before they add their own glue.
