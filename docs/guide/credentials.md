---
title: Credentials
description: The default credential chain, static keys, a provider of your own, the workaround for SSO profiles, operations sent without a signature and services that take a bearer token.
---

# Credentials

Almost every request is signed with Signature Version 4, so a stack needs something that provides
`aws.CredentialsProvider`. There are two ready-made answers, and the service is small enough to write
a third. The exceptions come last: the operations [sent without a signature](#unsigned), and the
services that take [a bearer token](#bearer).

<<< @/.vitepress/excerpts/credentials.blood

## The default chain

`aws.crt.Live(options)` provides credentials from the default provider chain of the AWS Common
Runtime. It looks at:

- the environment: `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY` and, for temporary credentials,
  `AWS_SESSION_TOKEN`. The account that `AWS_ACCOUNT_ID`
  names is taken with them: [The account of the credentials](#account);
- a profile in `~/.aws`: static keys, `role_arn`, `credential_process`;
- a web identity token;
- a container role, or the role of the instance.

Nothing in the program names a source. The same binary runs on a laptop with a profile and in a
container with a role.

Resolution is bounded by `credentials_timeout_ms` of [`aws.crt.Options`](/guide/configuration#aws-crt-options),
because it may have to ask a metadata service or STS. When the chain finds nothing, or does not answer
in time, a call fails with a `Credentials` error, code `NoCredentials`, which
[`aws.Call.Retry`](/guide/retries-logging) does not send again.

What the chain fetches goes through the [proxy the environment names](/guide/configuration#proxies),
like every other request. On a machine that sets a proxy variable, keep the metadata addresses out of
it with `NO_PROXY=169.254.169.254,169.254.170.2,169.254.170.23`, or the role of an instance, of a
container or of a pod is asked for through the proxy. The three are the instance metadata service, the
container credentials of ECS and EKS Pod Identity; [Proxies](/guide/configuration#proxies) has their
addresses of IP version 6.

### IAM Identity Center (SSO) profiles {#sso}

SSO profiles are not in that chain as of aws-c-auth {{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }},
the version this project builds. With one, let the AWS CLI resolve the session and hand its
credentials over through the environment:

```sh
eval "$(aws configure export-credentials --profile my-sso-profile --format env)"
```

The credentials are temporary: run it again when they expire.

## Keys the program holds

To decide the keys yourself, provide `aws.CredentialsProvider.Static` and use
`aws.crt.Live.WithProvider`, which provides the transport and the signer and takes credentials from
the layer before it:

<<< @/../examples/guide.blood#wiring-static{blood}

`aws.Credentials` is a plain structure:

<!--@include: @/.vitepress/excerpts/credentials.md-->

`aws.Credentials.from_env()` reads `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY` and
`AWS_SESSION_TOKEN` itself, and fails with `NoCredentials` when the first two are not both set. It
reads `AWS_ACCOUNT_ID` as well, into `account_id`:

<<< @/../examples/guide.blood#creds-env{blood}

### The account of the credentials {#account}

*New in 0.5.0. In 0.4.0 `aws.Credentials` had three fields and no account.*

`account_id` is the account the credentials belong to, twelve digits, or empty when their source
does not say. It is not sent and not signed. It is there for the four services that have
[an endpoint for each account](/guide/endpoints#account): `aws.Call.Live` asks the signer for it
with `aws.Signer.account_id()`, and the rules of the service put it in the host name.

| Layer | Where `account_id()` gets the account |
|---|---|
| `aws.crt.Live` | From the credentials of the default chain, through the CRT's `aws_credentials_get_account_id`. It resolves the credentials to ask, so a call to one of the four services resolves them twice. Only the access key id and the account are read for it: the secret key stays in the CRT. An account longer than the binding has room for reads as empty |
| `aws.crt.Live.WithProvider`, `aws.Signer.SigV4` | From `aws.CredentialsProvider.credentials()`: the `account_id` of the credentials your provider returns |
| A signer of your own | Nothing, unless it implements `account_id()`: the operation has a default that answers the empty string |

A provider that knows the account sets the field, and one that leaves it empty keeps the calls on the
regional endpoints. So does `account_id_endpoint_mode: .Disabled` of `aws.Config`, which also keeps
`aws.Call.Live` from asking. With `endpoint_url` set nobody is asked either.

Credentials that cannot be had fail a call to one of the four services where the account is asked
for, with their own error, in every mode but `.Disabled`: the call could not be signed without
them either.

The same layers answer `aws.Signer.key_id()`, the access key id the signer signs with, which is no
secret. [`aws.Call.Discovery`](/guide/endpoints#discovery) keeps a discovered address for the
caller it names.

Of the default chain, one source has been seen to name an account: the environment, with
`AWS_ACCOUNT_ID`, in the checks of the shim. Whether a profile, an assumed role or a metadata service
hands one through is not tested here.

::: warning Keep keys out of the source
A literal key in a program ends up in its repository and in its binary. Read keys from the
environment or from a file the program is given, and prefer temporary credentials.
:::

## A provider of your own

`aws.CredentialsProvider` has one operation, `credentials()`. A layer that provides it can read a
vault, call a company's token service, or cache: `aws.CredentialsProvider.Static` above is the whole
pattern, in three lines. Put your layer where `Static` stands in the stack, followed by
`aws.crt.Live.WithProvider`.

The signer asks the provider every time it signs, so a provider that fetches temporary credentials
should keep them until they are about to expire.

## Asking who signs

Whatever provides the service can be asked for the credentials it resolves:

<<< @/../examples/guide.blood#creds-ask{blood}

To ask AWS who the credentials belong to, call STS `GetCallerIdentity`, as
<SourceLink path="examples/iam.blood" /> does.

## Operations without a signature {#unsigned}

Some operations are called before there is anything to sign with: trading the token of an identity
provider for credentials, signing a user in. The models say which. The generator passes it on, as
`auth: "none"` on the operation:

<<< @/.vitepress/excerpts/unsigned-operation.blood

`aws.Call.Live` sends such a request as it is, and does not ask the signer. Nothing changes in the
code that calls it:

<<< @/../examples/guide_tests.blood#test-unsigned{blood}

`Signpost` is the recording signer and transport of [Where a call goes](/guide/endpoints#tested).
In the generated clients, {{ $n($t.unsigned_operations) }} operations of
{{ $word($t.services_with_unsigned) }} services are sent this way:

<ul>
  <li v-for="s in $facts.coverage.auth.unsigned" :key="s.model">{{ s.title }}: {{ $n(s.operations) }} {{ s.operations === 1 ? 'operation' : 'operations' }}</li>
</ul>

## A bearer token {#bearer}

A service can take a token in the `Authorization` header instead of a signature. The generator
declares such a service with `auth: "bearer"`, and today writes that for:

<ul>
  <li v-for="s in $facts.coverage.auth.bearer" :key="s.model">{{ s.title }}</li>
</ul>

The layer `aws.Call.Bearer(signing_name, token)` gives the calls of one service their token. Provide it
after `aws.Call.Live`. The test below declares a service by hand the way the generator declares those:

<<< @/../examples/guide_tests.blood#test-bearer{blood}

- **One layer for each service.** The layer names a service by the name it signs as,
  `{Service}.api().signing_name`. Every other request passes untouched, so one scope can hold clients
  that sign and clients that take a token, and no token goes to a service it is not for.
- **Services that take either.** A service that takes a signature or a token, as Amazon Bedrock does
  with its API keys, is signed unless an `aws.Call.Bearer` names it.
- **Where the token comes from** is the program's business. `aws.bearer_token_from_env("bedrock")`
  reads `AWS_BEARER_TOKEN_BEDROCK`, the variable the AWS SDKs read: the name the service signs as, in
  capitals, with `_` for every `-` and space.
- **What is refused.** A call to such a service without a token fails with a `Credentials` error, code
  `NoToken`. A token is only sent over HTTPS: to any other address the call fails with a `Config`
  error, code `InvalidEndpoint`. Nothing is sent in either case.

## Against an emulator

AWS Emulator makes an access key for each run and writes it to a shared credentials file. The examples
read it through the default chain, with `AWS_SHARED_CREDENTIALS_FILE` and `AWS_CONFIG_FILE` pointing at
the emulator's files: see <SourceLink path="scripts/integration.sh" />.

## What is not there

- **SSO and login profiles** in the default chain: see the workaround above.
- **Finding and refreshing a bearer token.** `aws.Call.Bearer` sends the token it is given, as it is,
  for as long as it is provided. Nothing reads one from an IAM Identity Center session.
- **SigV4A**, the signature for more than one region. An endpoint that accepts nothing else is
  refused before anything is sent: see [Limits: only SigV4](/project/limits#sigv4).

See [Limits](/project/limits).
