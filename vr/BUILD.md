# Build the Windows VR runtime

The fork contains the OpenXR bridge in `runtime/src/k3vr.inl` and hooks in K3XPC's Vulkan renderer, input handlers, settings and game clock. The game module is compiled locally by each player. You can build the release without any game files.

## Build environment

Use an x64 Visual Studio developer shell, MSVC build tools, Windows SDK, CMake 3.25 or later, Ninja, Git, the Vulkan SDK with glslc and SPIR-V headers, Python 3.11 or later and the .NET Framework 4.8 developer pack. Use the clang-cl and lld-link from the official K3XPC 1.2.1 Windows ZIP. That package also supplies the SDK and tools used to build a player's game module.

The commands below start in the parent of the K3XPC-vr checkout. Save [K3XPC-1.2.1.zip](https://github.com/dodoflump/K3XPC/releases/download/v1.2.1/K3XPC-1.2.1.zip) there. Verify that the upstream SHA-256 matches before running the compiler.

```powershell
$stock = 'K3XPC-1.2.1.zip'
if ((Get-FileHash $stock).Hash -ne '05fe185f190fc95b6a0e067220d9052c13f07081c587c1e98ae1dc5cbfacd180') { throw 'Unexpected upstream ZIP' }
Expand-Archive $stock -DestinationPath stock
$env:Path = "$PWD\stock\K3XPC\toolchain\llvm\bin;" + $env:Path
git clone https://github.com/KhronosGroup/OpenXR-SDK.git
git -C OpenXR-SDK checkout --detach 955db1688a7e783c24a3a6bf48f9ebef203715b9
git clone https://github.com/elliotttate/OpenXR-Simulator.git
git -C OpenXR-Simulator checkout --detach 692a66de570189b29c684f48c6ef306a07d5764f
git -C OpenXR-Simulator apply --ignore-space-change ../K3XPC-vr/vr/simulator.patch
```

## Compile

```powershell
cmake -S OpenXR-SDK -B xrloader -G Ninja -DCMAKE_BUILD_TYPE=Release -DDYNAMIC_LOADER=ON -DBUILD_TESTS=OFF -DBUILD_API_LAYERS=OFF -DBUILD_WITH_SYSTEM_JSONCPP=OFF
cmake --build xrloader --target openxr_loader
cmake -S OpenXR-Simulator -B sim-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DSIMXR_BUILD_FRAMETIME_VIEWER=OFF
cmake --build sim-build
cmake -S K3XPC-vr -B K3XPC-vr/build/xr -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DK2XPC_PACKAGE=ON '-DCMAKE_CXX_FLAGS=-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH /EHsc'
cmake --build K3XPC-vr/build/xr --target kz2
```

Set `VULKAN_SDK` to the Windows SDK root. If the loader lives elsewhere, set `K3VR_OPENXR_INCLUDE` and `K3VR_LOADER_DIR` at CMake configuration. The latter must contain the loader DLL and import library.

For the Windows release, glslc in Arch WSL compiled the utility shader include from `runtime/src/gpu/glsl/make.cmake`. To use such an include, pass `-DK3VR_SHADER_INCLUDE=<absolute path to util_shaders.inc>`. Regenerate it when changing shaders. With a complete Windows Vulkan SDK leave this option unset to build the shaders automatically.

## Create the release ZIP

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File K3XPC-vr/vr/launcher/Build.ps1
python K3XPC-vr/vr/package.py --stock K3XPC-1.2.1.zip --xr OpenXR-SDK --simulator OpenXR-Simulator/bin/openxr_simulator.dll --out dist
```

The packager verifies the stock ZIP and selects the SDK, build tools, compiler and notices from it. It adds the VR executable, loader, simulator and explicit launcher files. It never traverses a player's installation. Verify the ZIP and SHA-256 file and follow the [installation guide](K3VR/README.md) in an empty folder.

The launcher build invokes the Windows Framework compiler and runs a save and reload test in a temporary profile under `build/launcher`. An installed Microsoft.NETFramework.ReferenceAssemblies.net48 NuGet package can supply the compiler references instead of a developer pack.

## Implementation notes

- The launcher passes `-Aim Right`, `-Aim Left` or `-Aim Head` to the PowerShell script. The runtime reads `KZ_VR_AIM` (1, 2 or 0). When a hand is available, the game receives its aim orientation. The renderer removes the hand offset from the view and places the green marker in the projection. Dropped tracking falls back to the headset.

- K3XPC keeps its original OpenXR-independent game module ABI. The Vulkan backend selects the runtime's graphics adapter and imports the required instance and device extensions. It copies each game eye before desktop composition. The source packs rows 0–719 and 750–1469 of 1472 at base resolution.
- The XR loop waits for predicted display times on a separate thread. The game and XR share the Vulkan queue and serialize submissions on the same mutex. The loop can submit a previous frame when no new game frame is available.
- Player-one look input consumes changes in head yaw and pitch. The existing late camera correction takes another sample. The game retains its own camera limits and convergence. Screen layers handle menus and movie playback.
- `K3VR_WIDE` doubles horizontal scene density while keeping the logical camera and post-processing aspect at 16:9. `K3VR_FULL` retains the older two-axis supersampling mode. The bridge splits the native 640 × 1472 packed surface at its scaled eye boundaries.
- `K3VR_AUTO_IPD` reads OpenXR view positions. `K3VR_IPD` overrides the measurement in millimeters. The existing matrix hook in `kz3_aspect.cpp` captures the center and right basis, validates each transient eye frustum, and changes only the lateral offset of its world position. The player profile and first-person camera remain untouched.
- `KZ_VR_LENS` maps the headset's angular bounds to pixel rectangles with a reprojection margin. The renderer adjusts flat blended HUD draws in each half-width viewport, including their scissor rectangles, using the common angular coverage of both eyes. The separate aim marker uses the original projection coordinates.
- The launcher checks both games' saved settings. Old K3 `Extra=1` profiles select supersampling. The two optical switches and horizontal-only mode have independent keys.
- The simulator patch implements bounded thumbstick commands and releases an extra reference to the preview swapchain during teardown. Its MIT license accompanies the patch under K3VR/Simulator.
