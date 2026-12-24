# Renoir OpenGL on my Surface Laptop 4

I got OpenGL applications working on my Radeon Vega 8. Minecraft runs on my current Sequoia setup too. This uses a custom graphics provider for macOS CGL applications; it is a separate graphics bundle, not a kernel extension inside EFI.

## What I have measured

On Sequoia build 24H241, the system selected the Renoir provider for ordinary, unprivileged CGL applications. The recorded integration run created 12 contexts, including overlapping contexts. Four additional contexts each rendered 32 frames and 960 indexed draws, with exact pixel comparisons and hardware processing, at 800×600, 1600×1200, 1280×720 and 1708×960.

This is actual GPU rendering through the Renoir device, not macOS software rasterization. The result is tied to this Surface Laptop 4 and this Sequoia build.

## Source and limits

I used AI to develop and revise this provider work. The repository keeps selected custom source in [`Integrated24H241`](../drivers/RenoirGL/Integrated24H241/) and the provider interface notes in [`Provider24H241`](../drivers/RenoirRenderer/Provider24H241/).

The repository contains selected custom source and interface notes, not the Apple provider binary or the Apple-derived matcher used by my local provider. The provider is unsigned, so some applications may reject it. My results cover the context and draw paths listed above, not every OpenGL command or every macOS release.
