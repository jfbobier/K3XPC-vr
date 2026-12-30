# K3XPC VR

A Windows OpenXR preview for seated, single-player Killzone 3. This community fork of [dodoflump/K3XPC 1.2.1](https://github.com/dodoflump/K3XPC/releases/tag/v1.2.1) sends the game's own stereo views to OpenXR. Turn your head to aim, walk with the left stick and turn with the right.

**[Download the Windows x64 preview](https://github.com/jfbobier/K3XPC-vr/releases/tag/v1.2.1-vr.1)** · [Installation and controls](vr/K3VR/README.md) · [Test results](vr/K3VR/TESTS.md) · [Build from source](vr/BUILD.md)

## Quick start

1. Use your own game and update 1.14. This preview targets the European BCES01007 layout. The release includes no game files.
2. Extract **K3XPC-1.2.1-vr.1-win64.zip** next to your existing `game` directory, or follow the [extracted disc instructions](vr/K3VR/README.md#extracted-disc-and-update). Keep the launcher next to the K3VR folder.
3. Run **Play Killzone 3 VR.cmd**. Choose **1** for the included simulator, **2** for a connected OpenXR headset or **3** for the experimental RTX 5090 profile. Allow time for the first local game build and shader compilation.
4. Start a single-player campaign. The floating screen switches to an immersive view when the game allows camera control. Press **F7** to recenter.

The launchers support a normal gamepad, keyboard and mouse, plus OpenXR Touch and Index bindings. The right trigger fires and the left trigger aims down sights. Head motion controls yaw and pitch. Positional leaning and independent hand aiming are outside this preview.

## What has been tested

The opening campaign was tested on a Radeon 780M through the OpenXR Simulator. Simulated head turns moved the soldier's aim. Simulated sticks and trigger reached the game. Menus, pause and movie fallback were exercised. A physical headset, physical motion controllers and Apple Vision Pro streaming still need validation.

The 5090 preset requests 3840 × 2160 per eye and a game limit of 100 fps. Each eye normally starts at 1920 × 2160 before horizontal upscaling. Actual performance on a 5090 is unknown. The included **Measure VR.cmd** separates fresh game frames from repeated submissions.

## Project history

The original port, recompiler, renderer and game build tools are by [dodoflump](https://github.com/dodoflump/K3XPC). See the [upstream README](README-upstream.md) for the original desktop features and benchmarks. VR builds use the [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK) and a patched [OpenXR Simulator](https://github.com/elliotttate/OpenXR-Simulator). This fork distributes a Windows VR preview only.

For issues, include your GPU, driver, OpenXR runtime, headset and a short excerpt of the `K3VR:` log lines. Remove personal paths and keep your game files, saves and locally compiled game module private.
