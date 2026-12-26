---
title: Environment variables
description: Every environment variable the library, the AWS Common Runtime, the examples, the scripts and this website read.
---

# Environment variables

## Read by the library

| Variable | Read by | Meaning |
|---|---|---|
| `AWS_REGION` | `aws.Config.from_env()` | The region to call |
| `AWS_DEFAULT_REGION` | `aws.Config.from_env()` | The region, when `AWS_REGION` is not set |
| `AWS_ENDPOINT_URL` | `aws.Config.from_env()` | An address that replaces AWS's for every service: see [Where a call goes](/guide/endpoints#settings) |
| `AWS_USE_FIPS_ENDPOINT` | `aws.Config.from_env()` | `true`, in upper or lower case, to call the FIPS 140 endpoints |
| `AWS_USE_DUALSTACK_ENDPOINT` | `aws.Config.from_env()` | `true`, in upper or lower case, to call the endpoints that answer over IPv6 as well as IPv4 |
| `AWS_ACCOUNT_ID_ENDPOINT_MODE` | `aws.Config.from_env()` | `preferred`, `disabled` or `required`, in upper or lower case; `preferred` when it is not set. Whether a service with [an endpoint for each account](/guide/endpoints#account) is called there. Any other word fails `from_env()` as `InvalidAccountIdEndpointMode`. New in 0.5.0 |
| `AWS_REQUEST_CHECKSUM_CALCULATION` | `aws.Config.from_env()` | `when_supported` or `when_required`, in upper or lower case; `when_supported` when it is not set. `when_required` sends no [checksum that nobody asked for](/guide/s3#checksum-settings). Any other word fails `from_env()` as `InvalidChecksumSetting`. New in 0.5.0 |
| `AWS_RESPONSE_CHECKSUM_VALIDATION` | `aws.Config.from_env()` | `when_supported` or `when_required`, in upper or lower case; `when_supported` when it is not set. `when_required` asks for no checksum of an answer. Any other word fails `from_env()` as `InvalidChecksumSetting`. New in 0.5.0 |
| `AWS_ENDPOINT_DISCOVERY_ENABLED` | `aws.Config.from_env()` | `true`, `false` or `auto`, in upper or lower case, with or without blanks around the word; `auto` when it is not set. `true` has `aws.Call.Discovery` look up an address for the operations of Amazon DynamoDB that can go to one, and `false` refuses an operation that has nowhere else to go: [Endpoint discovery](/guide/endpoints#discovery-settings). Any other word fails `from_env()` as `InvalidEndpointDiscovery`. New in 0.6.0 |
| `AWS_SIGV4A_SIGNING_REGION_SET` | `aws.Config.from_env()` | The regions a [Signature Version 4A](/guide/endpoints#sigv4a) holds in: `*`, or region names with commas between them and no spaces. Anything else fails `from_env()` as `InvalidRegion`. New in 0.6.0 |
| `AWS_S3_DISABLE_EXPRESS_SESSION_AUTH` | `aws.Config.from_env()` | `true`, in upper or lower case, to sign the calls to a [directory bucket](/guide/s3#directory-buckets) with the caller's own credentials. New in 0.6.0 |
| `AWS_S3_USE_ARN_REGION` | `aws.Config.from_env()` | `true`, in upper or lower case, to follow an S3 ARN of another region there, for S3 and S3 Control both; any other word to refuse such a call. Not set, S3 follows and S3 Control refuses: [The settings of S3](/guide/endpoints#s3-settings). New in 0.6.0 |
| `AWS_S3_DISABLE_MULTIREGION_ACCESS_POINTS` | `aws.Config.from_env()` | `true`, in upper or lower case, to refuse a call that names a Multi-Region Access Point. New in 0.6.0 |
| `AWS_S3_US_EAST_1_REGIONAL_ENDPOINT` | `aws.Config.from_env()` | `regional` or `legacy`, in lower case; `regional` when it is not set. `legacy` calls `s3.amazonaws.com` under `us-east-1`. Any other word fails `from_env()` as `InvalidRegionalEndpoints`. New in 0.6.0 |
| `AWS_STS_REGIONAL_ENDPOINTS` | `aws.Config.from_env()` | `regional` or `legacy`, in lower case; `regional` when it is not set. `legacy` calls `sts.amazonaws.com` from the regions that were served there: [STS](/guide/endpoints#sts-settings). Any other word fails `from_env()` as `InvalidRegionalEndpoints`. New in 0.6.0 |
| `AWS_CA_BUNDLE` | `aws.crt.Options.from_env()` | A PEM bundle that replaces the system's trust store |
| `AWS_ACCESS_KEY_ID` | `aws.Credentials.from_env()` | The access key |
| `AWS_SECRET_ACCESS_KEY` | `aws.Credentials.from_env()` | The secret key |
| `AWS_SESSION_TOKEN` | `aws.Credentials.from_env()` | The session token of temporary credentials |
| `AWS_ACCOUNT_ID` | `aws.Credentials.from_env()` | [The account of the credentials](/guide/credentials#account), twelve digits. New in 0.5.0 |
| `AWS_BEARER_TOKEN_` and the name a service signs as, such as `AWS_BEARER_TOKEN_BEDROCK` | `aws.bearer_token_from_env(name)` | The [bearer token](/guide/credentials#bearer) of that service. The name is in capitals, with `_` for every `-` and space |

Nothing is read behind your back: each variable is read by the function named next to it, and a
program that builds its `aws.Config` and its `aws.crt.Options` itself reads none of them. In a test,
`std.sys.Env.Test` stands in for the environment: see
[Testing your code](/guide/testing#the-environment).

## Read by the AWS Common Runtime

The layers of `aws.crt` use three parts of the CRT that read the environment themselves.

**Proxies.** Unless `proxy_from_env` of [`aws.crt.Options`](/guide/configuration#proxies) is `false`:

| Variable | Meaning |
|---|---|
| `https_proxy`, `HTTPS_PROXY` | The proxy for an `https` endpoint, as `http://host:port`. The name in small letters wins |
| `http_proxy`, `HTTP_PROXY` | The proxy for an `http` endpoint |
| `no_proxy`, `NO_PROXY` | Hosts that are reached without a proxy, separated by commas. A domain covers its subdomains, an address can be a network such as `169.254.0.0/16`, an address of IP version 6 is written without brackets, and `*` is every host |
| `AWS_PROXY_NO_VERIFY_PEER` | Set to anything, it makes the CRT stop verifying an `https://` proxy. The layer refuses to start while it is set; the CRT reads it again at each connection through such a proxy |

**Trust.** When `ca_file` of `aws.crt.Options` is empty:

| Variable | Meaning |
|---|---|
| `SSL_CERT_FILE` | A PEM bundle whose certificates are trusted as well as the system's |
| `SSL_CERT_DIR` | A directory of certificates, likewise |

**The default credential chain.** It reads the same variables and files as the chain of the official
SDKs that are built on the CRT. The ones this project's own runs rely on:

| Variable | Meaning |
|---|---|
| `AWS_ACCESS_KEY_ID`, `AWS_SECRET_ACCESS_KEY`, `AWS_SESSION_TOKEN` | Credentials in the environment |
| `AWS_SHARED_CREDENTIALS_FILE` | The credentials file, instead of `~/.aws/credentials` |
| `AWS_CONFIG_FILE` | The configuration file, instead of `~/.aws/config` |
| `AWS_PROFILE` | The profile to read, instead of `default`. Since 0.6.0 the shim reads it too, to learn whether the profile signs in through [IAM Identity Center or `aws login`](/guide/credentials#sso) |
| `AWS_WEB_IDENTITY_TOKEN_FILE`, `AWS_ROLE_ARN` | A web identity token and the role to assume with it. Since 0.6.0, with both set, an SSO or login profile is not asked: the default chain is |
| `AWS_ENDPOINT_URL_SSO_OIDC` | Read by the shim: another address for SSO OIDC, where the token of an IAM Identity Center session is renewed. It has to be an `https` URL or an address of this machine. New in 0.6.0 |

`scripts/integration.sh` points the last two at the files AWS Emulator writes for a run. For the other
sources of the chain (a named profile, a web identity token, a container or instance role), see
[Credentials](/guide/credentials) and the documentation of
[aws-c-auth](https://github.com/awslabs/aws-c-auth).

## Read by Blood

Two of Blood's own variables matter to a program that uses this library. Blood reads them, not the
library.

| Variable | Meaning |
|---|---|
| `BLOOD_THREADS` | How many tasks run Blood code at once, instead of one for each processor. It does not bound how many [calls wait for AWS at once](/guide/pagination-concurrency#what-blocks-and-for-how-long) |
| `BLOOD_TOOLCHAIN` | The Blood to build with, instead of the one the project pins |

## Read by the examples

| Variable | Read by | Meaning |
|---|---|---|
| `BLOOD_AWS_EXAMPLE_BUCKET` | `examples.s3.main` | The bucket to create and delete. Bucket names are shared by all of AWS, so against the real service, name one of your own |
| `BLOOD_AWS_EXAMPLE_MODEL` | `examples.bedrock.main` | The model to ask, `amazon.nova-lite-v1:0` when it is not set. Against the real service, name one the account has access to in the region |

## Read by the scripts

| Variable | Script | Meaning | Default |
|---|---|---|---|
| `CRT_JOBS` | `build-crt.sh` | How many jobs build at once | the number of CPUs |
| `CRT_WORK_DIR` | `build-crt.sh` | Where sources and build trees go | `~/.cache/blood-aws/crt` |
| `CRT_PREFIX` | `build-crt.sh`, `install-crt.sh` | Where the libraries are installed, and where `install-crt.sh` copies them from | `aws/crt/vendor` |
| `CRT_CFLAGS` | `build-crt.sh` | Extra flags for the C compiler, such as `-fsanitize=thread` | none |
| `CRT_BUILD_TYPE` | `build-crt.sh` | The CMake build type | `Release` |
| `CRT_ARCHIVE_DIR` | `package-crt.sh` | <Badge type="warning" text="coming in 0.7.0" /> Where `--build` builds the CRT it packs | `~/.cache/blood-aws/crt-archive` |
| `CRT_REPOSITORY` | `install-crt.sh` | <Badge type="warning" text="coming in 0.7.0" /> The repository whose release `--prebuilt` reads, and whose workflow has to have built the archive | `guizmaii-opensource/blood-aws` |
| `CRT_INSTALL_ROOT` | `install-crt.sh` | <Badge type="warning" text="coming in 0.7.0" /> A directory to install under, as `DESTDIR` is. Blood finds nothing there | none |
| `CC` | `build-crt.sh`, `check-shim.sh` | The C compiler | the system's; `clang` in `check-shim.sh` |
| `SHIM_CHECK_CACHE` | `check-shim.sh` | Where the sanitized copies of the CRT are kept | `~/.cache/blood-aws/sanitized` |
| `XDG_CACHE_HOME` | `build-crt.sh`, `check-shim.sh` | The directory that stands in for `~/.cache` in the two defaults above | `~/.cache` |
| `TMPDIR` | `check-consumer.sh`, `check-real-aws.sh`, `generate.sh`, `install-aws-emulator.sh`, `integration.sh` | Where each makes its scratch directory | `/tmp` |
| `MODELS_COMMIT` | `fetch-models.sh` | Another commit of AWS's models than the pinned one | the pinned commit |
| `AWS_EMULATOR_BIN` | `integration.sh` | The `aws-emulator` command to run | the one on `PATH` |
| `AWS_EMULATOR_PORT` | `integration.sh` | The port the emulator listens on | `9297` |

`scripts/integration.sh` sets `AWS_REGION`, `AWS_ENDPOINT_URL`, `AWS_CA_BUNDLE`,
`AWS_SHARED_CREDENTIALS_FILE` and `AWS_CONFIG_FILE` for the examples it runs. See
[Scripts](/reference/scripts).

## Read when this website is built

| Variable | Meaning | Default |
|---|---|---|
| `DOCS_BASE` | The path the site is served under | `/blood-aws/` |
| `DOCS_ORIGIN` | The address the site is published at, for the preview picture and each page's canonical address | `https://guizmaii-opensource.github.io` |
| `DOCS_REPOSITORY_URL` | The repository that source links point to | the project's repository |

See [This website](/project/website).
