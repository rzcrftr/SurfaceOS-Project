# SurfaceSleepBridge

I use this Lilu plugin as part of my Soft Sleep workaround. It cooperates with SurfaceRenoirPower to reduce component activity and turn off the display.

This does not make normal macOS sleep work. The plugin hooks a private XNU power-event function and checks a signature for the tested Sequoia kernel, so it is tied to the target build. I developed the custom code with AI assistance. Its build dependencies are not included here.
