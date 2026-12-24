# Components in my current setup

My current setup is a 15-inch AMD Surface Laptop 4: Ryzen 7 4980U, Radeon Vega 8, 16 GB RAM and Intel AX200, running macOS Sequoia 15.8.3 (24H241).

I used AI to develop and revise the custom source documented here. Third-party projects keep their own authorship and license terms. The versions below describe what was loaded in this boot; a loaded kext does not, by itself, prove that its feature works.

## What works on my laptop

| Feature | Current result |
| --- | --- |
| Keyboard, touchpad and gestures | Working |
| Wi-Fi, AirDrop and Bluetooth | Working |
| Audio | Working |
| Battery and charging information | Working |
| Automatic brightness | Working |
| OpenGL applications and Minecraft | Working through the separate Renoir OpenGL provider; see [OpenGL notes](OPENGL.md) |
| Normal macOS sleep | Does not work. My Soft Sleep workaround suppresses component activity and turns off the display; it is not ordinary system sleep. |
| Power button | The current driver is loaded; a physical press/release event reached the native event path. |

## OpenCore profile in text

I start this Sequoia setup with [OpenCore by Acidanthera](https://github.com/acidanthera/OpenCorePkg) on the AMD Surface Laptop 4 described above. The active profile has the eight ACPI tables listed below, 26 enabled kernel entries in the component inventory, and a separate Renoir OpenGL provider. The listed hardware, OS build, active components and their versions describe the configuration that currently runs on my laptop.

The OpenCore configuration file and the machine-specific values are not included. This section records the profile as text and does not provide a configuration file.

## Custom source included here

These are the custom components enabled in my current setup, plus the source that is available for them.

| Component | Version in my current setup | Source in this repository | Current role |
| --- | ---: | --- | --- |
| Surface ACPI tables | 8 active tables | [`acpi/src`](../acpi/src/) | Describes the CPU, RTC, Surface EC, device repair, panel brightness, lid, power button and light sensor to macOS. |
| SurfaceSAM | 0.4.13 | [`drivers/SurfaceSAM-Sequoia`](../drivers/SurfaceSAM-Sequoia/) | Surface keyboard, touchpad and battery communication. |
| SurfaceALS | 1.0.6 | [`drivers/SurfaceALS`](../drivers/SurfaceALS/) | Reads the Surface ambient-light sensor. |
| SurfaceNativeALS | 1.0.4 | [`drivers/SurfaceNativeALS`](../drivers/SurfaceNativeALS/) | Publishes light-sensor readings through the VirtualSMC interface. |
| SurfacePowerButton | 1.3.0 | [`drivers/SurfacePowerButton`](../drivers/SurfacePowerButton/) | Routes the Surface power-button event. |
| SurfaceRenoirDpm | 1.0.0 | [`drivers/SurfaceRenoirDpm`](../drivers/SurfaceRenoirDpm/) | Renoir clock and performance observation. |
| SurfaceRenoirGfxProbe | 1.0.38 | [`drivers/SurfaceRenoirGfxProbe`](../drivers/SurfaceRenoirGfxProbe/) | Renoir graphics diagnostics loaded with the active graphics stack. |
| SurfaceRenoirPower | 0.1.5 | [`drivers/SurfaceRenoirPower/src`](../drivers/SurfaceRenoirPower/src/) | Surface power-source handling and Renoir CPU policy. |
| SurfaceSleepBridge | 1.0.1 | [`drivers/SurfaceSleepBridge`](../drivers/SurfaceSleepBridge/) | Part of my Soft Sleep workaround. It does not provide normal macOS sleep. |
| Renoir OpenGL provider | No kext version | [`drivers/RenoirGL/Integrated24H241`](../drivers/RenoirGL/Integrated24H241/) and [`drivers/RenoirRenderer/Provider24H241`](../drivers/RenoirRenderer/Provider24H241/) | Separate graphics bundle used by OpenGL applications. The repository has selected custom source and interface notes; the provider bundle is not included. |

The active OpenCore profile also loaded SurfacePciePowerProbe 1.0.0. The available source is 1.0.1, so I left it out instead of presenting a different version as active source. VoodooHDA 3.7.1 is active and audio works, but I could not match the local speaker patch to the loaded bundle, so I left that unverified patch out too.

## Third-party kexts enabled in the same boot

I list these because they are part of the working configuration. The project links credit their upstream authors. Their full source trees are not duplicated here; the small VirtualSMC SDK subset used by SurfaceNativeALS is included with its license notice. Version numbers describe the components loaded on my laptop.

| Component | Loaded version | Role | Upstream project |
| --- | ---: | --- | --- |
| Lilu | 1.7.2 | Kext plugin framework used by several drivers. | [acidanthera/Lilu](https://github.com/acidanthera/Lilu) |
| NootedRed | 0.9.0 | Renoir integrated graphics support. | [GitHub source archive](https://github.com/ChefKissInc/NootedRed) (archived; moved to [git.chefkiss.dev/AppleHax/NootedRed](https://git.chefkiss.dev/AppleHax/NootedRed)) |
| NVMeFix | 1.1.3 | NVMe compatibility and power handling. | [acidanthera/NVMeFix](https://github.com/acidanthera/NVMeFix) |
| VirtualSMC | 1.3.8 | SMC compatibility layer. | [acidanthera/VirtualSMC](https://github.com/acidanthera/VirtualSMC) |
| AMDRyzenCPUPowerManagement | 0.7.9 | Third-party CPU power-management dependency. | [trulyspinach/SMCAMDProcessor](https://github.com/trulyspinach/SMCAMDProcessor) |
| ForbiddenItlwm | 0.7.0 | Intel AX200 Wi-Fi. | [retropineaple/ForbiddenItlwm](https://github.com/retropineaple/ForbiddenItlwm), based on [OpenIntelWireless/itlwm](https://github.com/OpenIntelWireless/itlwm) |
| IntelBluetoothFirmware | 2.5.3 | Intel Bluetooth firmware support. | [OpenIntelWireless/IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware) |
| BlueToolFixup | 2.7.2 | Bluetooth support for current macOS versions. | [acidanthera/BrcmPatchRAM](https://github.com/acidanthera/BrcmPatchRAM) |
| BTLEAdvFixup | 0.9.9 | Bluetooth Low Energy advertising used by AirDrop. | [retropineaple/ForbiddenItlwm](https://github.com/retropineaple/ForbiddenItlwm) |
| VoodooHDA | 3.7.1 | Audio driver. | [CloverHackyColor/VoodooHDA](https://github.com/CloverHackyColor/VoodooHDA) (upstream; local speaker patch match is unverified) |
| VoodooGPIO | 1.1 | GPIO support for the Surface input stack. | [VoodooI2C/VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) |
| VoodooI2C | 2.9.1 | I2C input transport. | [VoodooI2C/VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) |
| VoodooI2CServices | 1.0 | I2C support services. | [VoodooI2C/VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) |
| VoodooI2CHID | 1.0 | HID devices on the I2C input stack. | [VoodooI2C/VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) |
| VoodooInput | 1.1.6 | macOS input-device interface. | [VoodooI2C/VoodooI2C](https://github.com/VoodooI2C/VoodooI2C) |
| USBToolBox and UTBMap | Version not recorded here | USB mapping and port definitions for this machine. | [USBToolBox/kext](https://github.com/USBToolBox/kext); UTBMap is machine-specific. |

The OpenCore configuration file, full EFI, generated kext bundles, Apple graphics binaries and machine-specific USB map are not included. The inventory above describes the 26 enabled kernel entries; disabled entries are not part of the current profile.
