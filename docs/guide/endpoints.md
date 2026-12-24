---
title: Where a call goes
description: How a call finds its endpoint - the endpoint rule set of each service, FIPS, dual stack, global services, S3's addressing, and an address of your own.
---

<script setup>
// The checked-in clients with operations that hand the endpoint rules members of their input.
const handing = $facts.clients.filter((c) => c.endpoint_params > 0)
const handingList = $list(handing.map((c) => c.title + ' (' + $n(c.endpoint_params) + ' of its ' + $n(c.operations) + ' operations)'))
</script>

# Where a call goes

You give a client a region. Where its calls go from there is the service's own business, and the
model of the service says it: every model carries an **endpoint rule set**, a small decision tree over
the region, FIPS, dual stack, a custom endpoint and, for a few services, members of the request. The
generator writes the rule set next to the client, and `aws.Call.Live` evaluates it for every call with
`aws.rules`, an interpreter of the rules language written in Blood. The answer is the URL and what to
sign for.

<div class="addresses">

<!--@include: @/.vitepress/excerpts/where-calls-go.md-->

</div>

The regional pattern `https://{service}.{region}.amazonaws.com` is wrong for
{{ $facts.measured.endpoints.pattern_wrong.in_some_partition }} of the
{{ $facts.measured.endpoints.pattern_wrong.services }} services in some partition, and for
{{ $facts.measured.endpoints.pattern_wrong.in_the_commercial_partition }} of them in the commercial
one. The rules are what makes IAM, Route 53, CloudFront, WAF and the newer `api.aws` services reachable
without an override.

## The settings {#settings}

These fields of [`aws.Config`](/guide/configuration) are the parameters the rule sets share:

| Field | From the environment | What the rules make of it |
|---|---|---|
| `region_name` | `AWS_REGION`, else `AWS_DEFAULT_REGION` | The region, and through it the partition: `amazonaws.com`, `amazonaws.com.cn` and the others |
| `use_fips` | `AWS_USE_FIPS_ENDPOINT` | The FIPS 140 endpoint of the service. A service that has none in the region refuses the call |
| `use_dual_stack` | `AWS_USE_DUALSTACK_ENDPOINT` | The endpoint that answers over IPv6 as well as IPv4 |
| `endpoint_url` | `AWS_ENDPOINT_URL` | That URL instead of AWS's, for every service of the stack: an emulator, a proxy |

`aws.Config.from_env()` reads each of them. A switch is on when its variable says `true`, in upper or
lower case, and off otherwise.

## Seen from a test {#tested}

The test below runs the real `aws.Call.Live` and the generated IAM, SQS and S3 clients over a signer
that stamps what it is asked to sign for and a transport that notes where each request goes. Nothing in it is
particular to a service: the address and the signing region come out of the rule set each client
carries.

<<< @/../examples/guide_tests.blood#test-endpoints{blood}

It is one of the tests `blood test examples` runs. `no_lines()` is an empty list behind a mutex.

## Amazon S3 {#s3}

S3's rule set is the largest, because a bucket is part of the address:

- **In the host name**, `my-bucket.s3.eu-west-1.amazonaws.com`, when the name can be one label of a
  host name: 3 to 63 lower-case letters, digits and dashes, with a letter or a digit at both ends.
- **In the path**, `s3.eu-west-1.amazonaws.com/my.bucket`, otherwise. A dot would break the wildcard
  of S3's certificate.
- **An access point** is named by its ARN where a bucket goes. It has a host name of its own, and the
  request is signed for the region of the ARN, not for the client's.
- **With `endpoint_url`** the bucket always goes in the path, the way emulators and most proxies want
  it. The official SDKs would put it in the host name unless told otherwise.

FIPS and dual stack change the host name the same way they do for any service. What S3 has and this
client does not is listed under [Limits: Amazon S3](/project/limits#s3).

## Members of the request {#request}

A few services address a call by what is in it: S3 Control puts the account id in front of the host
name, Kinesis has endpoints for each account and takes the account from the ARN of a stream,
DynamoDB's rules ask for the table. The model marks those members, and for each such operation the
generator writes a function from the input to the parameters it gives the rules.
`@aws.op(..., endpoint_params: ...)` names it:

<<< @/.vitepress/excerpts/endpoint-params.blood

<template v-if="handing.length > 0">

Of the checked-in clients, {{ handingList }} {{ handing.length === 1 ? 'does' : 'do' }} this. The page
of a client says so at each operation, under *Endpoint*.

</template>

What a model fixes for an operation, whatever its input, travels in the rule set document itself,
under `operationParams`: S3's `CreateBucket` sets `DisableAccessPoints` there, for one.

## When there is no endpoint {#errors}

A call the rules have no endpoint for fails before anything is sent, with an `aws.Error` of the kind
`Config`:

| Code | When |
|---|---|
| `NoEndpoint` | The rules end in an error. The message is the rule set's own: `Invalid Configuration: Missing Region`, or that a service has no FIPS endpoint in a partition. Or a service [declared without rules](#by-hand) is asked for a FIPS or a dual-stack endpoint. The constant is `aws.rules.NO_ENDPOINT` |
| `UnsupportedAuth` | The endpoint exists, and can only be signed in a way this client does not know: SigV4A, or the session of S3 Express. See [Limits: only SigV4](/project/limits#sigv4) |
| `InvalidRegion` | `region_name` is not made of lower-case letters, digits and dashes, and no `endpoint_url` is set |
| `InvalidEndpointRules` | The rule set cannot be evaluated: it is not the rules language this interpreter knows. The constant is `aws.rules.INVALID_RULES` |

<<< @/../examples/guide_tests.blood#test-no-endpoint{blood}

## A service declared by hand {#by-hand}

`endpoint_rules` is a key of `@aws.api(...)` like the others, and it is optional. A
[service you declare yourself](/guide/handwritten-service) may leave it out and gets the regional
pattern: `https://{endpoint_prefix}.{region}.{suffix of the region's partition}`, or `endpoint_url`
when that is set. To give it rules, name a function that returns the rule set as JSON text, the way a
generated package does in its `endpoint_rules.blood`.

The pattern knows one endpoint for a region. With `use_fips` or `use_dual_stack` set, a call to a
service without rules is refused with `NoEndpoint` before anything is sent, with `endpoint_url` too.

## What it costs {#cost}

The rule set is JSON text, and it is parsed again for every call: there is no cache. On a release
build, asking where one call goes takes:

<table>
<thead><tr><th>Service</th><th>Size of the rule set</th><th>Time for one call</th></tr></thead>
<tbody>
<tr v-for="row in $facts.measured.endpoints.cost" :key="row.service"><td>{{ row.service }}</td><td>{{ row.kilobytes }} KB</td><td>{{ row.microseconds }} microseconds</td></tr>
</tbody>
</table>

That is little next to a request that crosses a network, and it is work a cache would save:
[Limits](/project/limits#endpoints).

A program carries the rule sets of the services it uses and no others. Those of all
{{ $n($t.generated_services) }} generated services come to
{{ ($t.generated_endpoint_rules_bytes / 1e6).toFixed(1) }} MB.

## How it is checked {#checked}

The models carry tests of their own rule sets: inputs, and the endpoint each must give. The
`aws.conformance` package runs them, in CI, on every model and again on what the generator wrote:

- {{ $n($facts.conformance.model_tests) }} tests pass on the rule sets of the
  {{ $n($facts.conformance.models) }} models;
- the {{ $n($facts.conformance.package_tests) }} of the generated services pass again on the rule set
  each of the {{ $n($facts.conformance.packages) }} generated packages carries;
- every generated operation is then asked where it goes, the way `aws.Call.Live` asks:
  {{ $n($facts.conformance.services_reaching_every_operation) }} of the
  {{ $n($facts.conformance.services_asked) }} services reach an endpoint for every operation.

[What is tested](/project/testing#endpoints) has the details, and
[Limits](/project/limits#endpoints) what the rules cannot do here yet.

## Reference

- [`aws.rules`](/reference/api/rules), the interpreter: `aws.rules.resolve` and the functions of the
  rules language.
- [`aws.Config.target`](/reference/api/call#aws-Config-target), which turns a request into a URL and
  what to sign for.
- <SourceLink path="aws/rules.blood" /> and <SourceLink path="aws/partitions.blood" />, the sources.
