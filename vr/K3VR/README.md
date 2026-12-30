# K3XPC VR for Windows

This mod adds seated, single-player OpenXR support to [K3XPC 1.2.1](https://github.com/dodoflump/K3XPC/releases/tag/v1.2.1). It uses the game's own stereoscopic views. Aim with either controller or your headset. Menus, movies and scripted scenes use a floating screen.

## Install

Use 64-bit Windows 10 or 11, an AVX2 CPU, a Vulkan graphics driver and a writable folder. Use your own Killzone 3 game and update 1.14. This release targets the European BCES01007 layout. It expects already readable files. It includes no game data, translated game module, firmware, or decryption tool.

Extract **K3XPC-1.2.1-vr.2-win64.zip**. Keep **Play Killzone 3 VR.cmd** beside **K3VR**. Choose one layout below.

### Existing PC folder

Extract into your game directory. The top level should look like this.

```text
Killzone VR Settings.exe
Killzone VR Settings.exe.config
Play Killzone 3 VR.cmd
K3VR/
game/
  EBOOT.elf
  main/PARAM.SFO
  main/USRDIR/data_ps3.psarc.dec
  main/USRDIR/MOVIES/
  patch/TROPDIR/
  patch/USRDIR/patch_data_ps3_sp/
  patch/USRDIR/patch_data_ps3_mp/
  hdd0/game/BCES01007/USRDIR/added_data_ps3.psarc.edat.dec
```

The launcher prepares a local directory using hard links where possible. Treat these links as read-only. Keep extra disk space available for copies on filesystems that do not support hard links. The mod keeps the original executable and its settings separate.

### Extracted disc and update

If your files have the standard extracted names, place them directly under the following paths. This bypasses the PC folder import. Use the existing USRDIR subdirectories and retain the other files from your own copy.

```text
K3VR/Local/Data/
  Disc/PS3_GAME/PARAM.SFO
  Disc/PS3_GAME/USRDIR/data_ps3.psarc
  Disc/PS3_GAME/USRDIR/MOVIES/
  BCES01007/PARAM.SFO
  BCES01007/TROPDIR/
  BCES01007/USRDIR/EBOOT.elf
  BCES01007/USRDIR/added_data_ps3.psarc
  BCES01007/USRDIR/patch_data_ps3_sp/
  BCES01007/USRDIR/patch_data_ps3_mp/
```

## Choose your aiming hand

Open **Killzone VR Settings.exe** next to the VR folder. The app needs .NET Framework 4.8. It detects both games if the folders are siblings named `Killzone2_PC` and `Killzone3_PC`. Either installation also works alone. Choose a launch profile first, then adjust resolution per eye and the game FPS limit. **Save** and **Play** remember the current game’s choices in `K3VR/Local/VRSettings.ini`. The first launch defaults to the simulator and right controller.

- **Right controller** points the weapon. The right trigger fires and the left trigger operates the sights.
- **Left controller** points the weapon. The left trigger fires and the right trigger operates the sights.
- **Headset** ties aim to your view. The right trigger fires. Stick functions stay the same in all three modes.

With a tracked controller on foot, look around freely and use the **green dot** in the headset to aim. The original HUD can still show a centered crosshair. This tracks the controller’s direction. The game still owns the gun position, rotation limits and animations. If tracking drops, the game uses head aim. Press F7 or click both sticks to recenter. Vehicles, scripted sequences and scopes can behave differently. Use the headset mode of aiming if a scene requires centered sights.

**Play Killzone 3 VR.cmd** continues to default to head aim independently of the app. To select a hand from the command line, run `"Play Killzone 3 VR.cmd" -Mode Headset -Aim Left`. Valid values are `Right`, `Left` and `Head`.

In the simulator, enter gameplay, open PowerShell in `K3VR` and run the following with right-hand aim selected. Hand angles in the simulator are relative to the simulated headset.

```powershell
.\Set-Pose.ps1 -Yaw 0 -Pitch 0 -Hand Right
.\Set-Pose.ps1 -Hand Right -HandYaw 16 -HandPitch -7 -Fire
.\Set-Pose.ps1 -Yaw -10 -Hand Right -HandYaw 26 -HandPitch -7
```

## Start playing

Select **Play** in the app or run **Play Killzone 3 VR.cmd** for the console presets. The first launch compiles a game module and prepares shaders. This can take half an hour or longer. If using the console, keep it open. The launcher also works with a separate writable game directory via `-GameRoot`. Use a fresh installation for a different copy.

| Key | Preset | Requested pixels per eye | Game limit |
| --- | --- | ---: | ---: |
| 1 | Simulator | 960 × 540 | 60 fps |
| 2 | Headset | 2560 × 1440 | 90 fps |
| 3 | RTX 5090 | 3840 × 2160 | 100 fps |

**Simulator** runs the bundled OpenXR runtime for this process only. Use the game window for keyboard input. The second window shows both eyes.

**Headset** uses the active Windows OpenXR runtime. Connect the headset, check tracking and start the runtime first. For a Vision Pro experiment, one option is [ALVR visionOS](https://github.com/alvr-org/alvr-visionos) with ALVR and SteamVR on Windows. Select SteamVR as the OpenXR runtime when using that route. Check the streamer's own refresh and delivery settings. Physical headsets, streaming and 5090 performance remain unverified.

Choose a language and start a single-player campaign. The immersive view begins when the game allows camera control. During a movie, press Enter to request a skip and confirm when offered. The engine can fall back to flat movies when the matching stereo movies are unavailable.

## Controls

Use K3XPC's normal gamepad, mouse or keyboard, or try the OpenXR Touch and Index bindings with the default game layout. A runtime exposing only the simple controller profile provides limited menu input. Use a gamepad in that case.

| Action | OpenXR input |
| --- | --- |
| Walk, turn | Left stick, right stick |
| Fire, aim down sights | Firing trigger, opposite trigger |
| Cover, grenade | Left grip, right grip |
| Jump or confirm, interact or go back | Right A, right B |
| Reload, switch weapon | Left X, left Y (left A, left B on Index) |
| Sprint, melee | Left stick click, right stick click |
| D-pad | Both grips plus right stick |
| Pause | Left menu or right A and B together |
| Reset the head baseline | F7 or both stick clicks |

Stick turns add to head aim. The game retains its pitch limits. The compositor handles roll. Positional leaning is unsupported. Use seated play. Stop if tracking, depth or frame delivery feels uncomfortable.

## Adjust resolution and depth

The game draws a stereo pair in a packed surface. At game height 2160, each eye starts at 1920 × 2160 and expands to 3840 × 2160. The headset runtime may cap the requested dimensions. The 100 fps setting controls the game limit. The headset and streamer control refresh, encoding and transport.

From a command prompt in the folder containing the main launcher, try these examples.

```bat
"Play Killzone 3 VR.cmd" -Mode Headset -Height 1080 -EyeWidth 1920 -Rate 90
"Play Killzone 3 VR.cmd" -Mode Headset -Cinema
"Play Killzone 3 VR.cmd" -Mode 5090 -Height 1440
"Play Killzone 3 VR.cmd" -Mode Simulator -SetupOnly
```

- `-SwapEyes` reverses eye order. Check depth before playing. The game controls stereo separation and convergence.
- `-Fov 110` sets the horizontal projection angle. Values from 80 to 135 are accepted. A wide headset field of view can expose the edges of the game image.
- `-Cinema` keeps the screen view during gameplay. `-Mute` suppresses game audio.
- `-FullEyes` doubles both internal dimensions for supersampling. At game height 2160 this requests 7680 × 4320 internally. This experimental mode can use substantial memory and GPU time.
- `-Rebuild` reruns local compilation. The normal save directory is `K3VR/Local/userdata`. Back it up before replacing an installation.

## Diagnostics

Open **K3VR/Measure VR.cmd** after playing for at least a minute. **Unique** counts fresh game frames submitted to OpenXR. **XR** includes repeated frames. Check the headset streamer's own measurements too. Read [the validation notes](TESTS.md) for the measured results.

In `K3VR/Local/play.log`, search for `K3VR:`. Session state 5 means focused. Look for `projection stereo=1` in gameplay. If the log reports desktop fallback, check the active OpenXR runtime, headset connection and Vulkan adapter. Try a lower game height if the camera falls behind or flips between modes during stalls.

To test without a headset, enter gameplay in the simulator. Run these commands from the K3VR directory. The first turns the head. The second returns to neutral. The third exercises forward movement for 1.2 seconds and releases the stick automatically.

```bat
powershell.exe -NoProfile -ExecutionPolicy Bypass -File Set-Pose.ps1 -Yaw 20 -Pitch 10
powershell.exe -NoProfile -ExecutionPolicy Bypass -File Set-Pose.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File Set-Pose.ps1 -Stick Left -StickY 1 -Milliseconds 1200
```

## Credits

The underlying port and game build tools are from [dodoflump/K3XPC](https://github.com/dodoflump/K3XPC). This fork uses the [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK) and a patched [OpenXR Simulator](https://github.com/elliotttate/OpenXR-Simulator). Third-party notices accompany the binaries. This is an unofficial community project.
