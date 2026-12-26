---
title: Configuration
description: aws.Config, the options of the transport, and where each of them comes from.
---

# Configuration

Two structures configure a program: `aws.Config` says which region to call, and `aws.crt.Options`
sets up the transport. Both are plain values given to a layer in `main`.

## `aws.Config`

<<< @/.vitepress/excerpts/config.blood

<!--@include: @/.vitepress/excerpts/config.md-->

`account_id_endpoint_mode`, `request_checksums` and `response_checksums` are new in 0.5.0.

<Badge type="warning" text="coming in 0.6.0" /> `endpoint_discovery` and the eight fields from `sigv4a_signing_region_set` to
`sts_regional_endpoints` are on the `main` branch, and v0.5.0 has none of them. In v0.5.0 `request_checksums` is about a body that is at hand
alone: it sends no checksum behind a body that is written piece by piece.

### From the environment

`aws.Config.from_env()` reads the region from `AWS_REGION`, else from `AWS_DEFAULT_REGION`; an
endpoint to use instead of AWS's from `AWS_ENDPOINT_URL` when that is set; and the two switches from
`AWS_USE_FIPS_ENDPOINT` and `AWS_USE_DUALSTACK_ENDPOINT`, which are on when the variable says `true`.
It also reads `AWS_ACCOUNT_ID_ENDPOINT_MODE` into
`account_id_endpoint_mode`: `preferred`, `disabled` or `required`, in upper or lower case, and
`preferred` when the variable is not set. Any other word fails with a `Config` error, code
`InvalidAccountIdEndpointMode`. [The endpoint of an account](/guide/endpoints#account) says what the
mode does.
And it reads `AWS_REQUEST_CHECKSUM_CALCULATION` into
`request_checksums` and `AWS_RESPONSE_CHECKSUM_VALIDATION` into `response_checksums`:
`when_supported` or `when_required`, in upper or lower case, and `when_supported` when the variable
is not set. Any other word fails with a `Config` error, code `InvalidChecksumSetting`, whose message
names the variable.
<Badge type="warning" text="coming in 0.6.0" /> On the `main` branch it reads seven more: `AWS_ENDPOINT_DISCOVERY_ENABLED` into
`endpoint_discovery`, `true`, `false` or `auto` in upper or lower case, `auto` when the variable
is not set, where any other word fails as `InvalidEndpointDiscovery`; `AWS_SIGV4A_SIGNING_REGION_SET` into
`sigv4a_signing_region_set`, `*` or region names with commas between them, where anything else
fails as `InvalidRegion`; the switches `AWS_S3_DISABLE_EXPRESS_SESSION_AUTH` and
`AWS_S3_DISABLE_MULTIREGION_ACCESS_POINTS`, on when the variable says `true`;
`AWS_S3_USE_ARN_REGION`, which is unset when the variable is not set, on when it says `true` and
off for any other word; and `AWS_S3_US_EAST_1_REGIONAL_ENDPOINT` and `AWS_STS_REGIONAL_ENDPOINTS`,
`regional` or `legacy` in lower case, `regional` when the variable is not set, where any other
word fails as `InvalidRegionalEndpoints`. `s3_accelerate` and `s3_addressing_style` have no
variable in the AWS SDKs, and are set in the `aws.Config` itself.

These are the variables of the AWS SDKs. With no region it fails with a `Config` error, code
`NoRegion`. It sets no `app_id`; to add one, build the value from what it read:

<<< @/../examples/guide.blood#config-env{blood}

### Written out

<<< @/../examples/guide.blood#config-explicit{blood}

### What each field does

- **`region_name`** is the region the client calls. The endpoint rule set of each service turns it
  into an address and into the region a request is signed for, which is not always the same one: IAM
  is signed for `us-east-1` from every commercial region. [Where a call goes](/guide/endpoints) has
  the whole of it.
- **`use_fips`** asks for the FIPS 140 endpoints, and **`use_dual_stack`** for the endpoints that
  answer over IPv6 as well as IPv4. A service that has no such endpoint in the region refuses the call
  before anything is sent, with a `Config` error whose code is `NoEndpoint`, and so does a service
  [declared by hand](/guide/endpoints#by-hand) without endpoint rules.
- **`endpoint_url`** replaces AWS's address for every service of the stack. It is how a program is
  pointed at an emulator. An S3 bucket then goes in the path, unless `s3_addressing_style` says
  `.Virtual`, and the request is signed for `region_name`.
- **`account_id_endpoint_mode`** says whether DynamoDB, DynamoDB Streams, EventBridgeV2 and
  Kinesis are called at [the endpoint of the account](/guide/endpoints#account) of the credentials:
  `.Preferred`, the default, `.Disabled` or `.Required`.
- **`request_checksums`** and **`response_checksums`**
  say whether a request is given a checksum of its body that nobody asked for, and whether an
  answer is asked to state one: `.WhenSupported`, the default, or `.WhenRequired`. A store that
  speaks the protocol of Amazon S3 and refuses the headers needs `.WhenRequired` in both. An
  operation that requires a checksum is sent a CRC32 under both settings.
  [Checksums](/guide/s3#checksum-settings) has the table.
- <Badge type="warning" text="coming in 0.6.0" /> **`endpoint_discovery`** says which calls the layer `aws.Call.Discovery` sends to an
  address their service's `DescribeEndpoints` returns: `.Auto`, the default, those that have
  nowhere else to go; `.Enabled`, those of Amazon DynamoDB that can go there too; `.Disabled`,
  none. Without that layer nothing is discovered, whatever the field says.
  [Where a model allows it](/guide/endpoints#discovery-settings) has the table.
- <Badge type="warning" text="coming in 0.6.0" /> **`sigv4a_signing_region_set`** names the regions a
  [Signature Version 4A](/guide/endpoints#sigv4a) holds in, for the few endpoints that take that
  signature. Empty, such an endpoint is signed for the regions its rules name.
- <Badge type="warning" text="coming in 0.6.0" /> **`s3_disable_express_session_auth`** signs the calls to a
  [directory bucket](/guide/s3#directory-buckets) with the caller's own credentials.
- <Badge type="warning" text="coming in 0.6.0" /> **`s3_accelerate`**, **`s3_addressing_style`**, **`s3_use_arn_region`**,
  **`s3_disable_multiregion_access_points`** and **`s3_us_east_1_regional_endpoint`** say where a
  call to Amazon S3 goes: [The settings of S3](/guide/endpoints#s3-settings).
- <Badge type="warning" text="coming in 0.6.0" /> **`sts_regional_endpoints`** says whether STS is called in the region or at
  `sts.amazonaws.com`: [STS](/guide/endpoints#sts-settings).
- **`app_id`** is added to the `user-agent` header, which is otherwise
  `blood-aws/{{ $facts.library_version }}`. With `app_id: "tests"` the header is
  `blood-aws/{{ $facts.library_version }} app/tests`.

One `aws.Call.Live(config)` serves every client provided after it, so one `provide` block calls one
region. A program that calls two regions has two blocks, each with its own stack.

## `aws.crt.Options`

The options of the layer that does HTTP, TLS, signing and credentials with the AWS Common Runtime:

<<< @/.vitepress/excerpts/crt-options.blood

<!--@include: @/.vitepress/excerpts/crt-options.md-->

A structure literal names only what differs from the defaults: `aws.crt.Options { ca_file: "ca.pem" }`
keeps every other default, as the [second stack of the wiring page](/guide/wiring#your-own-keys-another-endpoint) does.
A `0` for one of the three timeouts or for `max_connections` means the default too.

### Timeouts

`connect_timeout_ms` bounds opening a connection, and then the TLS handshake once more.
`request_timeout_ms` bounds one whole exchange, from taking a connection out of the pool to the last
byte of the body, so it also covers the wait for a free connection when all `max_connections` of an
endpoint are busy. Of an answer that is [read as it arrives](/guide/streams#waiting) it bounds the
time to the first byte of the body, and then each wait for more. Of a request body that is
[written piece by piece](/guide/streams#upload-waiting) it bounds each wait as well, and starts
again with every piece that is handed over. `credentials_timeout_ms` bounds the resolution of
credentials.

Free connections go to the calls that wait for one in the order they asked. One wait lasts
{{ $n($facts.shim.acquire_wait_seconds) }} seconds at most: a call with a longer `request_timeout_ms`
then asks again, behind the calls that came after it.

An exchange that runs out of time fails with a `Transport` error, code `Timeout`, and a connection
that cannot be opened with a `Transport` error, code `ConnectionError`:
[`aws.Call.Retry`](/guide/retries-logging) sends both again. Credentials that are not resolved in time
fail with a `Credentials` error, code `NoCredentials`, which it does not send again.

A TLS handshake that fails is reported 10 to 30 seconds late, whatever these say: see
[The C shim](/reference/shim#tls-failure).

### Trust

The system's trust store is used unless `ca_file` names a PEM bundle, which then replaces it.
`aws.crt.Options.from_env()` takes that bundle from `AWS_CA_BUNDLE`. TLS 1.2 is the oldest version
spoken with an endpoint.

With no `ca_file`, the certificates that `SSL_CERT_FILE` and `SSL_CERT_DIR` name are trusted as well:
AWS-LC, the cryptography library underneath, reads those two variables. A machine with no CA
certificates at all, such as a bare container image, cannot start the layer without a `ca_file`.

### Proxies {#proxies}

Unless `proxy_from_env` is `false`, a request goes through the proxy the environment names:
`https_proxy` or `HTTPS_PROXY` for an `https` endpoint, `http_proxy` or `HTTP_PROXY` for an `http`
one, unless `no_proxy` or `NO_PROXY` lists the host. When both spellings of a name are set, the one in
small letters wins.

- **Write the port.** A proxy URL is `http://host:port`. One without a port fails every call that
  would go through it with a `Config` error, code `InvalidRequest`, whose message says so.
- **The credential chain follows them too.** What the chain fetches itself, from the instance metadata
  service, a container endpoint or STS, goes through the same proxy. On a machine with a proxy
  variable, list the metadata addresses in `NO_PROXY`: `169.254.169.254` for an instance,
  `169.254.170.2` for a container of ECS and `169.254.170.23` for EKS Pod Identity. Where they are
  reached over IP version 6 they are `fd00:ec2::254` and `fd00:ec2::23`, written in that list without
  brackets.
- **An `https://` proxy is verified against the system's trust store,** not against `ca_file`. The
  connection to the proxy itself takes the CRT's defaults, which go down to TLS 1.0: the floor of 1.2
  is the endpoint's, behind it.
- **`AWS_PROXY_NO_VERIFY_PEER` stops the layer from starting.** With that variable set, to any value,
  the CRT does not verify the certificate of an `https://` proxy. So that nothing here talks to a peer
  it has not verified, the layer fails with a `Config` error, code `CrtStartFailed`, until the variable
  is unset or `proxy_from_env` is `false`. That is looked at when the layer starts. The CRT reads the
  variable each time it connects through such a proxy, so a program that sets it later, in its own
  process, switches the verification off from then on.
- **A proxy for `http` endpoints is asked for a whole URL,** and the CRT cannot write every one. A
  path or query whose first colon is followed by a slash, as in `?next=http://...`, is refused with a
  `Config` error, code `InvalidRequest`, and so is a host that is an address of IP version 6. Written
  as `%3A`, the colon passes. The generated clients encode it themselves, so this is about requests
  built by hand: see [Limits](/project/limits#proxies).

## Retries

The retry policy is a value too, given to `aws.Call.Retry`:

<!--@include: @/.vitepress/excerpts/retry-policy.md-->

See [Retries, logging, your own layer](/guide/retries-logging). Two more retry layers, new in
0.5.0, take an `aws.RetryStrategy`:
[The retry strategies of the SDKs](/guide/retries-logging#sdk-strategies).

## Every variable in one place

[Environment variables](/reference/environment) lists each variable that the library, the AWS Common
Runtime and the scripts read.
