# K3XPC VR

A Windows OpenXR mod for seated, single-player Killzone 3. This community fork of [dodoflump/K3XPC 1.2.1](https://github.com/dodoflump/K3XPC/releases/tag/v1.2.1) sends the game's own stereo views to OpenXR. Aim with the right or left controller while looking around, or use head aim.

**[Download the Windows x64 release](https://github.com/jfbobier/K3XPC-vr/releases/latest)** · [Installation and controls](vr/K3VR/README.md) · [Test results](vr/K3VR/TESTS.md) · [Build from source](vr/BUILD.md)

## Quick start

1. Use your own game and update 1.14. This release targets the European BCES01007 layout. The release includes no game files.
2. Extract **K3XPC-1.2.1-vr.3-win64.zip** next to your existing `game` directory, or follow the [extracted disc instructions](vr/K3VR/README.md#extracted-disc-and-update). Keep the launcher next to the K3VR folder.
3. Run **Killzone VR Settings.exe** (.NET Framework 4.8). Choose Simulator, Headset or RTX 5090. Choose resolution, FPS cap and aiming hand. For the new options, select **Full-width stereo**, **Match headset IPD** and **Fit view and HUD to lenses** in the Killzone 3 launcher. Press Play. Allow time for the first local game build and shader compilation.
4. Start a single-player campaign. The floating screen switches to an immersive view when the game allows camera control. Press **F7** to recenter.

The launchers support a normal gamepad, keyboard and mouse, plus OpenXR Touch and Index bindings. The selected hand fires, the other trigger operates the sights. Right is the default. Use the green dot to aim on foot. The console launcher still defaults to head aim. Tracking controls orientation only.

## What has been tested

The opening campaign was tested on a Radeon 780M through the OpenXR Simulator. Simulated head turns moved the soldier's aim. In Botzone the simulated right controller aimed and fired off-center while head turns moved the view independently. Menus, pause and movie fallback were exercised. A physical headset, physical motion controllers and Apple Vision Pro streaming still need validation.

The 5090 preset requests 3840 × 2160 per eye and a game limit of 100 fps. The default Packed stereo mode expands 1920 × 2160 to the requested width. Full-width stereo draws 3840 × 2160 per eye on a 7680 × 2160 scene surface. This halves the scene pixel count compared with the previous 7680 × 4320 supersampling option. The game still uses lower-resolution effects and the runtime can cap the output. Actual performance on a 5090 is unknown. The included **Measure VR.cmd** separates fresh game frames from repeated submissions.

## Project history

The original port, recompiler, renderer and game build tools are by [dodoflump](https://github.com/dodoflump/K3XPC). See the [upstream README](README-upstream.md) for the original desktop features and benchmarks. VR builds use the [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK) and a patched [OpenXR Simulator](https://github.com/elliotttate/OpenXR-Simulator). This fork distributes Windows VR builds only.

For issues, include your GPU, driver, OpenXR runtime, headset and a short excerpt of the `K3VR:` log lines. Remove personal paths and keep your game files, saves and locally compiled game module private.
