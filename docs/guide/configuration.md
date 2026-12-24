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

- **Timeouts.** `connect_timeout_ms` bounds opening a connection, `request_timeout_ms` one whole
  exchange, `credentials_timeout_ms` the resolution of credentials. An exchange that runs out of time
  fails with a `Transport` error, code `Timeout`, and a connection that is not opened in time with a
  `Transport` error, code `ConnectionError`: [`aws.Call.Retry`](/guide/retries-logging) sends both
  again. Credentials that are not resolved in time fail with a `Credentials` error, code
  `NoCredentials`, which it does not send again.
- **Proxies.** `HTTPS_PROXY`, `HTTP_PROXY` and `NO_PROXY` are honoured unless `proxy_from_env` is
  `false`.
- **Trust.** The system's trust store is used unless `ca_file` names a PEM bundle, which then replaces
  it. `aws.crt.Options.from_env()` takes that bundle from `AWS_CA_BUNDLE`.

A structure literal names only what differs from the defaults: `aws.crt.Options { ca_file: "ca.pem" }`
keeps every other default, as the [second stack of the wiring page](/guide/wiring#your-own-keys-another-endpoint) does.

## Retries

The retry policy is a value too, given to `aws.Call.Retry`:

<!--@include: @/.vitepress/excerpts/retry-policy.md-->

See [Retries, logging, your own layer](/guide/retries-logging).

## Every variable in one place

[Environment variables](/reference/environment) lists each variable that the library, the AWS Common
Runtime and the scripts read.
