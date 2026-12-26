---
title: Attributes and derivers
description: Every deriver of the runtime and every key of its attributes - aws.Client, aws.RestInput, aws.RestOutput, aws.Xml, aws.Query, aws.Cbor, aws.HttpValue.
---

# Attributes and derivers

A client package holds declarations and no logic. The logic is written by *derivers*, when the package
is compiled: Blood functions that read a declaration and its attributes and return new code. This page
lists each deriver of the runtime, what it writes, and every key of the attributes it reads.

`blood show --expanded` prints what a deriver wrote.

| Deriver | On | Writes |
|---|---|---|
| [`aws.Client`](#client) | a `service` | `fn {T}.api()` and `layer {T}.Live` |
| [`aws.RestInput`](#rest) | the input of a REST operation | how each member is put into the request |
| [`aws.RestOutput`](#rest) | the output of a REST operation | how each member is read from the response |
| [`aws.Xml`](#xml) | a structure in an XML body | its elements, written and read |
| [`aws.Query`](#query) | a structure in an awsQuery or ec2Query form | its pairs |
| [`aws.Cbor`](#cbor) | a structure in an rpcv2Cbor body | its map, written and read |
| [`aws.HttpValue`](#httpvalue) | a structure with one text field | how it travels in a header, a query parameter or a path |
| `std.Json` | a structure in a JSON body | Blood's own deriver, used as it is |

## `aws.Client` {#client}

<<< @/.vitepress/excerpts/client-deriver.blood

The layer it writes is short: each operation is one call into the runtime, with the operation's
description and the types of its input and output. For a service that is too large to derive, the
generator writes that same layer out, which shows what it looks like:
[Generated packages](/reference/generated-packages#written-out).

What an operation returns says how its answer is read. A structure is the answer whole. An
`aws.Streamed<O>` is the output `O` with its payload as it arrives, and an `aws.Events<O, E>` the
output `O` with the events of its stream, each an `E`: see
[Generated packages](/reference/generated-packages#streams). No attribute says so.

Nor does one say that a request body is written piece by piece. An operation of a REST service that
takes two parameters, its input structure and an `aws.UploadOptions`, and returns an
`aws.Upload<O>`, sends the request with what the input says and hands back the upload the body is
written to; `finish` gives the output `O`, or `aws.NoOutput` for an operation that has none. Its
`@aws.op` is that of the operation it is a variant of, `name` included: `put_object_upload` says
`name: "PutObject"`, as `put_object` does. The deriver writes one call for it, to
`aws.internal.call_rest_upload`. [Generated packages](/reference/generated-packages#uploads) shows
such declarations, and [Streams](/guide/streams#uploads) what a caller does with one.

The same goes for a call that is sent events while it answers. An operation of a REST service that
returns an `aws.Duplex<V, O, E>` takes one input structure, which is what the request says before
the events: `V` is the union of the events the program sends, which implements
[`aws.EventInput`](/reference/api/duplex#aws-EventInput), and `O` and `E` are what `aws.Events<O, E>` has. The
deriver writes one call for it, to `aws.internal.call_rest_duplex`, and the call goes over HTTP/2.
This is the client the runtime's tests declare for it:

<<< @/.vitepress/excerpts/test-duplex-client.blood

[Generated packages](/reference/generated-packages#duplex) shows what the generator writes, and
[Streams](/guide/streams#duplex) what a caller does with one.

### `@aws.api(...)` on the service {#api}

<!--@include: @/.vitepress/excerpts/keys-api.md-->

`retryable` and `throttling` are new in 0.5.0, as are `discovery` and `discovered`. All may be left out:
[What a model marks retryable](/guide/retries-logging#model-marks).

<Badge type="warning" text="coming in 0.6.0" /> `discoverable` is on the `main` branch and not in v0.5.0. It lists the operations that
can go to an address the operation `discovery` returns and that the regional endpoint handles
too, with a space between them. The generator writes it for the 46 such operations of Amazon
DynamoDB, and `aws.Call.Discovery` reads it where `aws.Config.endpoint_discovery` is `.Enabled`:
[Where a model allows it](/guide/endpoints#discovery-settings). The generator writes `discovery`
with whichever of the two lists is not empty.

<<< @/.vitepress/excerpts/api.blood

### `@aws.op(...)` on an operation {#op}

<!--@include: @/.vitepress/excerpts/keys-op.md-->

`unsigned_payload: true` is the model's `aws.auth#unsignedPayload`. It matters to an upload alone:
the request of an `_upload` function is then signed with `UNSIGNED-PAYLOAD` in place of the hash of
its body, so the caller need not know that hash before the first byte. The plain operation signs the
hash of the body it has, with the key or without. A service whose signing name is `s3`, `s3express`,
`s3-outposts` or `s3-object-lambda` is treated so for every upload, and needs no key.

`checksum: true` says that the service refuses the request without a checksum of its body. A
request that has none is sent a CRC32 in `x-amz-checksum-crc32`, whatever
`aws.Config.request_checksums` says. 0.4.0 sent `Content-MD5` there. In v0.5.0 it does nothing for
an upload: a checksum takes the whole body. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch an upload is given the
checksum [behind its last byte](/guide/s3#trailer-checksums), and refused where no trailer can
carry one.

`checksum_algorithm`, `checksum_mode` and `checksum_answers` are new in 0.5.0. They are what the
model says in `aws.protocols#httpChecksum`, and each names headers:

- `checksum_algorithm` is the header of the member of the input that names an algorithm,
  `x-amz-sdk-checksum-algorithm` for S3. A request that names one there is sent the checksum of its
  body in `x-amz-checksum-` and the name of the algorithm. One that names none is sent a CRC32,
  named in this header: always where the operation says `checksum: true`, and otherwise by
  `aws.Call.Live`, unless `aws.Config.request_checksums` says `.WhenRequired`. A request that
  names `MD5` is refused. A checksum the
  input states itself is left alone.
- `checksum_mode` is the header of the member that asks the service for a checksum of its answer,
  `x-amz-checksum-mode`. `aws.Call.Live` sets it to `ENABLED` unless the request says it or
  `aws.Config.response_checksums` says `.WhenRequired`.
- `checksum_answers` lists the algorithms an answer can state, with a space between them. The body
  of an answer is checked against the first of them that the answer has a header for and the client
  computes.

In v0.5.0 the generator writes none of the three on an `_upload` function: no checksum is computed
of a body that is not at hand. <Badge type="warning" text="coming in 0.6.0" /> On the `main` branch it writes `checksum` and
`checksum_algorithm` there too, and the checksum travels in a trailer.
[Checksums](/guide/s3#checksums) shows what travels.

<Badge type="warning" text="coming in 0.6.0" /> `presigned_url` and `sends_regions` are on the `main` branch and not in v0.5.0. Ten operations
of the generated clients have the first, and EC2's `CopySnapshot` has both.

`http2: true` is the one key that says how a call travels. It is for an operation of an awsJson
service that answers with events and whose model says that the service sends its event streams over
HTTP/2 and nothing else: the deriver then writes the call of `aws.internal.call_json_events_h2` in
place of `call_json_events`, and the request [asks for HTTP/2](/guide/streams#http2). The first
operation of this service, declared for a test of the runtime, has it, and the second has not:

<<< @/.vitepress/excerpts/test-http2-op.blood

Of the generated clients, Amazon Kinesis `SubscribeToShard` is the one operation that carries it.

### What it refuses

The deriver checks the declaration and fails the build with a message when it cannot write a correct
client. Among its messages:

- `@derive(aws.Client)` can only be applied to a `service`, and needs `@aws.api(...)` on it;
- `@aws.api` is missing a key, or has one that is unknown;
- the protocol is not supported;
- an operation needs `@aws.op(name: "...")`, and takes one input structure or nothing;
- an operation of a REST service needs a `method` and a `uri`;
- a key has no meaning for the service's protocol: `token` on a REST operation, `method`, `checksum`
  or `unsigned_payload` on one that is always a `POST /`.
  `checksum_algorithm`, `checksum_mode` and `checksum_answers` are refused there too: each names a
  header, and such a protocol has none of the operation's;
- an operation that returns an `aws.Upload` does not take exactly its input structure and an
  `aws.UploadOptions`, or is not in a REST service;
- an operation whose answer is read as it arrives takes no input, returns an `aws.Streamed` outside
  the two REST protocols, or returns an `aws.Events` in a query protocol;
- an operation that returns an `aws.Duplex` does not take exactly one input structure, or is not in
  a REST service;
- `http2` is on an operation that is not one of an awsJson service that answers with events.

## `aws.RestInput` and `aws.RestOutput` {#rest}

<<< @/.vitepress/excerpts/rest-derivers.blood

Both read one attribute, `@aws.Http(...)`, on each member and, for a few keys, on the structure:

<!--@include: @/.vitepress/excerpts/keys-http.md-->

`float` is new in 0.5.0. The generator writes it on a member of the JSON
body the members share (`body`), when the member is an `f32` or an `f64`, or a list or a map of them:
`@aws.Http(body: "costScaleFactor", float: true)`. The derivers then write and read the member with
`aws.internal.put_json_float` and `aws.internal.get_json_float`, so that NaN and the infinities
travel as the strings `"NaN"`, `"Infinity"` and `"-Infinity"`. It does nothing on a member that
travels anywhere else, or in an XML body. See [Limits](/project/limits#floats).

A generated input, and the service operation that uses it:

<<< @/.vitepress/excerpts/generated-rest.blood

## `aws.Xml` {#xml}

<<< @/.vitepress/excerpts/xml-deriver.blood

<!--@include: @/.vitepress/excerpts/keys-xml.md-->

<<< @/.vitepress/excerpts/generated-xml.blood

A union is an `enum` and takes no attribute. The derivers
take no enum whose variants carry values, so the generator writes the `impl aws.Xml` of a union out
under it, with the names of the members in it: see
[Generated packages](/reference/generated-packages#unions).

<<< @/.vitepress/excerpts/generated-union.blood

In 0.4.0 and the releases before it a union was a structure whose members are all optional, with the
same attributes as the structure above.

## `aws.Query` {#query}

<<< @/.vitepress/excerpts/query-deriver.blood

<!--@include: @/.vitepress/excerpts/keys-query.md-->

<<< @/.vitepress/excerpts/generated-query.blood

## `aws.Cbor` {#cbor}

<<< @/.vitepress/excerpts/cbor-deriver.blood

<!--@include: @/.vitepress/excerpts/keys-cbor.md-->

<<< @/.vitepress/excerpts/generated-cbor.blood

This deriver runs with a step budget of its own, which a structure of two thousand members stays
within, so the generator never writes a CBOR structure out the way it does a
[wide JSON one](/reference/generated-packages#wide-json).

## `aws.HttpValue` {#httpvalue}

<<< @/.vitepress/excerpts/http-value-deriver.blood

This is what lets a generated enum be a header or a query parameter, here in a REST service. What it
is in a body is written out under its constants: [Generated packages](/reference/generated-packages#enums-blood)
says why.

<<< @/.vitepress/excerpts/generated-rest-enum.blood

## `std.Json` {#json}

JSON bodies use the deriver of Blood's standard library, with two of its keys: `rename`, the member's
name in the model, and `omit_empty: true`, which keeps an unset member out of the document.

<<< @/.vitepress/excerpts/generated-json.blood

The runtime adds the types JSON has no word for: `aws.Blob` travels as base64 text, and the timestamp
types as [the form their name says](/guide/calling-services#timestamps).

## Why derivers, and where they stop

A deriver is pure: it sees the declaration and nothing else. It cannot read a file, so it cannot read a
Smithy model; that is the generator's job. And Blood bounds the work of one derive, which is why
{{ $word($t.written_out_clients) }} services have their client written out, and why a structure too
wide for `@derive(std.Json)` has its JSON written out as well: see
[Generated packages](/reference/generated-packages#written-out). The JSON of a structure with a float among its members is written out too, for another
reason: `std.Json` cannot write a float that is no number.
[Research](/research#what-blood-made-easy-and-what-it-made-hard) has the longer account.
