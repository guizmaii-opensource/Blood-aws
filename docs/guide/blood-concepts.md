---
title: Blood in ten minutes
description: The parts of the Blood language that blood-aws is built from - services, layers, needs and fails, derivers.
---

# Blood in ten minutes

[Blood](https://github.com/anomalyco/blood) is a systems language by Anomaly that compiles to native
code. This page covers the parts of it that this library is built from, enough to read every other
page. Blood's own guide is the reference; everything here was observed on Blood
{{ $facts.blood_version }}.

::: warning Early pre-alpha
Blood's README says it is early pre-alpha, will change with no backward compatibility before 1.0, and
that its ownership checker has known gaps. Expect what is on this page to move.
:::

## `needs` and `fails`

A function lists the services it calls after `needs`, and the errors it can end with after `fails`:

<<< @/../examples/guide.blood#concept-needs{blood}

Both are part of the function's type, and the compiler checks them. A caller of `greet` must either
provide `aws.sqs.Sqs` or need it too, and must handle `aws.Error` or fail with it too. Nothing is
passed by hand: there is no client object to carry around.

For someone coming from ZIO, `needs` is the environment `R` and `fails` is the error channel `E`.

## Services and layers

A `service` declares operations. A `layer` implements them. Code that uses a service names the
service and never a layer:

<<< @/../examples/guide.blood#concept-service{blood}

`provide` wires layers together, for the block that follows it:

<<< @/../examples/guide_tests.blood#concept-provide{blood}

The second `provide` shows the idea the whole library leans on. `Greeter.Loud` *needs* the service it
provides, so it wraps the layer written before it: a call goes to `Loud`, which calls `Polite`. That is
how [retries and logging](/guide/retries-logging) are added to every AWS call at once.

A layer can take arguments (`aws.Call.Live(config)`), and can need other services
(`aws.sqs.Sqs.Live` needs `aws.Call`). A layer may use what the layers written before it in the same
`provide` give. What is still missing when `main` is compiled is an error, not a surprise at run time.

A service marked `shareable` can be called from parallel tasks. Every generated client is.

## Errors: `?`, `try`, `??`, `fail`

<<< @/../examples/guide.blood#concept-errors{blood}

- `expr?` passes a failure on to the caller, which must have it in its own `fails`.
- `try expr` turns the outcome into a value, `.Ok(value)` or `.Err(error)`, to match on.
- `a ?? b` is `a` when it is there and `b` when it is absent or failed.
- `fail e` ends the function with the error `e`.

## Values that may be absent

An optional member is an `Option<T>`: `.Some(value)` or `.None`. There are three common ways to read
one:

<<< @/../examples/guide.blood#call-optional{blood}

## Derivers

`@derive(Trait)` on a declaration asks a *deriver* to write code for it at compile time. A deriver is
an ordinary Blood function from the reflected declaration to new items: functions, trait
implementations, layers. `blood show --expanded` prints what was written.

This library is mostly derivers. A generated client is a `service` declaration with attributes, and
`@derive(aws.Client)` writes its `Live` layer:

<<< @/.vitepress/excerpts/generated-service-json.blood

Three limits of derivers shaped the design, and explain why the pieces are where they are:

- A deriver is pure. It cannot read a file, so it cannot read a Smithy model: turning models into
  declarations takes a separate program, [the generator](/guide/generating).
- A layer written by a deriver cannot hold state or fail while starting, so the derived client
  delegates to a hand-written service, `aws.Call`, that can.
- A trait method is pure too: it cannot ask for a service. That decided how
  [idempotency tokens](/guide/idempotency) are made.

[Attributes and derivers](/reference/attributes) lists every deriver of the library and every key of
its attributes.

## Packages and workspaces

A directory with a `package.blood` is a package; its namespaces start with the package's name. A
`workspace.blood` at the root lists the packages that are built together. This repository's:

<<< @/.vitepress/excerpts/workspace.blood

A package lists what it depends on. Binding C code is a capability that the depending package must
grant by name, which is what `allow_ffi: true` does here:

<<< @/.vitepress/excerpts/examples-package.blood

Inside a package, `pub` items are visible to other packages and `priv` items only to the package
itself. A function without either word is public.

## The C boundary

An `extern service` binds C symbols. The package's manifest lists the symbols it may bind, its C
sources and its link flags. A layer of such a package can only be provided from `main`, or from a test,
of a package that was granted the capability. That is why every program on this site wires
`aws.crt.Live` itself, in `main`: no library function can do it for you.

A C call keeps the worker thread it runs on until it returns. That is why the binding does not wait
for a response inside C where it can help it: see
[what blocks, and for how long](/guide/pagination-concurrency#what-blocks-and-for-how-long).

## The commands you will use

| Command | What it does |
|---|---|
| `blood check` | Type-checks the workspace. This is the gate: `blood test` only type-checks what its tests reach |
| `blood test` | Runs the tests of every package; `blood test aws` those of one |
| `blood lint` | The linter. This repository keeps it at zero findings |
| `blood run examples.list.main` | Builds and runs one `main`, named by its namespace |
| `blood build examples.list.main --release -o list` | Builds an executable |
| `blood show --expanded` | Prints the code the derivers wrote |
