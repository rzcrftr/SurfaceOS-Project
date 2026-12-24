# My integrated Renoir OpenGL source for Sequoia 24H241

I kept selected custom source from the provider that currently runs OpenGL applications and Minecraft on my Surface Laptop 4. I developed and revised this work with AI assistance. The measured status is in [my OpenGL notes](../../../docs/OPENGL.md).

## What I changed

- `Native.c` manages context creation, resource ownership, submission state and the graphics working-set limit.
- `Writer.inc` checks resource bindings and command-list capacity before known native writers submit work.
- `Edges.s` and `Draw.s` connect those checks to specific functions in the Sequoia X5000 provider.
- `Compat.inc` checks the stock interface before the custom context path is used. The final link also needs an owner matcher generated from the local Apple provider; I have not included that Apple-derived matcher.
- `Fault.c`, `share-test.c` and `stress.c` contain host-side failure and ownership test code.

These checks protect known OpenGL resource-list and drawing paths, then let valid work continue through Apple's graphics stack to the Renoir GPU. The hooks are tied to one provider layout and macOS build; they do not cover every internal command writer.

## Source scope

This is selected source for an integration that adapts the Apple X5000 provider on Sequoia build 24H241. The repository does not include the Apple provider binary, generated bundle, Apple-derived matcher, build outputs or raw run reports.

The current provider is unsigned, and some applications may reject it. The provider is a separate graphics bundle in the running setup.
