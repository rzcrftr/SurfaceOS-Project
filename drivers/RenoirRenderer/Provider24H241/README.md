# OpenGL provider interface for Sequoia 24H241

I keep the OpenGL export list and dispatch map used to describe the X5000 provider interface for this macOS build. [`GL.exports`](GL.exports) lists the exports, and [`GL.dispatch.tsv`](GL.dispatch.tsv) records the expected dispatch order and owning image.

These files are interface notes for my custom Renoir OpenGL work. They do not contain a renderer. The Apple system provider and its binaries are not included. My measured OpenGL status is in [the project notes](../../../docs/OPENGL.md).

I developed this work with AI assistance. The interface depends on private Apple graphics components and is specific to build 24H241.
