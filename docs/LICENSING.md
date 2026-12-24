# Licensing

I have not chosen one license for the whole project. My custom source was developed with AI assistance, and some folders also contain third-party code or build against third-party SDKs. Each component keeps its own license notice.

The VirtualSMC SDK notice remains in [`drivers/SurfaceNativeALS/sdk`](../drivers/SurfaceNativeALS/sdk/). The OpenGL provider depends on Apple system components that are not included here. Third-party kexts listed in the component table remain under their upstream licenses and are not copied into this repository.

The Renoir graphics diagnostics include a firmware-reference table matched against the NootedRed build on my system. Check NootedRed's license and source before reusing that table or the related diagnostics.

Before redistributing a component, check its upstream source and license. Do not assume that the absence of a project-wide license makes every file freely reusable.
