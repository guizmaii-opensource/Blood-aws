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

`aws.Config.from_env()` reads the region from `AWS_REGION`, else from `AWS_DEFAULT_REGION`, and an
endpoint to use instead of AWS's from `AWS_ENDPOINT_URL` when that is set. With no region it fails
with a `Config` error, code `NoRegion`. It sets no `app_id`; to add one, build the value from what it
read:

<<< @/../examples/guide.blood#config-env{blood}

### Written out

<<< @/../examples/guide.blood#config-explicit{blood}

### What each field does

- **`region_name`** is the region a call is signed for, and decides where it goes. How the address of
  a service is worked out, and what is not supported there, is described in one place:
  [Limits: endpoints](/project/limits#endpoints).
- **`endpoint_url`** replaces that address for every service of the stack. It is how a program is
  pointed at an emulator.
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
  exchange, `credentials_timeout_ms` the resolution of credentials. A call that runs out of time fails
  with a `Transport` error, code `Timeout`, which [`aws.Call.Retry`](/guide/retries-logging) sends
  again.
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
