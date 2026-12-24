# SurfaceOS

I run macOS Sequoia 15.8.3 on a 15-inch AMD Surface Laptop 4 with a Ryzen 7 4980U, Radeon Vega 8, 16 GB RAM and Intel AX200 Wi-Fi. This repository describes the setup that is running on my laptop now and keeps the source for its custom components.

AI helped me create and revise the custom drivers, patches, verification code and documentation in this project. I directed the work and checked the reported behavior on my own hardware. I’m documenting what works now, which source is present and what is still missing.

## Current status

Keyboard, touchpad gestures, Wi-Fi and AirDrop, Bluetooth, audio, battery reporting, automatic brightness, OpenGL applications and Minecraft work on my current setup. The one confirmed problem is normal macOS sleep. My Soft Sleep workaround suppresses component activity and turns off the display, but it is not normal system sleep.

The OpenGL provider is a separate graphics bundle, not a kext in EFI. It has rendered through the Renoir GPU on Sequoia build 24H241. See [the current component list](docs/COMPONENTS.md) and [OpenGL notes](docs/OPENGL.md).

## What is in this repository

I’ve kept source for the custom ACPI tables and active Surface drivers, plus selected source for the Renoir OpenGL provider. The component list identifies active versions, describes the OpenCore profile in text and marks third-party dependencies whose source stays in their own projects.

The repository does not contain my EFI folder, OpenCore configuration file, generated kernel extensions, macOS system files, Apple graphics binaries or target-specific identifiers. Project scope and licensing are described in the [scope notes](docs/SCOPE.md) and [licensing notes](docs/LICENSING.md).

SurfaceOS is an independent project and is not affiliated with Apple, Microsoft, AMD or Intel.
