---
title: Where a call goes
description: How a call finds its endpoint - the endpoint rule set of each service, FIPS, dual stack, global services, S3's addressing, the endpoints of an account, endpoint discovery, and an address of your own.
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
sign for. In 0.4.0 the rule set is also parsed for every call. On the branch of 0.8.0, in no release,
`aws.Call.Live` parses it once and keeps it: [What it costs](#cost).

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

On the branch of 0.8.0, in no release, there is a fifth:

| Field | From the environment | What the rules make of it |
|---|---|---|
| `account_id_endpoint_mode` | `AWS_ACCOUNT_ID_ENDPOINT_MODE`: `preferred`, `disabled` or `required`, in upper or lower case | Whether a service with an endpoint for each account is called there: [The endpoint of an account](#account). `.Preferred` when nothing says otherwise. Any other word in the variable fails `from_env()` with `InvalidAccountIdEndpointMode` |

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
DynamoDB's rules ask for the table. In 0.4.0 DynamoDB's rules get the table and the call stays on the
regional endpoint all the same; on the branch of 0.8.0 a table named by its ARN is reached at
[the endpoint of its account](#account). The model marks those members, and for each such operation
the generator writes a function from the input to the parameters it gives the rules.
`@aws.op(..., endpoint_params: ...)` names it:

<<< @/.vitepress/excerpts/endpoint-params.blood

<template v-if="handing.length > 0">

Of the checked-in clients, {{ handingList }} {{ handing.length === 1 ? 'does' : 'do' }} this. The page
of a client says so at each operation, under *Endpoint*.

</template>

What a model fixes for an operation, whatever its input, travels in the rule set document itself,
under `operationParams`: S3's `CreateBucket` sets `DisableAccessPoints` there, for one.

A model can also name a part of the input by a path instead of marking one member
(`smithy.rules#operationContextParams`). Five operations of the 459 models do, all of DynamoDB:
`BatchGetItem`, `BatchWriteItem`, `ImportTable`, `TransactGetItems` and `TransactWriteItems`. Their
paths are JMESPath, such as `keys(RequestItems)` and `TransactItems[*].Get.TableName`, and they find
the tables a call names. 0.4.0 does not read them, so these five operations give the rules no table.
On the branch of 0.8.0, in no release, the generated function of each evaluates its path with
[`aws.jmespath`](/reference/api/jmespath), which learned the function `keys` for it, and hands the
rules the list. The rules look at the first table of the list.

## The endpoint of an account {#account}

*On the branch of 0.8.0, in no release. 0.4.0 has none of this section.*

Four services have an endpoint for each account, and their rule sets ask for the account of the
caller (`AWS::Auth::AccountId`) and for a mode (`AWS::Auth::AccountIdEndpointMode`): DynamoDB,
DynamoDB Streams, EventBridgeV2 and Kinesis. The tests of their models give these addresses in the
commercial partition:

| Service | The endpoint of an account |
|---|---|
| DynamoDB | `{account}.ddb.{region}.amazonaws.com` |
| DynamoDB Streams | `{account}.streams-ddb.{region}.amazonaws.com` |
| EventBridgeV2 | `{account}.eventsv2.{region}.amazonaws.com` |
| Kinesis | `{account}.control-kinesis.{region}.amazonaws.com` and `{account}.data-kinesis.{region}.amazonaws.com` |

<<< @/.vitepress/excerpts/account-mode.blood

The account comes from two places:

- **The credentials.** `aws.Credentials` has a field `account_id`, empty when the source of the
  credentials names no account. `aws.Call.Live` asks the signer for it (`aws.Signer.account_id()`),
  only for a service whose rule set declares the built-in, only for a call signed with SigV4, and not
  when the mode is `.Disabled`. See [Credentials](/guide/credentials#account) for where each layer
  gets it.
- **An ARN in the call.** A DynamoDB table named by its ARN is reached in the account of the ARN,
  whatever the credentials say. So is a Kinesis stream, in 0.4.0 already and in every mode.

What the mode makes of it, for a DynamoDB call in `us-east-1`:

| Mode | Account of the credentials | Table | Goes to |
|---|---|---|---|
| `.Preferred` | `111111111111` | `jobs` | `111111111111.ddb.us-east-1.amazonaws.com` |
| `.Preferred` | `111111111111` | an ARN of account `222222222222` | `222222222222.ddb.us-east-1.amazonaws.com` |
| `.Preferred` | none, or the credentials cannot be had | `jobs` | `dynamodb.us-east-1.amazonaws.com` |
| `.Disabled` | any | any | `dynamodb.us-east-1.amazonaws.com` |
| `.Required` | `111111111111` | `jobs` | `111111111111.ddb.us-east-1.amazonaws.com` |
| `.Required` | none | `jobs` | nowhere: `NoEndpoint`, before anything is sent |
| `.Required` | the credentials cannot be had | `jobs` | nowhere: the error of the credentials |

With `endpoint_url` the call goes to that URL in every mode. With `use_fips` it goes to the regional
FIPS endpoint, `dynamodb-fips.us-east-1.amazonaws.com`. With `use_dual_stack` the account stays in
front: `111111111111.ddb.us-east-1.api.aws`. The request is signed for the same region and the same
name either way. An account that cannot be a label of a host name is refused by the rules, as
`NoEndpoint`. FIPS is the business of each rule set: DynamoDB Streams, EventBridgeV2 and Kinesis have
FIPS endpoints of an account, DynamoDB has not. A batch or a transaction goes by its first table: named by an ARN, to the account of
that ARN; named by a name, to the account of the credentials.

The rows above are this test of the generated DynamoDB client, over a signer that names an account:

<<< @/.vitepress/excerpts/test-account-endpoint.blood

Two things to know before you rely on it:

- **It costs one more look at the credentials.** With `aws.crt.Live`, `aws.Signer.account_id()`
  resolves the credentials of the default chain, and signing the call resolves them again: two
  lookups for each call to one of these four services, where there was one. It is asked with
  `endpoint_url` set too. `.Disabled` asks nothing.
- **None of it has met AWS.** No call has been sent to an endpoint of an account, and the emulator is
  reached through `endpoint_url`, where the mode has no effect. The tests are the ones above and the
  endpoint tests of the four models: [How it is checked](#checked).

## Endpoint discovery {#discovery}

*On the branch of 0.8.0, in no release. In 0.4.0 these operations are sent to the regional endpoint
like any other: [Limits](/project/limits#discovery).*

{{ $n($t.discovered_operations) }} operations of {{ $list($t.services_with_discovered) }} are not
handled at the regional endpoint, 14 of Timestream Query and 18 of Timestream Write. Their model says
each must go to an address that the service's `DescribeEndpoints` returns
(`aws.api#clientDiscoveredEndpoint`, required). The layer `aws.Call.Discovery(config)` looks that
address up:

<<< @/.vitepress/excerpts/call-discovery.blood

It stands after `aws.Call.Live` and before a retry layer, and needs `std.sys.Clock`:

```blood
provide { ..., aws.Call.Live(config), aws.Call.Discovery(config), aws.timestreamwrite.TimestreamWrite.Live } { ... }
```

Neither Timestream client is checked in: [generate](/guide/generating) the one you need.

- **It asks once for each service.** The first such call sends `DescribeEndpoints` with the body
  `{}` where the rules send the service's calls, takes the first endpoint of the answer, and sends the
  call to its `Address`. The call is signed for the same region and name as it would be at the regional endpoint.
- **It keeps the address** for the minutes the answer names (`CachePeriodInMinutes`), a week at
  most, for every task that calls through the layer. Then the next call asks again. An answer
  without a period, or with 0, is asked for again by every call.
- **A discovery that fails fails the call**: with the error of `DescribeEndpoints`, or as
  `EndpointDiscoveryFailed`, kind `Serialization`, when the answer is not JSON or names no address.
  Nothing is kept, and the next call asks again.
- **`InvalidEndpointException`** from the service drops the address. The call is sent once more, to
  an address asked for anew. Refused there as well, it fails with that error. Only a whole call is
  sent again so, not one that is begun as a stream.
- **Tasks that find no address at the same moment each ask.** The address of the answer that comes
  last stays.
- **Without the layer** `aws.Call.Live` refuses such an operation before anything is sent, with an
  error of the kind `Config`, code `NoEndpointDiscovery` (`aws.NO_DISCOVERY`). The other operations of
  the service are sent as before.
- **With `endpoint_url`** nothing is discovered and nothing is refused, with the layer or without:
  every call goes to that URL.

The test below declares a service of two discovered operations and one plain one, and reads what was
sent where. `Taped` is a transport that plays back a script and a signer that stamps what it was
asked to sign for:

<<< @/.vitepress/excerpts/test-discovery.blood

The layer is written for the awsJson protocols, which both Timestream services speak. It has run
against this script and others like it, and never against Timestream: what the real `DescribeEndpoints`
answers was read from the model, not seen.

DynamoDB marks 46 operations as ones that may be discovered and need not be. They are sent to the
endpoint the rules give, with the layer or without.

## When there is no endpoint {#errors}

A call the rules have no endpoint for fails before anything is sent, with an `aws.Error` of the kind
`Config`:

| Code | When |
|---|---|
| `NoEndpoint` | The rules end in an error. The message is the rule set's own: `Invalid Configuration: Missing Region`, or that a service has no FIPS endpoint in a partition. Or a service [declared without rules](#by-hand) is asked for a FIPS or a dual-stack endpoint. On the branch of 0.8.0 also a call that [must go to the endpoint of an account](#account) and has none. The constant is `aws.rules.NO_ENDPOINT` |
| `NoEndpointDiscovery` | On the branch of 0.8.0, in no release: the operation goes to a [discovered endpoint](#discovery), and no `aws.Call.Discovery` stands in the stack. The constant is `aws.NO_DISCOVERY` |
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

The rule set is JSON text. 0.4.0 parses it again for every call: there is no cache. On a release
build, asking where one call goes takes, in 0.4.0:

<table>
<thead><tr><th>Service</th><th>Size of the rule set</th><th>Time for one call</th></tr></thead>
<tbody>
<tr v-for="row in $facts.measured.endpoints.cost" :key="row.service"><td>{{ row.service }}</td><td>{{ row.kilobytes }} KB</td><td>{{ row.microseconds }} microseconds</td></tr>
</tbody>
</table>

That is little next to a request that crosses a network.

On the branch of 0.8.0, in no release, `aws.Call.Live` parses the rule set of a service once and keeps
it for as long as the layer is provided, in an `aws.rules.Cache`. A rule set is found there by the
name of its service and by its whole text, so two services of one name do not get each other's rules.
The cache holds 64 rule sets (`aws.rules.CACHE_MOST`). One more empties it, and it starts
over. Only the parsed rules are kept: they are evaluated for every call, and no resolved endpoint is
remembered.

The engineer who wrote the cache measured one call before and after it, in a release build on a
sandbox with 4 CPUs. That is another machine than the one of the table above, so the two tables do
not compare:

<table>
<thead><tr><th>Service</th><th>Parsed for every call</th><th>Parsed once</th></tr></thead>
<tbody>
<tr v-for="row in $facts.measured.endpoints.cost_cached" :key="row.service"><td>{{ row.service }}</td><td>{{ row.before }} microseconds</td><td>{{ row.after }} microseconds</td></tr>
</tbody>
</table>

The cache belongs to `aws.Call.Live`. Two ways of asking go around it, and parse for every call:
`aws.Config.target`, and `aws.rules.resolve` called directly. On the branch they are slower than they
were: the whole document is turned into rules before one is evaluated, where 0.4.0 walks the JSON
only as far as the answer. For S3 that is
{{ $facts.measured.endpoints.cost_uncached_s3 }} microseconds on the same machine, by the same
engineer. Whoever asks more
than once parses once with `aws.rules.RuleSet.parse(rules)` and asks the result, `set.resolve(...)`,
or uses an `aws.rules.Cache`.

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

On the branch of 0.8.0, in no release, the program also runs the operation inputs of those tests
(`operationInputs`): calls as a client makes them, each of which must reach the endpoint of its test.
The models have 656, and the engineer who wrote this reports that 656 of 656 do.

[What is tested](/project/testing#endpoints) has the details, and
[Limits](/project/limits#endpoints) what the rules cannot do here yet.

## Coming from 0.4.0 {#upgrade}

Nothing of this is released. When it is, three things change for a program that changes no line:

- **DynamoDB, DynamoDB Streams, EventBridgeV2 and Kinesis go to another host** when the account is
  known: from the credentials, or for DynamoDB from the ARN of a table. A DynamoDB call that went to
  `dynamodb.eu-west-1.amazonaws.com` goes to `{account}.ddb.eu-west-1.amazonaws.com`. Whatever names
  the regional host, a firewall or the allow-list of a proxy, has to allow the new one. Or the program
  sets `account_id_endpoint_mode: .Disabled`, or `AWS_ACCOUNT_ID_ENDPOINT_MODE=disabled` with
  `aws.Config.from_env()`, and its calls go where 0.4.0 sends them. A program with `endpoint_url` is
  not affected. Credentials name an account only where their source does: see
  [Credentials](/guide/credentials#account).
- **The same four services cost one more credentials lookup for each call** with `aws.crt.Live`.
  `.Disabled` removes it.
- **The Timestream operations with a discovered endpoint are refused** as `NoEndpointDiscovery`
  where they were sent to the regional endpoint. Add `aws.Call.Discovery(config)` after
  `aws.Call.Live(config)`. A program that asked `DescribeEndpoints` itself and built its client with
  `endpoint_url`, as [Limits](/project/limits#discovery) has it for 0.4.0, goes on working unchanged.

And two for code that implements or calls the runtime's own interfaces: `aws.Credentials` has a
fourth field, `account_id`, empty by default, and `aws.Signer` has a third operation, `account_id()`,
which answers nothing unless a signer says otherwise. `aws.crt.Native.credentials_get` takes two more
arguments, so `shim.c` and `crt.blood` go together.

## Reference

- [`aws.rules`](/reference/api/rules), the interpreter: `aws.rules.resolve` and the functions of the
  rules language. On the branch of 0.8.0 also `aws.rules.RuleSet` and `aws.rules.Cache`.
- [`aws.Call.Discovery`](/reference/api/discovery#aws-Call-Discovery) and
  [`aws.AccountIdEndpointMode`](/reference/api/config#aws-AccountIdEndpointMode), on the same branch.
- [`aws.Config.target`](/reference/api/call#aws-Config-target), which turns a request into a URL and
  what to sign for.
- <SourceLink path="aws/rules.blood" /> and <SourceLink path="aws/partitions.blood" />, the sources.
