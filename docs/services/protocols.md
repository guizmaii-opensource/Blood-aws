---
title: Protocols
description: The AWS protocols the runtime speaks - what each puts on the wire, and what a generated declaration looks like.
---

<script setup>
import { data as facts } from '../.vitepress/theme/data/facts.data'
const p = Object.fromEntries(facts.coverage.protocols.map((x) => [x.name, x]))
</script>

# Protocols

An AWS service speaks one or more wire protocols, and its Smithy model says which. The runtime
implements {{ $word($spoken.length) }}: {{ $list($spoken) }}. Every one of AWS's
{{ $n($t.services) }} service models names at least one of them, and
{{ $n($t.generated_services) }} have a generated client: [Coverage](./) has the table.

<CoverageNumbers show="protocols" />

Everything on this page happens inside the client layer that `@derive(aws.Client)` writes. Code that
calls a service sees none of it: the same function call, the same `aws.Error`.

Each section ends with one exchange as the generator's tests pin it down: the answer the fake
transport gives, the call, and the request that was sent.

## awsJson1_0 and awsJson1_1 {#awsjson}

{{ $n(p.awsJson1_0.generated_services + p.awsJson1_1.generated_services) }} services, among them
DynamoDB, SQS and Step Functions (1.0), and KMS, ECS, Kinesis, Secrets Manager, SSM and CloudWatch
Logs (1.1).

Every operation is a `POST` to `/`. The operation is named in a header, and the input and the output
are JSON documents:

| | |
|---|---|
| Request line | `POST /` |
| `content-type` | `application/x-amz-json-1.0` or `application/x-amz-json-1.1` |
| `x-amz-target` | the service's target prefix, a dot, the operation: `AmazonSQS.SendMessage` |
| Body | the input as JSON, with the member names of the model |
| Answer | the output as JSON |
| Error | the code is in `x-amzn-errortype`, or in `__type` or `code` of the body |

The two versions differ in the content type and nothing else here.

A structure derives `std.Json`, and each member is renamed to its name in the model:

<<< @/.vitepress/excerpts/generated-json.blood

<<< @/.vitepress/excerpts/generated-service-json.blood

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-json.blood
:::

## restJson1 {#restjson1}

{{ $n(p.restJson1.generated_services) }} services, the largest group: Lambda, API Gateway, EKS,
Bedrock, IoT, EventBridge Scheduler.

An operation has an HTTP method and a path of its own, and each member of the input says where it
travels: in the path, in the query string, in a header, or in the JSON body.

| | |
|---|---|
| Request line | the operation's method and path, with labels filled in: `POST /schedules/nightly` |
| Query, headers | the members bound to them |
| `content-type` | `application/json`, when there is a body |
| Body | the members bound to the body, as one JSON document; or one member that is the whole body |
| Answer | the same in reverse: status, headers and body are read into the output's members |
| Error | as for awsJson |

The input derives `aws.RestInput`, the output `aws.RestOutput`, and each member carries an
`@aws.Http` attribute:

<<< @/.vitepress/excerpts/generated-rest.blood

<<< @/.vitepress/excerpts/generated-service-rest.blood

<!--@include: @/.vitepress/excerpts/keys-http.md-->

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-rest-json.blood
:::

## restXml {#restxml}

{{ $n(p.restXml.generated_services) }} services: Amazon S3, S3 Control, CloudFront and Route 53.

The same bindings as restJson1, with XML where it has JSON. Bodies are XML documents written and read
by the runtime's own XML writer and reader.

| | |
|---|---|
| Request line, query, headers | as for restJson1 |
| `content-type` | `application/xml`, when the body is a document |
| Body | an XML document whose root element the model names, or the member that is the whole body: for S3, the object |
| `x-amz-checksum-crc32` | on operations whose model requires a checksum of the body, and by default on those that take one: see [Checksums](/guide/s3#checksums). 0.4.0 sent `content-md5` where one is required |
| Error | the `Code` and `Message` of an `<Error>` document; the status names the error when there is no body |

A structure that travels in a body derives `aws.Xml`:

<<< @/.vitepress/excerpts/generated-xml.blood

<<< @/.vitepress/excerpts/generated-service-xml.blood

<!--@include: @/.vitepress/excerpts/keys-xml.md-->

[Amazon S3](/guide/s3) shows the client in use.

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-rest-xml.blood
:::

## awsQuery {#awsquery}

{{ $n(p.awsQuery.generated_services) }} services, the older ones: IAM, STS, SNS, RDS, CloudFormation,
Auto Scaling, Elastic Load Balancing, SES, Redshift, ElastiCache.

A request is an HTML form, and an answer is XML.

| | |
|---|---|
| Request line | `POST /` |
| `content-type` | `application/x-www-form-urlencoded` |
| Body | `Action=<Operation>&Version=<version>`, then one pair for each value of the input |
| A list | numbered under `member`: `PolicyArns.member.1.arn=...` |
| A map | numbered entries, key and value apart: `MessageAttributes.entry.1.Name=...` |
| Answer | an XML document `<{Operation}Response>` that holds `<{Operation}Result>`, which holds the output |
| Error | the `Code` and `Message` of the `<Error>` in an `<ErrorResponse>` |

An input derives `aws.Query`, an output `aws.Xml`. A structure used both ways derives both:

<<< @/.vitepress/excerpts/generated-query.blood

<<< @/.vitepress/excerpts/generated-service-query.blood

<!--@include: @/.vitepress/excerpts/keys-query.md-->

The trait behind the form, which you can implement for a type of your own:

<<< @/.vitepress/excerpts/query-deriver.blood

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-query.blood
:::

## ec2Query {#ec2query}

One service: Amazon EC2, with {{ $n(p.ec2Query.generated_operations) }} operations.

It is awsQuery with habits of its own:

| | |
|---|---|
| A list | numbered directly, without `member`: `InstanceId.1=...`, `Filter.1.Value.1=...` |
| Answer | the output is the root element itself, with no `Result` element inside it |
| A list in an answer | a set of `<item>` elements |
| Error | the `Code` and `Message` of `<Response><Errors><Error>` |

The EC2 client is the largest of all, and one of the {{ $word($t.written_out_clients) }} whose
implementation the generator [writes out](/reference/generated-packages#written-out) instead of
leaving it to the deriver.

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-ec2.blood
:::

## rpcv2Cbor {#rpcv2cbor}

{{ $n(p.rpcv2Cbor.generated_services) }} services, the newest: EventBridgeV2, CloudWatch Omni, AWS
Context, AWS Assurance and Elastic Load Balancing for Envoy among them.

Smithy's own RPC protocol, with bodies in [CBOR](https://www.rfc-editor.org/rfc/rfc8949), a binary
encoding of what JSON can say. The operation is named in the path, and nothing travels in a header or
in the query string:

| | |
|---|---|
| Request line | `POST /service/{service}/operation/{operation}`, the service by the name of its shape in the model: `POST /service/AWSEventsV2/operation/CreateEventBus` |
| `smithy-protocol` | `rpc-v2-cbor`, on the request and on the answer. An answer without it was written by something else, a proxy say, and is not read |
| `accept` | `application/cbor` |
| `content-type` | `application/cbor`, when the operation has an input |
| Body | the input as one CBOR map, with the member names of the model. An operation without an input sends no body |
| A timestamp | tag 1 on the seconds since the Unix epoch, whatever format the model names for another protocol |
| A blob | a byte string, where JSON has base64 text |
| Answer | the output as one CBOR map. Pairs come in any order, and a pair no member names is skipped |
| Error | the `__type` of the body, without its namespace, and its `message` |

A structure derives `aws.Cbor`, and each member carries its key. An enum is the text of its value:

<<< @/.vitepress/excerpts/generated-cbor.blood

<<< @/.vitepress/excerpts/generated-service-cbor.blood

<!--@include: @/.vitepress/excerpts/keys-cbor.md-->

The CBOR reader and writer are the runtime's own, in pure Blood (<SourceLink path="aws/cbor.blood" />).
They are tested with the examples of RFC 8949 and the cases of Smithy's protocol test suite, and
[the EventBridgeV2 example](/guide/examples#eventbridgev2) speaks the protocol to AWS Emulator on
every push. No request of it has been sent to AWS itself: see [Limits](/project/limits#protocols).

::: details One exchange, from the generator's tests
<<< @/.vitepress/excerpts/wire-cbor.blood
:::

## A service that speaks more than one {#several}

A model may name several protocols. The generator takes the first of its own list that the model
names: {{ $list($spoken) }}. So rpcv2Cbor is its last choice: of the
{{ $n(p.rpcv2Cbor.offered_by) }} services that offer it,
{{ $n(p.rpcv2Cbor.offered_by - p.rpcv2Cbor.services) }} also speak awsJson, CloudWatch and CodeBuild
among them, and their clients speak awsJson.

<template v-if="$missing.length > 0">

The models also name protocols the runtime does not speak:

<CoverageNumbers show="unsupported" />

</template>

## What every protocol shares

- **Signing.** A request is signed with Signature Version 4 after the client has built it, unless
  its service takes a [bearer token](/guide/credentials#bearer) or the model leaves the operation
  [unsigned](/guide/credentials#unsigned).
- **Errors.** A response that is not 2xx becomes an `aws.Error` with the service's code:
  [Errors](/guide/errors).
- **Idempotency tokens.** The client fills in the token the caller left unset:
  [Idempotency tokens](/guide/idempotency).
- **Response streaming.** A body that is a stream of bytes can be read piece by piece in the two
  REST protocols, and a stream of events in every protocol that has one: [Streams](/guide/streams).
- **Request streaming.** A request body that is a stream of bytes can be
  [written piece by piece](/guide/streams#uploads) in the two REST protocols, the only ones that
  have such a body.
- **Events sent while the service answers.** An operation of a restJson1 service whose input and
  output are both streams of events is [a call that goes both ways](/guide/streams#duplex), over
  HTTP/2. No other protocol has such an operation in AWS's models, and none is generated for one.
  These calls have met no service yet: [Limits](/project/limits#streaming).

The tests of each protocol include Smithy's own protocol test cases for awsQuery, ec2Query and
rpcv2Cbor, and answers recorded in botocore's test suite: see [What is tested](/project/testing).
