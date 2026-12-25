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

### `@aws.api(...)` on the service {#api}

<!--@include: @/.vitepress/excerpts/keys-api.md-->

<<< @/.vitepress/excerpts/api.blood

### `@aws.op(...)` on an operation {#op}

<!--@include: @/.vitepress/excerpts/keys-op.md-->

### What it refuses

The deriver checks the declaration and fails the build with a message when it cannot write a correct
client. Among its messages:

- `@derive(aws.Client)` can only be applied to a `service`, and needs `@aws.api(...)` on it;
- `@aws.api` is missing a key, or has one that is unknown;
- the protocol is not supported;
- an operation needs `@aws.op(name: "...")`, and takes one input structure or nothing;
- an operation of a REST service needs a `method` and a `uri`;
- a key has no meaning for the service's protocol: `token` on a REST operation, `method` or `checksum`
  on one that is always a `POST /`;
- an operation whose answer is read as it arrives takes no input, returns an `aws.Streamed` outside
  the two REST protocols, or returns an `aws.Events` in a query protocol.

## `aws.RestInput` and `aws.RestOutput` {#rest}

<<< @/.vitepress/excerpts/rest-derivers.blood

Both read one attribute, `@aws.Http(...)`, on each member and, for a few keys, on the structure:

<!--@include: @/.vitepress/excerpts/keys-http.md-->

A generated input, and the service operation that uses it:

<<< @/.vitepress/excerpts/generated-rest.blood

## `aws.Xml` {#xml}

<<< @/.vitepress/excerpts/xml-deriver.blood

<!--@include: @/.vitepress/excerpts/keys-xml.md-->

<<< @/.vitepress/excerpts/generated-xml.blood

A union is a structure whose members are all optional, with the same attributes:

<<< @/.vitepress/excerpts/generated-union.blood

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
[Generated packages](/reference/generated-packages#written-out).
[Research](/research#what-blood-made-easy-and-what-it-made-hard) has the longer account.
