---
title: Calling services
description: How requests are built and answers read - optional members, enums, unions, maps, timestamps, blobs and recursive structures.
---

# Calling services

An operation is a function of its service. It takes one request structure, or nothing, returns one
response structure, or nothing, and fails with `aws.Error`:

<<< @/../examples/guide.blood#call-request{blood}

The function that calls it needs the service, here `aws.sqs.Sqs`. Nothing else is passed in.

## Names

The generator keeps AWS's names and gives them Blood's spelling.

| In the model | In Blood | |
|---|---|---|
| The service `SQS`, `DynamoDB` | `aws.sqs.Sqs`, `aws.dynamodb.DynamoDb` | The package is the service's id in lower case, the service the id in UpperCamel |
| The operation `SendMessage` | `send_message` | |
| The member `QueueUrl`, `MD5OfMessageBody` | `queue_url`, `md5_of_message_body` | |
| The structure `SendMessageRequest` | `aws.sqs.SendMessageRequest` | As it is |
| The error `QueueDoesNotExist` | `aws.sqs.error.QUEUE_DOES_NOT_EXIST` | A constant: see [Errors](/guide/errors) |

The page of each [checked-in client](/services/) lists its operations with both names, and
[Generating a service](/guide/generating#names) has the rules.

## Required and optional members

A member the model requires is a plain field. Every other member is an `Option` that defaults to
`.None`, so a request names only what it sets, as the request above does. A response is read the same
way: what the service did not send is `.None`.

<<< @/../examples/guide.blood#call-optional{blood}

::: warning A required member that is missing from an answer
It decodes as its zero value: an empty text, `0`, `false`. It is not an error. On the branch of
0.5.0, in no release, a few required members start at the default their model gives and decode as
it: see [Limits](/project/limits#defaults).
:::

## Types

| In the model | In Blood |
|---|---|
| string | `str` |
| boolean | `bool` |
| byte, short, integer, long | `i8`, `i16`, `i32`, `i64` |
| float, double | `f32`, `f64` |
| bigInteger, bigDecimal | `i64`, `f64` |
| timestamp | `aws.Timestamp`, or `aws.DateTime`, `aws.HttpDate`, `aws.EpochSeconds` when the model fixes its format |
| blob | `aws.Blob` |
| document | `std.json.Value` |
| list | `Vec<T>` |
| map | `Map<str, V>` |
| structure | a structure of the same name |
| union | a structure of optional members |
| enum, or a string with the older `enum` trait | a structure with one `value`, and a constant for each value |
| intEnum | `i32` |

### Enums

<<< @/../examples/guide.blood#call-enum{blood}

An enum is not a closed set here. AWS adds values to its enums over time, and a client generated
before that must still read the answer. This is what the generator writes:

<<< @/.vitepress/excerpts/generated-enum.blood

The `impl` under the constants says that the enum travels as its `value`.
[Generated packages](/reference/generated-packages#enums-blood) says why it is written out.

### Unions

A union is a structure in which every member is optional. Set the one you mean, and read the one that
is set:

<<< @/../examples/guide.blood#call-union{blood}

Nothing checks that exactly one member is set.

### Lists and maps

<<< @/../examples/guide.blood#call-map{blood}

### Timestamps

A timestamp holds nanoseconds since the epoch, in a type that says how it is written:

<<< @/../examples/guide.blood#call-timestamp{blood}

| Type | How it travels |
|---|---|
| `aws.Timestamp` | In the default form of where it is: epoch seconds in a JSON body, RFC 3339 in an XML body, in a query parameter and in a path, an HTTP date in a header, epoch seconds under tag 1 in a CBOR body, where the generator uses no other of the four |
| `aws.DateTime` | RFC 3339 text, wherever it is |
| `aws.HttpDate` | An HTTP date, wherever it is |
| `aws.EpochSeconds` | A number of seconds, wherever it is |

All four have `from_time`, `to_time`, `from_epoch_seconds` and `epoch_seconds`: see
[the runtime API](/reference/api/types).

### Blobs

<<< @/../examples/guide.blood#call-blob{blood}

A blob is whole in memory. Where the model marks the body of an answer as a stream of bytes, as it
does for the object in S3's `GetObject`, the operation has a second function that hands it over piece
by piece: see [Streams](/guide/streams). Any other blob comes whole, the payload of Lambda's `Invoke`
for one.

The same holds for a blob that is sent. Where the model marks the body of a request as a stream of
bytes, as it does for the object in S3's `PutObject`, the operation has a second function,
`put_object_upload`, that takes the body [piece by piece](/guide/streams#uploads). Any other blob
goes whole.

### Structures that hold themselves

A structure cannot hold itself directly, so where the model has a cycle the generator puts one member
behind `aws.Boxed<T>`: one `T` on the heap, written and read as the `T` it is.

<<< @/../examples/guide.blood#call-boxed{blood}

`aws.Boxed.new(value)` makes one, `.view()` reads it, `.get()` gives a copy.

### Members named like a keyword

A member whose name is a keyword of Blood is written as a raw identifier. `type` is the common one:

<<< @/../examples/guide.blood#call-keyword{blood}

## Operations without input or output

An operation whose model has no input takes nothing, and one without output returns nothing. The
client's page shows each signature.

## What a call does

A call returns when AWS has answered or the call has failed. It does not return a future: the task
that makes it waits. To make several calls at once, see
[Pagination and parallel calls](/guide/pagination-concurrency).

Two kinds of operations return before their answer is whole, and hand over the rest as it arrives: a
body of any size, and a stream of events. Two more take what they send as it comes: a request body
of any size, and events that are sent while the service answers. [Streams](/guide/streams) has all
four.

A call fails with an [`aws.Error`](/guide/errors) and, unless a [retry layer](/guide/retries-logging)
is provided, is sent once.

## What the generator leaves out

An operation the generator cannot get right is left out, with its reason, and the rest of its
service is generated: {{ $n($t.skipped_operations) }} {{ $t.skipped_operations === 1 ? 'operation' : 'operations' }} in {{ $word($t.services_with_skipped) }} {{ $t.services_with_skipped === 1 ? 'service' : 'services' }} today, an operation that sends
events with a member in the headers of their message. A client's page lists the ones it lacks, and
[Limits](/project/limits#streaming) has the reasons.
