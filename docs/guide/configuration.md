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

### From the environment

`aws.Config.from_env()` reads the region from `AWS_REGION`, else from `AWS_DEFAULT_REGION`; an
endpoint to use instead of AWS's from `AWS_ENDPOINT_URL` when that is set; and the two switches from
`AWS_USE_FIPS_ENDPOINT` and `AWS_USE_DUALSTACK_ENDPOINT`, which are on when the variable says `true`.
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
  pointed at an emulator. An S3 bucket then goes in the path, and the request is signed for
  `region_name`.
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
endpoint are busy. `credentials_timeout_ms` bounds the resolution of credentials.

An exchange that runs out of time fails with a `Transport` error, code `Timeout`, and a connection
that cannot be opened with a `Transport` error, code `ConnectionError`:
[`aws.Call.Retry`](/guide/retries-logging) sends both again. Credentials that are not resolved in time
fail with a `Credentials` error, code `NoCredentials`, which it does not send again.

A TLS handshake that fails is reported 10 to 30 seconds late, whatever these say: see
[The C shim](/reference/shim#tls-failure).

### Trust

The system's trust store is used unless `ca_file` names a PEM bundle, which then replaces it.
`aws.crt.Options.from_env()` takes that bundle from `AWS_CA_BUNDLE`. TLS 1.2 is the oldest version
spoken.

With no `ca_file`, the certificates that `SSL_CERT_FILE` and `SSL_CERT_DIR` name are trusted as well:
AWS-LC, the cryptography library underneath, reads those two variables. A machine with no CA
certificates at all, such as a bare container image, cannot start the layer without a `ca_file`.

### Proxies {#proxies}

Unless `proxy_from_env` is `false`, a request goes through the proxy the environment names:
`https_proxy` or `HTTPS_PROXY` for an `https` endpoint, `http_proxy` or `HTTP_PROXY` for an `http`
one, unless `no_proxy` or `NO_PROXY` lists the host. When both spellings of a name are set, the one in
small letters wins.

- **Write the port.** A proxy URL is `http://host:port`. One without a port fails every call with a
  `Config` error, code `InvalidRequest`, whose message says so.
- **The credential chain follows them too.** What the chain fetches itself, from the instance metadata
  service, a container endpoint or STS, goes through the same proxy. On a machine with a proxy
  variable, list the two metadata addresses in `NO_PROXY`: `169.254.169.254` and `169.254.170.2`.
- **An `https://` proxy is verified against the system's trust store,** not against `ca_file`.
- **`AWS_PROXY_NO_VERIFY_PEER` stops the layer from starting.** With that variable set, to any value,
  the CRT does not verify the certificate of an `https://` proxy. Nothing here talks to a peer it has
  not verified, so the layer fails with a `Config` error, code `CrtStartFailed`, until the variable is
  unset or `proxy_from_env` is `false`.

## Retries

The retry policy is a value too, given to `aws.Call.Retry`:

<!--@include: @/.vitepress/excerpts/retry-policy.md-->

See [Retries, logging, your own layer](/guide/retries-logging).

## Every variable in one place

[Environment variables](/reference/environment) lists each variable that the library, the AWS Common
Runtime and the scripts read.
