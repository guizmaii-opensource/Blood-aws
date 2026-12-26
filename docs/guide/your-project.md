---
title: In a project of your own
description: How Blood packages are published and fetched - no registry, Git, source, a lock file, capabilities - and how a program outside this repository depends on the AWS packages and gets the client of any service.
---

# In a project of your own

[Getting started](/guide/getting-started) runs everything inside this repository. This page is about a
program that lives somewhere else. It starts with how Blood distributes packages, because that decides
the rest.

## How Blood packages travel {#packages}

- **There is no registry.** Blood has no Maven Central, no crates.io, no npm. A dependency is a Git
  repository at a tag, a branch or a commit, and publishing a library is pushing it and tagging it.
  `blood pkg add github:owner/repo@v1.0.0` adds one, with `--path` for a package in a folder of a
  larger repository.
- **Packages travel as source.** `blood pkg` keeps the files of a package in a cache of your own
  account, `~/.cache/blood/v1/pkgs` unless `BLOOD_PKG_CACHE` names another directory, and the compiler
  builds them with your program. Nothing is distributed compiled. `package.lock` pins each package to
  a commit and to a BLAKE3 hash of its files. Up to Blood 0.0.22 the files were under `.blood/pkgs/`
  of the project, and that is still how a message of the compiler names them.
- **Blood's own packages come the same way.** About a hundred live in Blood's repository: `http`,
  `tls`, `csv`, `cbor` and others. `blood pkg add csv` writes `Dep { name: "csv", source: .Blood }`,
  which is that repository at the tag of your compiler. Only the standard library comes with the
  compiler, already compiled.
- **A fetched package may do nothing it was not allowed.** Reading the clock, the environment, the
  network or the file system takes a capability, and a package from outside your workspace has none
  unless the `Dep` that names it lists them. `blood pkg add` does not add a package that wants some
  until you pass them, and prints the line to pass.
- **C code is compiled on your machine.** A package with C sources needs `allow_ffi: true` from you,
  and the libraries it links have to be there already: inside the package, or under a few system trees
  such as `/usr/local/include` and `/usr/local/lib`.

`blood guide packages` is Blood's own page on all of this.

## What these packages ask for {#capabilities}

Every package you can depend on declares the same three capabilities: the runtime uses them, and the
binding and each client depend on the runtime and have to hand them on:

| Capability | What it is used for |
|---|---|
| `.Clock` | The date a request is signed with, the pauses between retries, the duration in a log line |
| `.Env` | The region, the endpoint override, the credentials and bearer tokens of the environment, and `AWS_CA_BUNDLE`, which the binding reads |
| `.Random` | [Idempotency tokens](/guide/idempotency) |

<<< @/.vitepress/excerpts/runtime-package.blood

A generated client says the same and nothing more:

<<< @/.vitepress/excerpts/generated-package.blood

None of them asks for `.Net` or `.Fs`. `test_caps` is what a package's own tests may use; a program
that depends on the package is not asked for it. The connections, and the files the credential chain
reads, are the work of the AWS Common Runtime, which is C: that is what `allow_ffi: true` on `aws.crt`
lets in, and it is the grant that counts. C code runs with everything the process may do.

<<< @/.vitepress/excerpts/crt-package.blood

## Depending on them from Git {#from-git}

### 1. Put the CRT where a fetched package finds it {#crt}

A fetched package holds what its repository holds, so it cannot carry libraries built on the spot.
`aws/crt/package.blood` names two directories outside itself, and the CRT has to be in them: the
headers in `/usr/local/include/blood-aws-crt`, the archives in `/usr/local/lib/blood-aws-crt`. They
are directories of their own, because the headers of AWS-LC are named like OpenSSL's and would
otherwise be found by every other build on the machine. This is for Linux and macOS: on Windows see
[below](#crt-windows).

In v{{ $facts.library_version }} there is one way to fill them: build the CRT in a checkout of this
repository, at the release you are going to depend on, and copy it.

<div class="language-sh"><pre><code>git clone --depth 1 --branch v{{ $facts.library_version }} {{ $facts.repository }}.git
cd {{ $facts.repository.split('/').pop() }}
scripts/build-crt.sh
sudo scripts/install-crt.sh</code></pre></div>

It needs `git`, `cmake`, `ninja` or `make`, and a C compiler. Nothing is trusted but the pinned
sources: each library is fetched at a tag and refused when the tag is not the pinned commit.
[Scripts](/reference/scripts#install-crt) has the details.

#### From the archive of a release {#crt-archive}

<Badge type="warning" text="coming in 0.7.0" /> Not in v0.6.0, which carries no archive. From v0.7.0 on, each release carries the CRT already built,
as one archive for each system and a file of their SHA-256 sums, `SHA256SUMS`. The same script
fetches the archive of your system, checks it and installs it. It needs no clone, no CMake and no C
build:

<div class="language-sh"><pre><code>curl -fsSLO {{ $facts.repository.replace('github.com', 'raw.githubusercontent.com') }}/v0.7.0/scripts/install-crt.sh
sh install-crt.sh --prebuilt --version v0.7.0</code></pre></div>

In a clone it is `scripts/install-crt.sh --prebuilt --version v0.7.0`. Write no `sudo` in front. The
script prepares everything as you, in a temporary directory only you can read, and asks for `sudo`
once, for one fixed command that copies the checked files into place and makes them root's. Where
the two directories are yours to write (Homebrew on an Intel Mac, a member of the group `staff` on
Debian), it does not ask, and what it installs is then yours, not root's: its last lines say whose
it is, and warn when others than root can write where it was put.

`--version` is the tag your project depends on. It is not guessed: the C file of `aws.crt` at that
tag is compiled against these headers. The script needs `curl`, `tar`, `gzip`, and `sha256sum` or
`shasum`.

**Which systems.**

| System | Archive | Needs |
|---|---|---|
| Linux x86-64 | `linux-x86_64` | glibc, not older than the one the archive's manifest names |
| Linux arm64 | `linux-arm64` | The same |
| macOS arm64 | `macos-arm64` | macOS 15 or newer |
| Windows x86-64 | `windows-x86_64` | A clone, and `--vendor`: see [On Windows](#crt-windows) |

There is no archive for a Linux whose libc is musl, for another processor or for macOS on x86-64.
When no archive fits, the script says which case it is, installs nothing and ends with status 3. The
build from source above remains.

**What is checked.** Each check that fails stops the install, and nothing is installed:

1. The SHA-256 of the archive is the one in the release's `SHA256SUMS`. That says the file is the
   one the release holds. It does not say who put it there: whoever can change the assets of a
   release can change both files.
2. When GitHub's CLI, `gh`, is installed and logged in, the script runs `gh attestation verify`.
   GitHub has to confirm that this file was built by the workflow `release-crt.yml` of this
   repository, on GitHub's own runners, from that tag. Somebody who can only edit a release cannot
   make that proof.
3. The archive holds only plain files under its own directory, at most 2,000 of them and at most
   200 MiB unpacked.
4. The archive's `MANIFEST.txt` names this version and this system and lists every file with its
   SHA-256, and each unpacked file matches. This system is not older than the one the archive was
   built for.

Without `gh`, or with a `gh` that is not logged in, the second check is left out and the install
goes ahead on the SHA-256 alone. The last line the script prints then starts with
`BUILD PROVENANCE: NOT CHECKED`. Three options change that:

```sh
scripts/install-crt.sh --prebuilt --version v0.7.0 --attestation require
scripts/install-crt.sh --prebuilt --version v0.7.0 --source-digest <the 40 digits of the tag's commit>
scripts/install-crt.sh --prebuilt --version v0.7.0 --sha256 <a sum you recorded>
```

- `--attestation require` stops when the provenance cannot be checked.
- `--source-digest` asks in addition that the tag was that commit when the archive was built. A tag
  can be moved, a commit cannot. It makes the provenance check required.
- `--sha256` takes the sum from you, and `SHA256SUMS` is not read. A sum written down at an earlier
  install is not the release's to change.

The same question can be asked of GitHub by hand, about a downloaded archive:

<div class="language-sh"><pre><code>gh attestation verify blood-aws-crt-v0.7.0-linux-x86_64.tar.gz \
  --repo {{ $facts.package_source.replace('github:', '') }} \
  --signer-workflow {{ $facts.package_source.replace('github:', '') }}/.github/workflows/release-crt.yml \
  --source-ref refs/tags/v0.7.0</code></pre></div>

The script adds `--deny-self-hosted-runners`, and `--source-digest` when you gave one.

**What you trust.** With the archive: this repository's release workflow and GitHub, which built
and signed it, and the script that checks. Take the script from the tag you install, and read it if
you have doubts. With the build from source: the pinned sources and your own compiler, and nobody
else. The build from source stays the default of `scripts/install-crt.sh`, and nothing that worked
before changed.

The archives of Linux are reproducible: two builds of the same sources with the same compiler gave
the same bytes. For macOS the same is meant and was not checked. The archive of Windows is not
reproducible.

**What is installed.** The headers, the static libraries, the licence and notice files of each
library in `/usr/local/lib/blood-aws-crt/licenses`, and the manifest in
`/usr/local/lib/blood-aws-crt/MANIFEST.txt`. The manifest records the version and the system, the
commit of this repository, each library with its tag and commit, the patches, the compiler and
flags, the oldest glibc or macOS the libraries run on, and the SHA-256 of every file. Directories
are `0755` and files `0644`. Everything is root's when it was installed through `sudo` or as root;
otherwise it is yours.

#### Upgrading and removing {#crt-upgrade}

To move to another release, run the same command with the new tag. The two directories are replaced
whole, so nothing of the older version stays behind. A run that is interrupted leaves the install
that was there.

To remove the CRT, whichever way it was installed:

```sh
sudo scripts/install-crt.sh --remove
```

#### On Windows {#crt-windows}

<Badge type="warning" text="coming in 0.7.0" /> On Windows the archive has one use, and it is inside
a clone of this repository. In Git Bash:

```sh
scripts/install-crt.sh --prebuilt --version v0.7.0 --vendor
```

That unpacks the checked archive into `aws/crt/vendor` of the clone, where `scripts/build-crt.sh`
would have built the same libraries. Programs built in that clone then link without CMake and
without a C build. `--vendor` works the same on Linux and macOS: see
[Scripts](/reference/scripts#install-crt-vendor) for what it refuses.

Nothing is installed outside a clone on Windows, and the script refuses to try. A program outside
the clone that depends on `aws.crt` from Git cannot link there, wherever the libraries are put:
Blood 0.0.23 resolves `/usr/local/include/blood-aws-crt` to the drive, no longer counts it among the
directories a package may name, and stops with

```text
include directory C:/usr/local/include/blood-aws-crt resolves outside package root
```

So on Windows a program is built in a clone, as a package of its workspace: see
[Getting started](/guide/getting-started#in-a-package-of-your-own).

### 2. Add the packages

In your project:

<div class="language-sh"><pre><code>blood pkg add {{ $facts.package_source }}@v{{ $facts.library_version }} --path aws     --caps Clock,Env,Random
blood pkg add {{ $facts.package_source }}@v{{ $facts.library_version }} --path aws/crt --name aws.crt --caps Clock,Env,Random --allow-ffi
blood pkg add {{ $facts.package_source }}@v{{ $facts.library_version }} --path aws/sqs --name aws.sqs --caps Clock,Env,Random</code></pre></div>

One line for the runtime, one for the binding to the CRT, one for each service. What follows the `@`
is the tag of a release, and `--name` is the name the package gives itself, which differs from its
folder. Without `--caps`, Blood answers with what the package wants and changes nothing:

```text
pkg: authority approval required (no files modified)
  direct dependency 'aws' requires caps: [.Clock, .Env, .Random]
    flags:    --caps Clock,Env,Random
```

Afterwards `package.blood` has three lines like this one, and `package.lock` the commit and the hash
of each package:

<div class="language-blood"><pre><code>Dep { name: "aws.sqs", source: .Git { url: "{{ $facts.repository }}.git", tag: "v{{ $facts.library_version }}", path: "aws/sqs" }, caps: [.Clock, .Env, .Random] }</code></pre></div>

Take every package at the same revision. The packages name each other without a version, and Blood
takes such a neighbour from the same commit.

A release is a tag and nothing else. To follow the branch between two releases, write
`--branch main` in place of the `@` and its tag; to name one commit, `--rev` and its full id, because
Blood does not take an abbreviated one. Whichever it is, `package.lock` pins the commit that was
fetched.

### 3. Write the program

Nothing changes in the code: the program of [Getting started](/guide/getting-started#_6-a-first-program-of-your-own)
compiles as it is, minus the helper of the examples.

```sh
blood check
blood build app.main -o app
```

`scripts/check-consumer.sh` does all of this on every push, twice: with a repository made out of the
checkout, and with the pushed commit as GitHub serves it. Each time it makes a program, adds the three
packages, and checks, builds and runs the program. When a release is tagged, it does so a third time,
with the tag.

## The client of any service {#any-service}

<Badge type="warning" text="coming in 0.7.0" /> Not in v0.6.0, where only the checked-in clients can
be named from a project of your own. On the `main` branch one command generates the client of any of
the {{ $n($t.services) }} services into your project. The generated clients are not published: the
command is the way to get one. [Generating a service](/guide/generating#add) has every option and the
exit statuses.

### What the project needs {#any-service-needs}

- The runtime and the binding, `aws` and `aws.crt`, from Git and at the same release, as
  [above](#from-git). The generator writes a client for the runtime of its own release. It reads the
  version of `aws` in the project's `package.lock`, and stops when there is none or when it is another
  one.
- `curl`, which fetches the model from `raw.githubusercontent.com`. It is not needed with `--model`
  or `--models`, which read a model of this machine.
- Until 0.7.0 is released: `--branch main` in place of the tag in the two `blood pkg add` lines. The
  generator of v0.6.0 has no `add`.

### Three ways to run it {#any-service-ways}

**From a clone of this repository**, at the release the project depends on. `--project` names the
directory of your `package.blood`:

```sh
blood run aws.codegen.main -- add kinesis --project ../app
```

**Without a clone**, with <SourceLink path="scripts/add-client.sh" />. Download it, read it, and run it
in the project:

<div class="language-sh"><pre><code>curl -fsSLO {{ $facts.repository.replace('github.com', 'raw.githubusercontent.com') }}/main/scripts/add-client.sh
sh add-client.sh kinesis</code></pre></div>

The script reads the address and the commit of `aws` in the project's `package.lock`, makes a scratch
project that depends on `aws` and on the generator, `aws.codegen`, at that commit, builds it with the
Blood the project pins, and runs it. Before it builds anything it checks what the lock file says: the
address has to be one of the forms Blood writes there, and the commit a full commit id. It stops with
status 2 otherwise. When the generator does not build, the script shows Blood's own output and exits
with status 1.

Everything after the script's name goes to `add` as it is, and `sh add-client.sh list kin` lists the
services. `list` needs the project's `package.lock` too: the generator is built the same way, and
the services it prints are those of the release the project has. The scratch project is removed
afterwards. The same in one line, for those who pipe a script into a shell:

<div class="language-sh"><pre><code>curl -fsSL {{ $facts.repository.replace('github.com', 'raw.githubusercontent.com') }}/main/scripts/add-client.sh | sh -s -- kinesis</code></pre></div>

**Without a shell**, with a small project of your own next to the program. This is what the script
does, by hand. The generator is a package like the others, and `aws.codegen.run` is its command line:

<div class="language-sh"><pre><code>blood new generator
cd generator
blood pkg add {{ $facts.package_source }} --branch main --path aws     --caps Clock,Env,Random
blood pkg add {{ $facts.package_source }} --branch main --path codegen --name aws.codegen --caps Clock,Env,Random,Fs,Stdio,Process</code></pre></div>

```blood
namespace generator

pub fn main() -> u8 needs { std.sys.Host } {
    aws.codegen.run(std.os.args())
}
```

```sh
blood build generator.main -o aws-codegen
./aws-codegen add kinesis --project ../app
```

Take both packages at the revision the program has the runtime at, and give the generator project the
same Blood with `blood toolchain use`. Once 0.7.0 is released that revision is its tag, written as in
[step 2](#from-git).

### What is written {#any-service-written}

```text
app.aws.kinesis: service Kinesis (Kinesis 2013-12-02), protocol awsJson1_1, 57 operations, 180 structures, 22 enums, 18 errors, 0 skipped, 4 paginated, 3 waiters
aws/kinesis: 7 files written
ok: check
The client is `app.aws.kinesis.Kinesis`, and its layer `app.aws.kinesis.Kinesis.Live`.
It is part of your package: nothing changes in `package.blood`. Running this again writes it again.
```

- **The files** go under `aws/<name>/` of the project: `service.blood`, `types.blood`, `enums.blood`,
  `errors.blood` and `endpoint_rules.blood`, and `pages.blood` and `waiters.blood` where the model has
  paginated operations and waiters. `--out` names another directory. One outside the project is
  written too, but `blood check` is not run on it, and the last line says so.
- **The client is a namespace of your own package**, `<package>.aws.<name>`: `app.aws.kinesis` in a
  package named `app`. It is not a package of its own, and it has no `package.blood`. In this
  repository the same client is the package `aws.kinesis`. In your project that name is not free: the
  generator's own account of it is that Blood {{ $facts.blood_version }} gives every name under `aws.`
  to the `aws` package the project fetches, so a package named `aws.<name>` cannot stand next to it.
  `--namespace` picks another name. One under `aws.` is refused, and so is the namespace of your
  package itself, `app` here: name one below it.
- **Nothing changes in `package.blood` or `package.lock`.** The client depends on `aws` alone, which
  the project already has.
- **`blood check` runs on what was written**, in the project. `--no-check` leaves it out.

Commit the files with your program. They are what a build reads: nothing is generated or fetched when
the program is compiled.

### Calling it {#any-service-calling}

The client is called like a checked-in one, by its longer name. This program is the one
`scripts/check-add-client.sh` builds and runs:

```blood
namespace app

priv fn streams() -> u64 needs { app.aws.kinesis.Kinesis } fails { aws.Error } {
    let page = app.aws.kinesis.Kinesis.list_streams(app.aws.kinesis.ListStreamsInput {})?
    page.stream_names.len()
}

pub fn main() -> u8 needs { std.sys.Host } {
    try {
        let config = aws.Config.from_env()?
        provide {
            aws.crt.Native,
            aws.crt.Live(aws.crt.Options.from_env()),
            aws.Call.Live(config),
            app.aws.kinesis.Kinesis.Live,
        } {
            let count = streams()?
            std.sys.Stdio.write_out("${count} streams\n") ?? ()
        }
        0
    } catch {
        e => {
            std.sys.Stdio.eprintln(e.describe())
            1
        },
    }
}
```

### Lint {#any-service-lint}

`blood lint` reads the generated files with the rest of your package, and gives the advice
`unmarked_copy` for a generated structure that holds only values that copy: four of them in the
client of KMS. This repository turns that rule off for the whole workspace, and its `blood-lint.json`
is these three lines:

```json
{
  "allow": ["unmarked_copy"]
}
```

With that file in the project, `blood lint` on a program that holds the client of KMS says
`ok: 0 lint findings`. It turns the rule off for your own code too.

### After moving to another release {#any-service-upgrade}

A generated client belongs to the release it was generated with. After
[moving the tags and running `blood pkg lock`](#moving), run the same command again:

```sh
sh add-client.sh kinesis
```

The script builds the generator of the release the lock file now names. The second line of the output
says what the new generator changed: `up to date, 7 files unchanged`, or the files it changed, added
and removed. A change made by hand to a generated file is written over. A `.blood` file the generator
did not write stops the run with status 4, and nothing is written. So does the client of another
service, or the same client under another namespace, in the directory.

This was run between two tags of a scratch repository, not between two releases: 0.7.0 is the first
with the command.

### A service that is checked in {#any-service-checked-in}

The {{ $word($facts.clients.length) }} checked-in clients are packages already, and are not generated
into a project. The command answers with the line that adds the package, exits with status 5 and
writes nothing:

```text
aws.codegen: `aws.sqs` is a package of this library already, and nothing was written. Depend on it:
    blood pkg add github:guizmaii-opensource/blood-aws@v0.6.0 --path aws/sqs --name aws.sqs --caps Clock,Env,Random
```

### On Windows {#any-service-windows}

A program that fetches `aws.crt` from Git does not link on Windows: see [step 1](#crt-windows). There
the program lives in a clone of this repository, and so does the client, as a package of the
workspace:

```sh
blood run aws.codegen.main -- add kinesis
```

This command has not been run on Windows yet.

### Limits {#any-service-limits}

- **The script builds the generator on each run.** Measured on a Linux machine with 4 CPUs, with the
  packages already in Blood's cache: about 7 seconds before `list` answers, and about 13 seconds for
  `add kms` with its check. A generator built by hand, the third way, is built once.
- **Fetching the generator from GitHub is not proven before the release.** `scripts/check-add-client.sh`
  runs the script against a copy of the checkout, committed and tagged in a scratch directory and
  named by a `file://` address. No run has fetched `codegen` from GitHub yet.
- **A project on `v0.6.0` has to move first.** The script then stops and says that `add` is part of
  the generator since v0.7.0.
- **The commands above name the `main` branch**, the script's address included. With 0.7.0 they name
  its tag.

## Moving to another release {#moving}

The packages of this library are released together, so they move together:

1. In `package.blood`, write the new tag in the line of every package of this library.
2. Run `blood pkg lock`, which fetches that tag and writes `package.lock` again.

```sh
blood pkg lock
blood check
```

Nothing else does it, on Blood 0.0.23. `blood pkg add` with the new tag, for one package while the
others are at the old one, changes nothing, and `blood pkg update` keeps what a tag pins:

```text
pkg: `aws` exceeds its package.blood edge: incompatible versions 0.3.0 and 0.2.0
pkg: update: unchanged
```

Once the tags are changed, `blood check` stops until the lock file is written again:

```text
error: package.lock: `aws` exceeds its package.blood edge: the ref pin
```

A release is written against one Blood, and pins the libraries of the CRT. Before the two steps,
install the Blood the release names and give the project that pin, with `blood toolchain use`, then
run `scripts/build-crt.sh` and `scripts/install-crt.sh` again from a clone of the release. The first
builds only what is no longer up to date. <Badge type="warning" text="coming in 0.7.0" /> From v0.7.0
on, `scripts/install-crt.sh --prebuilt --version` with the new tag does the same
[from the release's archive](#crt-upgrade).

## Moving your project to Blood 0.0.23 {#blood-0-0-23}

Once Blood 0.0.23 is installed, a project on Blood 0.0.22 that depends on `v0.3.0` or `v0.2.0` moves
with three commands. The lines of `package.blood` that name this library stay as they are, and so
does `package.lock`:

```sh
blood toolchain use 0.0.23
blood pkg fetch
blood check
```

The first raises the pin of the project. Blood 0.0.23 refuses a project that pins an older Blood,
before it reads a source file:

```text
blood: ./package.blood pins Blood 0.0.22, which is older than the minimum allowed checkout pin 0.0.23; raise the pin, or set BLOOD_TOOLCHAIN=0.0.22 (or BLOOD_TOOLCHAIN=local) if you trust this checkout
```

The second fetches the packages into the cache of your account, where 0.0.23 keeps them. Without it
the check stops:

```text
error: package.lock: aws (blake3:fd2be1dd…): missing or invalid package provenance receipt for aws; run blood pkg fetch
```

The CRT under `/usr/local` is the one the release pins and stays too. The `.blood/` directory of the
project is not read any more and can be deleted.

## What is missing {#missing}

- **Only the checked-in clients can be named.** The other services are
  [generated](/guide/generating) into the repository first, in a fork of yours, and then depended on
  like these.
  <Badge type="warning" text="coming in 0.7.0" /> On the `main` branch
  [one command](#any-service) generates any other client into your project, and no fork is needed.
- **A release is written against one Blood.** `v0.6.0` is written against Blood 0.0.23, and
  pins it, as `v0.5.0` and `v0.4.0` did. `v0.3.0` and `v0.2.0` were written against Blood
  0.0.22. Blood 0.0.23 takes both as they are in a project of your own: with `v0.3.0` a program was
  checked, built and run there, and with `v0.2.0` it was checked. A clone of either tag pins 0.0.22,
  and Blood 0.0.23 refuses a pin older than itself until `BLOOD_TOOLCHAIN=0.0.22` names an installed
  0.0.22. `v0.1.0` was written against 0.0.19: neither 0.0.22 nor
  0.0.23 compiles it, and it links on Linux only.
- **Not on Windows.** A program that depends on `aws.crt` from Git does not link there: Blood 0.0.23
  refuses a directory outside the package on Windows. So this way of depending on the library is for
  Linux and macOS: see [step 1](#crt-windows) and [Limits](/project/limits#platform).
- **The CRT is built from source** in v0.6.0, by the two scripts above.
  <Badge type="warning" text="coming in 0.7.0" /> From v0.7.0 on a release carries it
  [as an archive](#crt-archive) for Linux on glibc and for macOS 15 on arm64. Every other system
  still builds it.

Inside this repository none of this applies: a package next to `examples` is a member of the
workspace, and [Getting started](/guide/getting-started#in-a-package-of-your-own) shows that way.
