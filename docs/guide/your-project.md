---
title: In a project of your own
description: How Blood packages are published and fetched - no registry, Git, source, a lock file, capabilities - and how a program outside this repository depends on the AWS packages.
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

### 1. Put the CRT where a fetched package finds it

A fetched package holds what its repository holds, so it cannot carry libraries built on the spot.
Build them in a checkout of this repository, at the release you are going to depend on, and copy them
to the two directories `aws/crt/package.blood` names:

<div class="language-sh"><pre><code>git clone --depth 1 --branch v{{ $facts.library_version }} {{ $facts.repository }}.git
cd {{ $facts.repository.split('/').pop() }}
scripts/build-crt.sh
sudo scripts/install-crt.sh</code></pre></div>

The headers go to `/usr/local/include/blood-aws-crt` and the archives to
`/usr/local/lib/blood-aws-crt`: directories of their own, because the headers of AWS-LC are named like
OpenSSL's and would otherwise be found by every other build on the machine.
[Scripts](/reference/scripts#install-crt) has the details.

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
builds only what is no longer up to date.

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
- **A release is written against one Blood.** `v0.6.0` is written against Blood 0.0.23, and
  pins it, as `v0.5.0` and `v0.4.0` did. `v0.3.0` and `v0.2.0` were written against Blood
  0.0.22. Blood 0.0.23 takes both as they are in a project of your own: with `v0.3.0` a program was
  checked, built and run there, and with `v0.2.0` it was checked. A clone of either tag pins 0.0.22,
  and Blood 0.0.23 refuses a pin older than itself until `BLOOD_TOOLCHAIN=0.0.22` names an installed
  0.0.22. `v0.1.0` was written against 0.0.19: neither 0.0.22 nor
  0.0.23 compiles it, and it links on Linux only.
- **Not on Windows.** A package that is fetched has no place to find the CRT there, so this way of
  depending on the library is for Linux and macOS: see [Limits](/project/limits#platform).
- **The CRT is built from source**, by the two scripts above.

Inside this repository none of this applies: a package next to `examples` is a member of the
workspace, and [Getting started](/guide/getting-started#in-a-package-of-your-own) shows that way.
