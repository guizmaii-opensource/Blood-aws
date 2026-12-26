---
title: Credentials
description: The default credential chain, SSO and login profiles, static keys, a provider of your own, operations sent without a signature and services that take a bearer token.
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
- <Badge type="warning" text="coming in 0.6.0" /> a profile that signs in through [IAM Identity Center or `aws login`](#sso), which v0.5.0 does
  not read;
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

### IAM Identity Center (SSO) and `aws login` profiles {#sso}

<Badge type="warning" text="coming in 0.6.0" /> Not in v0.5.0: see [With v0.5.0](#sso-v050) for what works there.

A profile that signs in through IAM Identity Center, or through `aws login`, gives credentials
through `aws.crt.Live` like any other profile. Nothing changes in the program. The profile is the
one `AWS_PROFILE` names, or `default`:

```ini
[profile dev]
sso_session = my-sso
sso_account_id = 111122223333
sso_role_name = Reader
region = eu-west-1

[sso-session my-sso]
sso_region = us-east-1
sso_start_url = https://example.awsapps.com/start
```

Sign in once with `aws sso login --profile dev`, or with `aws login` for a profile that has a
`login_session`. The program then reads what the AWS CLI cached.

**What decides.** aws-c-auth {{ $facts.crt.find((l) => l.name === 'aws-c-auth').tag }} has a
provider for each kind of session, and its profile provider does not reach them. The shim reads the
profile and builds the chain for it, in the order botocore and the AWS CLI read a profile:

| The profile has | Where the credentials come from |
|---|---|
| keys in the environment, whatever the profile says | The environment, as in the default chain |
| `role_arn` | The CRT's default chain, which assumes the role. See [what is not supported](#sso-not-supported) |
| `sso_account_id` or `sso_role_name` | IAM Identity Center, also when the profile has static keys beside them, in either file |
| `login_session`, and no `aws_access_key_id` in the credentials file | The session of `aws login`, also when the config file has static keys for the profile |
| `login_session`, and an `aws_access_key_id` in the credentials file | Those keys |
| none of these | The CRT's default chain, as before |

`AWS_WEB_IDENTITY_TOKEN_FILE` with `AWS_ROLE_ARN` in the environment comes before the session of a
profile: such a program gets the default chain.

For a profile that signs in through a session, the chain is the environment and then that session,
and nothing after it. A session that gives no credentials fails the call. The instance metadata
service is not asked instead, which on a laptop would be a wait of seconds for an answer that says
nothing of the session. The credentials are kept until they are about to expire, and for fifteen
minutes at most, as the default chain keeps its own.

**Renewal.** The access token of an IAM Identity Center session lasts some hours. `aws sso login`
leaves a refresh token beside it for a session declared with `sso_session`, and the shim renews with
it, as the AWS SDKs do:

- A token that has expired is renewed before credentials are asked for again: `CreateToken` of SSO
  OIDC, with the refresh token. The new token is written back to the cache file, where the AWS CLI
  and the other SDKs find it.
- One caller renews at a time, and the others wait for it. After an attempt none is made for a
  minute, whatever came of it.
- The cache file is read again when it was written again, by a login or by the AWS CLI, so a login
  in another terminal is seen by the next call.
- A login that another program finishes while a renewal is under way is not written over.
- A cache directory that cannot be written does not cost the token: it is kept in memory and used
  until it expires. Credentials cannot be had with it, since the CRT's provider reads the file, and
  the error says so.
- A profile of the older form, with `sso_start_url` and `sso_region` of its own and no
  `sso_session`, gives credentials while its token holds. It has no refresh token.

An `aws login` session is renewed by the CRT's provider, which writes the refresh token it gets
back to its cache.

**What you see when a session has ended.** The call fails with a `Credentials` error, code
`NoCredentials`, which no retry layer sends again. The message names the command to run:

```text
the token of the IAM Identity Center session `my-sso` (profile `dev`) expired at 2026-12-26T09:00:00Z: run `aws sso login --profile dev`
the token of the IAM Identity Center session `my-sso` (profile `dev`) is not in the cache: run `aws sso login --profile dev`
the token of the IAM Identity Center session `my-sso` (profile `dev`) expired at 2026-12-26T09:00:00Z, and could not be renewed: the registration of its client has expired too: run `aws sso login --profile dev`
IAM Identity Center gave no credentials for the role of the profile (sso_account_id, sso_role_name): ...
the `aws login` session of the profile (login_session) gave no credentials: ...
```

The first three say that the session is over. The fourth comes when the token holds and IAM
Identity Center still gives no credentials: the rest of the message is the CRT's reason, the network
or a role the session may not take. No message holds a token, a refresh token or a client secret.

**Files and hosts.** This is new for a program that had neither:

| What | Read | Written | Called |
|---|---|---|---|
| IAM Identity Center credentials | `~/.aws/config`, `~/.aws/sso/cache/<SHA-1 of the session name>.json` | | `portal.sso.<sso_region>.amazonaws.com`, `GetRoleCredentials` |
| Renewal of the token | the same cache file | the same cache file | `oidc.<sso_region>.amazonaws.com`, `CreateToken`, not signed |
| `aws login` credentials | `~/.aws/config`, `~/.aws/login/cache` | `~/.aws/login/cache` | `<region>.signin.aws.amazon.com`, `CreateOAuth2Token` |

The first two host names end as the partition of the region does, `amazonaws.com.cn` in China for
one. A profile of the older form has its cache file named after the SHA-1 of its start URL. All
three calls go through the [proxy the environment names](/guide/configuration#proxies).
`AWS_ENDPOINT_URL_SSO_OIDC` moves the address of SSO OIDC, as it does for the AWS SDKs. It has to be
an `https` URL, or an address of this machine, because a client secret and a refresh token are sent
there. `AWS_ENDPOINT_URL` and the `endpoint_url` of a profile are not read for it.

#### What is not supported {#sso-not-supported}

- **`role_arn` over a `source_profile` that is an SSO profile.** The role is assumed by the CRT's
  profile provider, which takes such a source for a profile without keys: the call fails with
  `NoCredentials`, and neither IAM Identity Center nor STS is asked. The AWS CLI signs in to the
  source profile and assumes the role with what it gets. Use the profile of the session itself, or
  the [export below](#sso-v050).
- **Signing in.** Nothing here opens a browser: `aws sso login` and `aws login` do that.

#### What has been tested, and what has not {#sso-tested}

The checks of the shim and the tests of `aws.crt` play SSO OIDC themselves, on this machine, and
watch what a profile asks for through a proxy of their own. They cover: reading the cached token,
renewing an expired one and writing it back, every rule of renewal above, each message above, the
order in a profile, and which host each kind of profile connects to. They do not cover a success of
`GetRoleCredentials` or of `aws login`: the checks see the connection to `portal.sso` and to
`signin` set out and refuse it. Whether credentials come back from either service has not been
seen, from AWS or from an emulator.

#### With v0.5.0 {#sso-v050}

SSO and login profiles are not in the chain of v0.5.0. There, let the AWS CLI resolve the session
and hand its credentials over through the environment:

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

### A token that is asked for {#token-provider}

<Badge type="warning" text="coming in 0.6.0" /> Not in v0.5.0, where `aws.Call.Bearer` and a token the program finds itself are all there is.

`aws.Call.Bearer` sends the token it was given for as long as it is provided. A token that expires
needs a source that is asked at each call, and that is `aws.TokenProvider`:

<<< @/.vitepress/excerpts/token-provider.blood

The layer `aws.Call.Bearer.WithProvider(signing_name)` is `aws.Call.Bearer` with such a source. Each
call of the service gets the token `aws.TokenProvider.token()` gives at that moment. Provide it
after `aws.Call.Live` and after the provider:

```blood
provide {
    aws.crt.Native,
    aws.crt.Live(options),
    aws.Call.Live(config),
    aws.Call.Bearer.WithProvider("codecatalyst"),
    aws.codecatalyst.CodeCatalyst.Live,
} { ... }
```

- **`aws.crt.Live` is a token provider.** It provides the access token of the IAM Identity Center
  session the profile names with `sso_session`, from the cache of `aws sso login`. That is the token
  the services above take.
- **It is renewed before it expires.** A token within fifteen minutes of its end is renewed with
  the refresh token of the session and written back to the cache, once a minute at most. While the
  token still holds, a call waits for that for five seconds at most and never fails of it: it is
  sent with the token it has.
- **A token that has expired and cannot be renewed fails the call** as `NoToken`, a `Credentials`
  error, with a message that says to run `aws sso login`. So does a profile that names no
  `sso_session`: the older form of an SSO profile has credentials and no bearer token. Nothing is
  sent.
- **Asking for an expired token blocks a worker**, like a lookup of credentials, for
  `credentials_timeout_ms` of [`aws.crt.Options`](/guide/configuration#aws-crt-options) at most.
- **A provider of your own** is a layer with one operation, `token()`. `aws.TokenProvider.Static`
  serves a fixed one. A provider that has no token fails the call with its own error.
- **`AWS_BEARER_TOKEN_BEDROCK` is as it was.** `aws.bearer_token_from_env` and `aws.Call.Bearer`
  are unchanged, and the token of an API key is not renewed by anything.
- **The rules of `aws.Call.Bearer` hold**: one layer for each service, and HTTPS only.

The runtime's own test, in the package `aws`, where the names are written without their `aws.`:

<<< @/.vitepress/excerpts/test-bearer-provider.blood

No token from a real IAM Identity Center session has been sent to a service.

## Against an emulator

AWS Emulator makes an access key for each run and writes it to a shared credentials file. The examples
read it through the default chain, with `AWS_SHARED_CREDENTIALS_FILE` and `AWS_CONFIG_FILE` pointing at
the emulator's files: see <SourceLink path="scripts/integration.sh" />.

## What is not there

<Badge type="warning" text="coming in 0.6.0" /> This list is that of the `main` branch. v0.5.0 also lacks SSO and login profiles in the default
chain, a bearer token that is renewed, and SigV4A, which it refuses as `UnsupportedAuth`.

- **A role assumed over an SSO profile**: `role_arn` with a `source_profile` that signs in through
  IAM Identity Center. See [above](#sso-not-supported).
- **Signing in.** `aws sso login` and `aws login` open the browser, and the program reads what they
  cached.
- **A bearer token for a profile without `sso_session`**, and a renewal of the token of an API key.
- **SigV4A with `aws.Signer.SigV4`.** The signature for more than one region is made by the layers
  of `aws.crt` alone: see [Where a call goes](/guide/endpoints#sigv4a).

See [Limits](/project/limits).
