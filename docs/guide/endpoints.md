---
title: Where a call goes
description: How a call finds its endpoint - the endpoint rule set of each service, FIPS, dual stack, global services, S3's addressing, the endpoints of an account, endpoint discovery, how an endpoint is signed, and an address of your own.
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
sign for. `aws.Call.Live` parses a rule set once and keeps it: [What it costs](#cost).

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

There is a fifth, new in 0.5.0:

| Field | From the environment | What the rules make of it |
|---|---|---|
| `account_id_endpoint_mode` | `AWS_ACCOUNT_ID_ENDPOINT_MODE`: `preferred`, `disabled` or `required`, in upper or lower case | Whether a service with an endpoint for each account is called there: [The endpoint of an account](#account). `.Preferred` when nothing says otherwise. Any other word in the variable fails `from_env()` with `InvalidAccountIdEndpointMode` |

There are more, new in 0.6.0, each the name of a setting of the AWS SDKs:

| Field | From the environment | What the rules make of it |
|---|---|---|
| `endpoint_discovery` | `AWS_ENDPOINT_DISCOVERY_ENABLED`: `true`, `false` or `auto`, in upper or lower case, with or without blanks around the word | Which calls `aws.Call.Discovery` sends to a discovered address: [Endpoint discovery](#discovery-settings). `.Auto` when nothing says otherwise. Any other word in the variable fails `from_env()` with `InvalidEndpointDiscovery`. No rule set reads it: the layer and `aws.Call.Live` do |
| `sigv4a_signing_region_set` | `AWS_SIGV4A_SIGNING_REGION_SET`: `*`, or region names with commas between them and no spaces | The regions a Signature Version 4A holds in: [How an endpoint is signed](#sigv4a). Empty by default. Anything else in the variable fails `from_env()` with `InvalidRegion` |
| `s3_disable_express_session_auth` | `AWS_S3_DISABLE_EXPRESS_SESSION_AUTH` | A directory bucket is signed for with the caller's own credentials and no session: [Directory buckets](/guide/s3#directory-buckets) |
| `s3_accelerate` | none: the AWS SDKs read it from a configuration file only | [The settings of S3](#s3-settings) |
| `s3_addressing_style` | none, for the same reason | [The settings of S3](#s3-settings) |
| `s3_use_arn_region` | `AWS_S3_USE_ARN_REGION` | [The settings of S3](#s3-settings) |
| `s3_disable_multiregion_access_points` | `AWS_S3_DISABLE_MULTIREGION_ACCESS_POINTS` | [The settings of S3](#s3-settings) |
| `s3_us_east_1_regional_endpoint` | `AWS_S3_US_EAST_1_REGIONAL_ENDPOINT`: `regional` or `legacy`, in lower case | [The settings of S3](#s3-settings). Any other word fails `from_env()` with `InvalidRegionalEndpoints` |
| `sts_regional_endpoints` | `AWS_STS_REGIONAL_ENDPOINTS`: `regional` or `legacy`, in lower case | [STS](#sts-settings). Any other word fails `from_env()` with `InvalidRegionalEndpoints` |

The rule sets of S3, S3 Control and STS bind the last eight, and the rule set of another service
binds none of them.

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
- **With `endpoint_url`** the bucket goes in the path, the way emulators and most proxies want
  it. The official SDKs would put it in the host name unless told otherwise. Since 0.6.0
  `s3_addressing_style: .Virtual` puts it in the host name there too.

FIPS and dual stack change the host name the same way they do for any service. What S3 has and this
client does not is listed under [Limits: Amazon S3](/project/limits#s3).

### The settings of S3 {#s3-settings}

*New in 0.6.0.* Five fields of `aws.Config` are built-ins of S3's rule set, and each is the
setting of the same name in the AWS SDKs:

<<< @/.vitepress/excerpts/s3-settings.blood

| Field | Default | What it does | What is refused, as `NoEndpoint` |
|---|---|---|---|
| `s3_accelerate` | `false` | Transfer Acceleration: the call goes to `bucket.s3-accelerate.amazonaws.com`, or to `bucket.s3-accelerate.dualstack.amazonaws.com` with `use_dual_stack`. The bucket is in the host name whatever the addressing style says. A call that names no bucket goes to the regional endpoint | With `endpoint_url`, with `use_fips`, for a bucket whose name cannot be part of a host name, for a Multi-Region Access Point and for an access point on Outposts |
| `s3_addressing_style` | `.Auto` | `.Path`: the bucket is in the path wherever the call goes. `.Virtual`: in the host name where its name allows it, with `endpoint_url` too, as `bucket.its-host`. `.Auto`: in the host name at the endpoints of S3, in the path with `endpoint_url` | Nothing. A bucket named by an ARN is never in the path, and an `endpoint_url` that is an IP address takes no name in front of it |
| `s3_use_arn_region` | unset | Whether a call that names its bucket or access point by an ARN of another region goes to the region of the ARN, signed for that region. Unset, it is on for S3 and off for S3 Control, as in the AWS SDKs. Set, it holds for both | Off: an ARN whose region is not `region_name` |
| `s3_disable_multiregion_access_points` | `false` | Nothing, until it is on | On: every call that names a [Multi-Region Access Point](/guide/s3#mrap) |
| `s3_us_east_1_regional_endpoint` | `.Regional` | `.Legacy`: under `region_name: "us-east-1"` the call goes to `s3.amazonaws.com`, signed for `us-east-1`. Without effect in another region, and with `use_fips` or `use_dual_stack` | Nothing |

Two defaults differ from an AWS SDK you may know. `s3_us_east_1_regional_endpoint` is `.Regional`
here, as in the newer AWS SDKs and as this client always called S3. The AWS SDK for Python and the
AWS CLI default to `legacy`. And `.Auto` with `endpoint_url` means the path here.

Each address below is the one the endpoint tests of S3's model expect, and where a comment says
so, the one botocore 1.45.8 resolves for the same setting:

<<< @/.vitepress/excerpts/test-s3-accelerate.blood

<<< @/.vitepress/excerpts/test-s3-addressing.blood

No call has been sent to an acceleration endpoint or to `s3.amazonaws.com`.

### STS {#sts-settings}

*New in 0.6.0.* `sts_regional_endpoints: .Legacy` sends the calls of the AWS Security Token
Service to `sts.amazonaws.com`, signed for `us-east-1`, from the regions that were served
there before STS had regional endpoints: fifteen commercial regions of before 2019, and `aws-global`.
From any other region, with `endpoint_url` and with `use_fips` it changes nothing. The default is
`.Regional`, here and in the AWS SDKs.

### S3 Control {#s3-control}

*`aws.s3control` is checked in since 0.6.0.* With 0.5.0 the client was one you
[generated](/guide/generating), without the tests below.

Amazon S3 Control manages what belongs to an account: access points, jobs, the buckets on an
outpost. Its rule set addresses a call by the account and by an ARN in the input:

- **The account is in front of the host name**, `123456789012.s3-control.us-west-2.amazonaws.com`,
  and in the header `x-amz-account-id`. It is the member `account_id` of the input. One that
  cannot be a label of a host name, an empty one included, is refused as `NoEndpoint` before
  anything is sent. With `endpoint_url` the account goes in front of that host too.
  `CreateBucket` takes no account, and goes to `s3-control.us-west-2.amazonaws.com`.
- **An access point or a bucket on an outpost is named by its ARN**,
  `arn:aws:s3-outposts:us-west-2:123456789012:outpost:op-01234567890123456:accesspoint:myaccesspoint`
  or `...:bucket:mybucket`. The call goes to `s3-outposts.us-west-2.amazonaws.com`, signed for the
  name `s3-outposts` and the region of the ARN, with the outpost in the header `x-amz-outpost-id`
  and the account of the ARN in `x-amz-account-id`. The ARN stays in the path, percent-encoded.
  With `use_fips` the host is `s3-outposts-fips.us-west-2.amazonaws.com`, and with
  `use_dual_stack` `s3-outposts.us-west-2.api.aws`.
- **`CreateBucket` and `ListRegionalBuckets` take the outpost by its id** (`outpost_id`), and go
  to the same Outposts endpoint when one is named.
- **An ARN of another region is refused** unless [`s3_use_arn_region`](#s3-settings) is on, which
  for S3 Control it is not by default. An ARN of another partition is refused always.
- **The account of an ARN and the `account_id` of the input have to be the same**, or the call is
  refused as `NoEndpoint`.

<<< @/.vitepress/excerpts/test-s3control-outposts.blood

Each address of that test is the one an endpoint test of the model expects, or the one botocore
1.45.8 sends the same call to. Two things the AWS SDKs do and this client does not:

- **`account_id` is not filled from the ARN.** botocore lets a caller leave the account out beside
  an ARN and takes the one of the ARN. Here the member is one every input has to give, and an
  empty one is not the account of the ARN: the call is refused.
- **`s3_accelerate` is ignored for S3 Control.** Its rule set knows no acceleration, and a call
  goes where it goes without the setting. botocore refuses a call that names its resource by an
  ARN under that setting.

**A header the endpoint rules give replaces the one of the same name the request has**, as in the
AWS SDKs. The rules of S3 Control name the account of an ARN in `x-amz-account-id`, which is also
where the input says its account: the request carries that header once. This holds for every
service, for a call that is sent and for one that is presigned:

<<< @/.vitepress/excerpts/test-endpoint-headers.blood

No call of `aws.s3control` has met AWS, an outpost or an emulator: no example calls it.

## How an endpoint is signed {#sigv4a}

The rule set says how each endpoint is signed, in a list of authentication schemes. This client
knows three of them:

| Scheme | What it is | Who signs it |
|---|---|---|
| `sigv4` | Signature Version 4, for one region. Almost every endpoint | Every signer |
| `sigv4a` | Signature Version 4A, the signature that holds in more than one region: a Multi-Region Access Point of S3, a global endpoint of EventBridge, CloudFront KeyValueStore | `aws.crt.Live` and `aws.crt.Live.WithProvider`. `aws.Signer.SigV4` fails the call as `NoSigV4A`. New in 0.6.0 |
| `sigv4-s3express` | Signature Version 4 with the credentials of a session of a directory bucket | Every signer, with the session `aws.Call.S3Express` asked for: [Directory buckets](/guide/s3#directory-buckets). New in 0.6.0 |

0.5.0 knew `sigv4` alone and refused an endpoint that offers nothing else as `UnsupportedAuth`.

The rules:

- **`sigv4` is preferred where an endpoint offers both.** Of the schemes an endpoint lists, the
  first that is `sigv4` or `sigv4-s3express` is taken, and `sigv4a` only where the endpoint offers
  neither. The AWS SDKs take the first they know. Signature Version 4 is what every signer has, so
  an access point on Outposts, which offers `sigv4a` first and `sigv4` second, is signed with
  `sigv4` here.
- **The regions of a SigV4A signature** are `aws.Config.sigv4a_signing_region_set` when it is set,
  else the regions the endpoint names, else every region, `*`. They travel in the signed header
  `x-amz-region-set`, so the setting is held to `*` or region names with commas between them:
  anything else fails the call as `InvalidRegion`.
- **The CRT derives the key.** Signature Version 4A signs with a key on an elliptic curve, which
  aws-c-auth derives from the credentials for the one signature. Like the secret key, it does not
  leave C with `aws.crt.Live`.
- **A signer of your own** has `sign_v4a` and `sign_s3express` with defaults that fail, as
  `NoSigV4A` and `NoSessionSigning`: a signer written before them compiles, and fails the calls
  that need them.
- **A stream of events and a presigned URL are for `sigv4` alone.** `aws.Call.begin_events` and
  `aws.Call.presign` refuse an endpoint that is signed with `sigv4a` as `UnsupportedAuth`.
- **A scheme this client does not know** is refused as `UnsupportedAuth` before anything is sent.

<<< @/.vitepress/excerpts/test-sigv4a.blood

`Ledger` is a service declared for the test, whose rules offer `sigv4a` alone for one operation. The
signature of the CRT is checked in the tests of `aws.crt` with the public key of the SigV4A suite
of aws-c-auth. No request signed with SigV4A has met AWS.

## Members of the request {#request}

A few services address a call by what is in it: [S3 Control](#s3-control) puts the account id in
front of the host name, Kinesis has endpoints for each account and takes the account from the ARN of a stream,
DynamoDB's rules ask for the table: one named by its ARN is reached at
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
the tables a call names. The generated function of each evaluates its path with
[`aws.jmespath`](/reference/api/jmespath) and hands the rules the list. The rules look at the first
table of the list. That is new in 0.5.0: before it these five operations gave the rules no table.

## The endpoint of an account {#account}

*New in 0.5.0, and on by default.*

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
  only for a service whose rule set takes the built-in, only for a call signed with SigV4, not
  when the mode is `.Disabled`, and not when `endpoint_url` is set. See
  [Credentials](/guide/credentials#account) for where each layer gets it.
- **An ARN in the call.** A DynamoDB table named by its ARN is reached in the account of the ARN,
  whatever the credentials say. So is a Kinesis stream, as in 0.4.0, and in every mode:
  `.Disabled` tells the rules that the endpoints of an account are off, and what a rule set does
  with that is its own.

What the mode makes of it, for a DynamoDB call in `us-east-1`:

| Mode | Account of the credentials | Table | Goes to |
|---|---|---|---|
| `.Preferred` | `111111111111` | `jobs` | `111111111111.ddb.us-east-1.amazonaws.com` |
| `.Preferred` | `111111111111` | an ARN of account `222222222222` | `222222222222.ddb.us-east-1.amazonaws.com` |
| `.Preferred` | none | `jobs` | `dynamodb.us-east-1.amazonaws.com` |
| `.Preferred` | the credentials cannot be had | `jobs` | nowhere: the error of the credentials |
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

Credentials that cannot be had fail the call in `.Preferred` too, with their own error of the kind
`Credentials`: the call could not be signed either, and it fails once where it would have waited
for them twice. A signer that fails `account_id()` in any other way sends a `.Preferred` call to the
regional endpoint.

With [endpoint discovery turned on](#discovery-settings), a discovered address stands in
for the endpoint of the account, in every mode and for a table named by an ARN too. The question
itself, `DescribeEndpoints`, goes where the rows above say.

The rows above are this test of the generated DynamoDB client, over a signer that names an account:

<<< @/.vitepress/excerpts/test-account-endpoint.blood

Two things to know before you rely on it:

- **It costs one more look at the credentials.** With `aws.crt.Live`, `aws.Signer.account_id()`
  resolves the credentials of the default chain, and signing the call resolves them again: two
  lookups for each call to one of these four services, where there was one. The first reads the
  access key id and the account from the CRT and nothing else: the secret key is not copied into
  Blood memory for it. An account longer than the binding has room for reads as none. With
  `endpoint_url` set, and with `.Disabled`, nothing is asked.
- **`aws.Config.target` and `aws.Config.url` do not know the account.** They answer the regional
  endpoint where `aws.Call.Live` goes to the one of the account, and under `.Required` they fail
  where `aws.Call.Live` finds the account. They are for a URL to show.
- **A presigned request goes where the call would**: `aws.Call.presign` asks for the account the
  same way.
- **None of it has met AWS.** No call has been sent to an endpoint of an account, and the emulator is
  reached through `endpoint_url`, where the mode has no effect. The tests are the ones above and the
  endpoint tests of the four models: [How it is checked](#checked).

## Endpoint discovery {#discovery}

*New in 0.5.0. 0.4.0 sent these operations to the regional endpoint like any other; 0.5.0 refuses
them without the layer below: see [Upgrading from 0.4.0](#upgrade).*

{{ $n($t.discovered_operations) }} operations of {{ $list($t.services_with_discovered) }} are not
handled at the regional endpoint, 14 of Timestream Query and 18 of Timestream Write. Their model says
each must go to an address that the service's `DescribeEndpoints` returns
(`aws.api#clientDiscoveredEndpoint`, required). The layer `aws.Call.Discovery(config)` looks that
address up:

<<< @/.vitepress/excerpts/call-discovery.blood

It stands after `aws.Call.Live` and before a retry layer, and needs `aws.Signer` and
`std.sys.Clock`. A stack with `aws.crt.Live` or `aws.Signer.SigV4` has the signer already:

```blood
provide { ..., aws.Call.Live(config), aws.Call.Discovery(config), aws.timestreamwrite.TimestreamWrite.Live } { ... }
```

Neither Timestream client is checked in: [generate](/guide/generating) the one you need.

- **It asks once for each service and caller.** The first such call sends `DescribeEndpoints` with
  the body `{}` where the rules send the service's calls, takes the first endpoint of the answer, and
  sends the call to its `Address`. The call is signed for the same region and name as it would be at
  the regional endpoint.
- **The address is taken as a host name and nothing else**, and the call goes there over
  `https://`. An answer whose address has a scheme, a port, a user or a path, or is not a valid
  host name, is refused as `EndpointDiscoveryFailed`: an answer is not trusted to say more than a
  host.
- **It keeps the address** for the minutes the answer names (`CachePeriodInMinutes`), a week at
  most, for every task that calls through the layer. Then the next call asks again. An answer
  without a period, or with 0, is kept for one minute.
- **The address is kept for the caller it was given to**: the access key id the signer signs with
  (`aws.Signer.key_id()`), else the account of its credentials (`aws.Signer.account_id()`). A
  program whose credentials change from one account to another does not send the calls of one to
  the address of the other. A signer of your own that answers neither gets one address for a
  service whoever it signs for: provide one `aws.Call.Discovery` for each caller then. The signer
  is asked before the call is signed, so credentials that change between the two are not noticed
  for that one call.
- **A discovery that fails fails the call**: with the error of `DescribeEndpoints`, or as
  `EndpointDiscoveryFailed`, kind `Serialization`, when the answer is not JSON or names no address.
  Nothing is kept, and the next call asks again. An operation the regional endpoint
  handles too is not stopped by a discovery that gets no answer: see [below](#discovery-settings).
- **`InvalidEndpointException`, or the status 421 whatever the code,** from the service at a
  discovered address drops the address, as in botocore, if it is still the one the call was sent
  to: an address another task has found since stays. The call is sent once more, to
  an address asked for anew. Refused there as well, it fails with that error. Only a whole call is
  sent again so, not one that is begun as a stream.
- **Tasks that find no address at the same moment share one lookup** (`std.sync.SingleFlight`):
  one asks, and the others take its answer, or its error. Where a service has operations that
  must be discovered and operations that can be, and both kinds are called at that moment, there
  is one lookup for each kind.
- **Without the layer** `aws.Call.Live` refuses such an operation before anything is sent, with an
  error of the kind `Config`, code `NoEndpointDiscovery` (`aws.NO_DISCOVERY`). The other operations of
  the service are sent as before.
- **With `endpoint_url`** nothing is discovered and nothing is refused, with the layer or without:
  every call goes to that URL.
- **Only the layer makes a `Request.address`.** Since 0.6.0 that field of an `aws.Request` is
  an `aws.DiscoveredAddress`, whose fields are private to the package `aws`. The layer builds one
  from what `DescribeEndpoints` answered, bound to the service that was asked. A program can hand
  one on with its request, and can neither write one nor change what it holds, so a request names
  no host of its own. In 0.5.0 the field was a `str` that anybody could set: see
  [Upgrading from 0.5.0](#upgrade-0-5-0).
- **`aws.Call.Live` takes an address of the call it was made for alone.** It refuses, as
  `InvalidEndpoint`, a `Config` error, before anything is signed: an address that was discovered
  for another service; an address on a call whose operation has no discovered endpoint, or can
  have one while `endpoint_discovery` is not `.Enabled`; and an address that is not `https://`
  and a host name. Such a call would be signed for its service, with the caller's credentials or
  with a session, and sent to a host that is not the service's.
- **A request that carries an address already is passed on by the layer as it is**, and nothing
  is asked for it.

The test below declares a service of two discovered operations and one plain one, and reads what was
sent where. `Taped` is a transport that plays back a script and a signer that stamps what it was
asked to sign for:

<<< @/.vitepress/excerpts/test-discovery.blood

The layer is written for the awsJson protocols, which both Timestream services speak. It has run
against this script and others like it, and never against Timestream: what the real `DescribeEndpoints`
answers was read from the model, not seen.

### Where a model allows it {#discovery-settings}

*New in 0.6.0.* In 0.5.0 these operations went to the endpoint of their rules, with the layer or
without.

DynamoDB marks 46 operations as ones that can go to a discovered address and need not
(`aws.api#clientDiscoveredEndpoint`, not required): the regional endpoint handles them too. No
other of the checked-in clients has such an operation. `aws.Config.endpoint_discovery` says
whether the layer looks an address up for them. It is the `endpoint_discovery_enabled` of the AWS
SDKs, and it is off unless asked for, as there:

<<< @/.vitepress/excerpts/endpoint-discovery.blood

`aws.Config.from_env()` reads it from `AWS_ENDPOINT_DISCOVERY_ENABLED`: `true` is `.Enabled`,
`false` is `.Disabled` and `auto`, or no variable, is `.Auto`, in upper or lower case. Blanks
around the word are ignored, as botocore ignores them. Any other
word fails `from_env()` as `InvalidEndpointDiscovery`, a `Config` error.

What each setting does. "Must" is an operation the regional endpoint does not handle, as those of
Timestream. "Can" is one that it handles too, as the 46 of DynamoDB:

| `endpoint_discovery` | Must, with `aws.Call.Discovery` | Must, without the layer | Can, with `aws.Call.Discovery` | Can, without the layer |
|---|---|---|---|---|
| `.Auto`, the default | discovered | refused: `NoEndpointDiscovery` | the endpoint of its rules, and nothing is asked | the endpoint of its rules |
| `.Enabled` | discovered | refused: `NoEndpointDiscovery` | discovered | the endpoint of its rules: there is nobody to ask |
| `.Disabled` | refused: `EndpointDiscoveryRequired` | refused: `EndpointDiscoveryRequired` | the endpoint of its rules, and nothing is asked | the endpoint of its rules |

Under `.Disabled` an operation that must be discovered is refused when its request carries an
address too. With `endpoint_url` every call goes to that URL under every setting: nothing is asked
and nothing is refused. Give the layer and `aws.Call.Live` the same `aws.Config`.

With `.Enabled` the layer treats an operation that can be discovered as it treats one that must,
with one difference, which is botocore's:

- **A discovery that gets no answer does not fail such a call.** When `DescribeEndpoints` gets no
  answer at all, the call goes to the last address its caller had, however old, else to the
  endpoint of its rules. Only two failures count as no answer: a `Transport` error with the code
  `ConnectionError`, no connection or one that was lost, and one with the code `Timeout`.
- **Every other failure of the discovery fails the call, and is not remembered**: a discovery
  that was cancelled (`Cancelled`), an answer too large to keep (`ResponseTooLarge`), a failure
  of the CRT (`CrtFailure`), and any code a transport of your own gives. The next call asks
  again.
- **The service is then not asked again for 60 seconds** on behalf of such calls. An operation
  that must be discovered still fails when its discovery gets no answer, and asks again at once.
- **A `DescribeEndpoints` that is answered with an error fails the call**, with that error, and
  so does an answer that names no address a call may go to, as `EndpointDiscoveryFailed`. The
  next call asks again. So the credentials must be allowed to ask: for DynamoDB that is the
  permission `dynamodb:DescribeEndpoints`. A caller that may not ask fails every such call as
  `AccessDeniedException` under `.Enabled`.
- **One address serves the service**, for one caller: it is kept under the name of the service
  and the caller, not under the operation.
- **A discovered address stands in for [the endpoint of the account](#account).** A call goes to
  one or to the other, and where discovery found an address, there: under `.Required` too, and
  for a table named by an ARN of another account. The call is signed for the same region and
  name either way.

The table and the list above are this test of the generated DynamoDB client. Each `Found` is one
way of calling it, with the requests it is to send. `FoundNetFake` answers `DescribeEndpoints`
with `cell-1.ddb.us-east-1.amazonaws.com`, with an error, or not at all:

<<< @/.vitepress/excerpts/test-discovery-optional.blood

And this one, of a service declared for the test, follows a discovery that gets no answer through
the minute in which nobody asks again. `Fetch` and `Store` can be discovered, and `broken()` is a
connection that fails:

<<< @/.vitepress/excerpts/test-discovery-unanswered.blood

A [service declared by hand](#by-hand) says the same with three keys of `@aws.api(...)`:
`discovery` names the operation that is asked, `discovered` lists the operations that must go
where it says, and `discoverable` those that can. `aws.Api` has a field for each, and
`aws.Request.discovered()` and `aws.Request.discoverable()` say which a call is.

None of it has met DynamoDB: what its `DescribeEndpoints` answers was read from the model and from
what botocore 1.45.8 sends, not seen.

## When there is no endpoint {#errors}

A call the rules have no endpoint for fails before anything is sent, with an `aws.Error` of the kind
`Config`:

| Code | When |
|---|---|
| `NoEndpoint` | The rules end in an error. The message is the rule set's own: `Invalid Configuration: Missing Region`, or that a service has no FIPS endpoint in a partition. Or a service [declared without rules](#by-hand) is asked for a FIPS or a dual-stack endpoint. Also a call that [must go to the endpoint of an account](#account) and has none. The constant is `aws.rules.NO_ENDPOINT` |
| `NoEndpointDiscovery` | The operation goes to a [discovered endpoint](#discovery), and no `aws.Call.Discovery` stands in the stack. The constant is `aws.NO_DISCOVERY` |
| `EndpointDiscoveryRequired` | The operation goes to a [discovered endpoint](#discovery) and nowhere else, and `endpoint_discovery` is `.Disabled`. With the layer or without, and with an address on the request or without. The constant is `aws.DISCOVERY_REQUIRED`. New in 0.6.0 |
| `InvalidEndpoint` | The `address` of the request is not `https://` and a host name: see [Endpoint discovery](#discovery). Since 0.6.0 also a request whose `address` was discovered for another service, or whose operation has no discovered endpoint, or can have one while `endpoint_discovery` is not `.Enabled`. A [bearer token](/guide/credentials#bearer) for an address that is not HTTPS fails with this code too |
| `UnsupportedAuth` | The endpoint exists, and can only be signed in a way this client does not know. In 0.5.0 that was SigV4A and the session of S3 Express. Since 0.6.0 both are known, and what is left is a scheme of another name, and a stream of events or a presigned URL for an endpoint that is not signed with `sigv4` |
| `NoSigV4A` | The endpoint takes SigV4A alone, and the signer in the stack does not sign it: [How an endpoint is signed](#sigv4a). New in 0.6.0 |
| `NoS3ExpressSession` | The call goes to a directory bucket, and no `aws.Call.S3Express` stands in the stack. Or the `Api` of the call gives the endpoint rules a `Bucket` of its own beside the bucket of the request, and the call would be signed with a session: [Directory buckets](/guide/s3#directory-buckets). The constant is `aws.NO_S3EXPRESS_SESSION`. New in 0.6.0 |
| `InvalidBucketRegion` | The request carries a region for its bucket and is not a call of S3 to that bucket by its name, or the region is not one of the partition of the settings, or the `Api` of the call gives the endpoint rules a `Bucket` of its own, or `endpoint_url` is set: [A bucket in another region](/guide/s3#region-redirect). The constant is `aws.BUCKET_REGION_REFUSED`. New in 0.6.0 |
| `InvalidRegion` | `region_name` is not made of lower-case letters, digits and dashes, and no `endpoint_url` is set. Since 0.6.0 also when `sigv4a_signing_region_set` is not `*` or region names with commas, or the source region of a [copy from another region](/guide/calling-services#presigned-copies) is not a region name |
| `InvalidEndpointRules` | The rule set cannot be evaluated: it is not the rules language this interpreter knows. The constant is `aws.rules.INVALID_RULES` |

<<< @/../examples/guide_tests.blood#test-no-endpoint{blood}

The second half of that test is new in 0.6.0. In 0.5.0 a call to a directory bucket failed as
`UnsupportedAuth`.

## A service declared by hand {#by-hand}

`endpoint_rules` is a key of `@aws.api(...)` like the others, and it is optional. A
[service you declare yourself](/guide/handwritten-service) may leave it out and gets the regional
pattern: `https://{endpoint_prefix}.{region}.{suffix of the region's partition}`, or `endpoint_url`
when that is set. To give it rules, name a function that returns the rule set as JSON text, the way a
generated package does in its `endpoint_rules.blood`.

The pattern knows one endpoint for a region. With `use_fips` or `use_dual_stack` set, a call to a
service without rules is refused with `NoEndpoint` before anything is sent, with `endpoint_url` too.

## What it costs {#cost}

The rule set is JSON text. 0.4.0 parsed it again for every call. On a release build, asking where
one call goes took, in 0.4.0:

<table>
<thead><tr><th>Service</th><th>Size of the rule set</th><th>Time for one call</th></tr></thead>
<tbody>
<tr v-for="row in $facts.measured.endpoints.cost" :key="row.service"><td>{{ row.service }}</td><td>{{ row.kilobytes }} KB</td><td>{{ row.microseconds }} microseconds</td></tr>
</tbody>
</table>

That is little next to a request that crosses a network.

Since 0.5.0 `aws.Call.Live` parses the rule set of a service once and keeps
it for as long as the layer is provided, in an `aws.rules.Cache`. A rule set is found there by the
name of its service and by its whole text, so two services of one name do not get each other's rules.
The cache holds 64 rule sets (`aws.rules.CACHE_MOST`). One more takes the place of one that is
kept, drawn without an order, and the others stay. Only the parsed rules are kept: they are
evaluated for every call, and no resolved endpoint is remembered.

The engineer who wrote the cache measured one call before and after it, in a release build on a
sandbox with 4 CPUs. That is another machine than the one of the table above, so the two tables do
not compare:

<table>
<thead><tr><th>Service</th><th>Parsed for every call</th><th>Parsed once</th></tr></thead>
<tbody>
<tr v-for="row in $facts.measured.endpoints.cost_cached" :key="row.service"><td>{{ row.service }}</td><td>{{ row.before }} microseconds</td><td>{{ row.after }} microseconds</td></tr>
</tbody>
</table>

Those numbers are one engineer's, on one machine, before a review changed how the cache is
searched. The reviewer measured 16 to 24 microseconds for S3 from the cache on its own machine, and
the engineer who made the review's fixes 27 to 29 microseconds for a call in a test build. Take them
as an order of magnitude: tens of microseconds for S3, less for a small rule set.

The cache belongs to `aws.Call.Live`, which uses it for a call it sends and for one it
[presigns](/guide/s3#presigned). Two ways of asking go around it, and parse for every call:
`aws.Config.target`, with `aws.Config.url`, and `aws.rules.resolve` called directly. They are slower
than they were in 0.4.0: the whole document is turned into rules before one is evaluated, where
0.4.0 walked the JSON only as far as the answer. For S3 the first engineer measured
{{ $facts.measured.endpoints.cost_uncached_s3 }} microseconds on the machine of the table, and the
reviewer 524 on its own. Whoever asks more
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

Since 0.5.0 the program also runs the operation inputs of those tests
(`operationInputs`): calls as a client makes them, each of which must reach the endpoint of its test.
The models have 656, and the engineer who wrote this reports that 656 of 656 do.

[What is tested](/project/testing#endpoints) has the details, and
[Limits](/project/limits#endpoints) what the rules cannot do here yet.

## Upgrading from 0.5.0 {#upgrade-0-5-0}

One change of 0.6.0 breaks source code:

- **`aws.Request.address` is an `aws.DiscoveredAddress`, where it was a `str`.** A program that
  set `address` to a URL no longer compiles. Only `aws.Call.Discovery` builds the value, and it is
  good for the service it was discovered for alone. A program that sent a call to an address of
  its own that way sets `endpoint_url` in the `aws.Config` of a client for that address instead,
  as [Limits](/project/limits#discovery) shows it. A request that names no address needs no
  change.

And this changes for a program that changes no line:

- **`aws.Config.from_env()` reads `AWS_ENDPOINT_DISCOVERY_ENABLED`**, and the other variables of
  [the table above](#settings). A word in it that is not `true`, `false` or `auto` fails
  `from_env()` as `InvalidEndpointDiscovery`. With `true` and `aws.Call.Discovery` in the stack,
  the 46 operations of DynamoDB that can be discovered ask `DescribeEndpoints` first. With `false`,
  the Timestream operations that must be discovered are refused as `EndpointDiscoveryRequired`.
- **A discovered call that the service answers with the status 421** is sent once more to an
  address asked for anew, as one answered `InvalidEndpointException` is.
- **A Multi-Region Access Point and a directory bucket no longer fail as `UnsupportedAuth`**:
  the first fails as `NoSigV4A` with a signer that does not sign SigV4A, and the second as
  `NoS3ExpressSession` without `aws.Call.S3Express`.
- **An S3 Control call that names an ARN of another region is refused**, as `NoEndpoint`, unless
  `s3_use_arn_region` is set: see [S3 Control](#s3-control). A client of S3 Control generated
  with 0.5.0 sent such a call to the region of the ARN.

`aws.Api`, `aws.Config` and `aws.Request` have more fields, all with defaults.

## Upgrading from 0.4.0 {#upgrade}

Three things change in 0.5.0 for a program that changes no line:

- **DynamoDB, DynamoDB Streams, EventBridgeV2 and Kinesis go to another host** when the account is
  known: from the credentials, or for DynamoDB from the ARN of a table. A DynamoDB call that went to
  `dynamodb.eu-west-1.amazonaws.com` goes to `{account}.ddb.eu-west-1.amazonaws.com`. Whatever names
  the regional host, a firewall or the allow-list of a proxy, has to allow the new one. Or the program
  sets `account_id_endpoint_mode: .Disabled`, or `AWS_ACCOUNT_ID_ENDPOINT_MODE=disabled` with
  `aws.Config.from_env()`, and its calls go where 0.4.0 sent them. A program with `endpoint_url` is
  not affected. Credentials name an account only where their source does: see
  [Credentials](/guide/credentials#account).
- **The same four services cost one more credentials lookup for each call** with `aws.crt.Live`.
  `.Disabled` removes it. And a call to one of them whose credentials cannot be had fails with the
  error of the credentials before its endpoint is resolved.
- **The Timestream operations with a discovered endpoint are refused** as `NoEndpointDiscovery`
  where they were sent to the regional endpoint. Add `aws.Call.Discovery(config)` after
  `aws.Call.Live(config)`. A program that asked `DescribeEndpoints` itself and built its client with
  `endpoint_url`, as [Limits](/project/limits#discovery) shows it, goes on working unchanged.

And for code that implements or calls the runtime's own interfaces: `aws.Credentials` has a
fourth field, `account_id`, empty by default. `aws.Signer` has two more operations about the
caller, `account_id()` and `key_id()`, which answer nothing unless a signer says otherwise.
`aws.Request` has the field `address`, a `str` in 0.5.0, and `aws.Api` the fields `discovery` and `discovered`, all
with defaults. `aws.crt.Native.credentials_get` takes two more arguments and there is a new entry,
`blood_aws_credentials_identity`, so `shim.c` and `crt.blood` go together: build and install the CRT
again from the new tag.

## Reference

- [`aws.rules`](/reference/api/rules), the interpreter: `aws.rules.resolve` and the functions of the
  rules language, `aws.rules.RuleSet` and `aws.rules.Cache`.
- [`aws.Call.Discovery`](/reference/api/discovery#aws-Call-Discovery),
  [`aws.AccountIdEndpointMode`](/reference/api/config#aws-AccountIdEndpointMode) and
  [`aws.EndpointDiscovery`](/reference/api/config#aws-EndpointDiscovery).
- [`aws.Call.S3Redirect`](/reference/api/s3redirect#aws-Call-S3Redirect), the layer that follows
  a bucket to its region.
- [`aws.Config.target`](/reference/api/call#aws-Config-target), which turns a request into a URL and
  what to sign for.
- <SourceLink path="aws/rules.blood" /> and <SourceLink path="aws/partitions.blood" />, the sources.
