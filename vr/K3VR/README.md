# K3XPC VR for Windows

This mod adds seated, single-player OpenXR support to [K3XPC 1.2.1](https://github.com/dodoflump/K3XPC/releases/tag/v1.2.1). It uses the game's own stereoscopic views. Aim with either controller or your headset. Menus, movies and scripted scenes use a floating screen.

## Install

Use 64-bit Windows 10 or 11, an AVX2 CPU, a Vulkan graphics driver, .NET Framework 4.8 and a writable folder. Use your own Killzone 3 game and update 1.14. This release targets the European BCES01007 layout. It expects already readable files. It includes no game data, translated game module, firmware, or decryption tool.

Extract [K3XPC-1.2.1-vr.3-win64.zip](https://github.com/jfbobier/K3XPC-vr/releases/latest). Keep **Killzone VR Settings.exe**, its configuration file and **Play Killzone 3 VR.cmd** beside **K3VR**. Choose one layout below.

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

Open **Killzone VR Settings.exe** next to the VR folder. It detects both games if the folders are siblings named `Killzone2_PC` and `Killzone3_PC`. Either installation also works alone. Choose a launch profile first, then adjust resolution per eye and the game FPS limit. **Save** and **Play** remember the current game’s choices in `K3VR/Local/VRSettings.ini`. The first launch defaults to **Simulator** and **Right controller**. Switch **Launch profile** to **OpenXR headset** for a connected headset. The **Headset** button under **Aim with** changes how you aim.

- **Right controller** points the weapon. The right trigger fires and the left trigger operates the sights.
- **Left controller** points the weapon. The left trigger fires and the right trigger operates the sights.
- **Headset** ties aim to your view. The right trigger fires. Stick functions stay the same in all three modes.

With a tracked controller on foot, look around freely and use the **green dot** in the headset to aim. The original HUD can still show a centered crosshair. The green dot tracks the controller’s direction. The game still owns the gun position, rotation limits and animations. If tracking drops, the game uses head aim. Face forward and press **F7** or click both sticks together to recenter. Vehicles, scripted sequences and scopes can behave differently. Use the headset mode of aiming if a scene requires centered sights.

**Play Killzone 3 VR.cmd** continues to default to head aim independently of the app. To select a hand from the command line, run `"Play Killzone 3 VR.cmd" -Mode Headset -Aim Left`. Valid values are `Right`, `Left` and `Head`.

To try this on a monitor, choose **Simulator** and **Right controller**. Spawn in **Botzone** and open PowerShell in `K3VR`. Run the commands one at a time. The second fires to your right. The third turns your head left while keeping the weapon pointed at the same spot. The simulator measures hand angles relative to the headset.

```powershell
.\Set-Pose.ps1 -Yaw 0 -Pitch 0 -Hand Right
.\Set-Pose.ps1 -Hand Right -HandYaw 16 -HandPitch -7 -Fire
.\Set-Pose.ps1 -Yaw -10 -Hand Right -HandYaw 26 -HandPitch -7
```

## Start playing

Select **Play Killzone 3** in the app or run **Play Killzone 3 VR.cmd** for the console presets. The first launch compiles a game module and prepares shaders. This can take half an hour or longer. If using the console, keep it open. The launcher also works with a separate writable game directory via `-GameRoot`. Use a fresh installation for a different copy.

| Key | Preset | Requested pixels per eye | Game limit |
| --- | --- | ---: | ---: |
| 1 | Simulator | 960 × 540 | 60 fps |
| 2 | Headset | 2560 × 1440 | 90 fps |
| 3 | RTX 5090 | 3840 × 2160 | 100 fps |

**Simulator** runs the bundled OpenXR runtime for this process only. Use the game window for keyboard input. The second window shows both eyes.

**Headset** uses the active Windows OpenXR runtime. Connect the headset, check tracking and start the runtime first. For a Vision Pro experiment, one option is [ALVR visionOS](https://github.com/alvr-org/alvr-visionos) with ALVR and SteamVR on Windows. Select SteamVR as the OpenXR runtime when using that route. Check the streamer's own refresh and delivery settings. Physical headsets, streaming and 5090 performance remain unverified.

To test quickly, start an offline **Botzone** match. Once you spawn, face forward and recenter. With either hand selected, point at a wall and fire at the green dot. Keep your hand steady while you turn your head to check independent aiming.

For the story, choose a language and start a single-player campaign. The immersive view begins when the game allows camera control. During a movie, press Enter to request a skip and confirm when offered. The engine can fall back to flat movies when the matching stereo movies are unavailable.

## Meta Quest Touch controls

**Right controller · A / B** &nbsp; **Left controller · X / Y**

Use the default in-game layout. The last column translates the PlayStation prompts you’ll see on screen.

| Quest input | Action | Game button |
| --- | --- | --- |
| Right **A** | Confirm in menus or jump | Cross (×) |
| Right **B** | Go back or interact | Circle (○) |
| Left **X** | Reload or pick up a weapon | Square (□) |
| Left **Y** | Switch weapon | Triangle (△) |
| Left stick / right stick | Move / turn | Left stick / right stick |
| Click left stick / click right stick | Sprint / melee | L3 / L1 |
| Right trigger / left trigger | Fire / aim down sights (default) | R1 / R3 |
| Left grip / right grip | Crouch or take cover / throw grenade | L2 / R2 |
| Hold both grips and move the right stick | Choose a direction | D-pad |
| Left Menu button or right **A + B** together | Pause or resume | Start |
| Click both sticks together or press **F7** | Recenter tracking | VR shortcut |

Selecting **Left controller** under **Aim with** swaps the triggers. The left trigger fires and the right trigger operates the sights. The face buttons, grips and sticks keep their usual functions. With **Headset** aim, look at your target and fire with the right trigger.

On Valve Index, left A and B take the place of X and Y. A gamepad or keyboard and mouse also work.

Stick turns add to head aim. The game retains its pitch limits. The compositor handles roll. Positional leaning is unsupported. Use seated play. Stop if tracking, depth or frame delivery feels uncomfortable.

## Adjust resolution and depth

Use **Killzone VR Settings.exe** from the Killzone 3 folder. The latest version can also launch a neighboring Killzone 2 VR installation. Older copies of the settings app do not know about the new Killzone 3 options. To upgrade, close the game and launcher, back up `K3VR\Local`, and merge the ZIP into your existing game folder. Keep the local module, data, profile and shader caches.

The 5090 profile requests 3840 × 2160 per eye at a 100 FPS game cap. The table shows the nominal source resolution before the OpenXR handoff.

| Launcher selection | Internal scene | Source per eye | Command option |
| --- | --- | --- | --- |
| Packed stereo (default) | 3840 × 2160 | 1920 × 2160 | None |
| Full-width stereo | 7680 × 2160 | 3840 × 2160 | `-FullWidth` |
| Supersampling | 7680 × 4320 | 3840 × 4320 | `-FullEyes` |

**Full-width stereo** doubles horizontal sampling while preserving the game's 16:9 camera. It draws half the scene pixels of Supersampling. Existing saved Full-width settings from vr.2 retain their previous rendering behavior under the new name **Supersampling**. Choose the new Full-width setting for the lighter path. If memory or frame rate is limited, try Packed stereo or lower the resolution. Some effects still render at lower resolutions. OpenXR can limit the image dimensions, and the streamer and headset determine the delivered rate.

Both new optics controls are optional and off by default.

- **Match headset IPD** (`-AutoIPD`) sets the distance between the world cameras from valid OpenXR eye positions in the 40–80 mm range. The game uses its native depth until a valid sample arrives, then holds the last valid value if tracking is briefly lost. A manual `-IPD 63` in millimeters takes precedence. The weapon retains its native first-person depth. The game controls convergence. Your saved 3D TV settings stay unchanged.
- **Fit view and HUD to lenses** (`-FitView`) submits separate projection bounds for each eye. It keeps the world at its original angular scale and fits flat HUD elements inside both eyes' common view. This can reduce text size. The green aim marker keeps its world direction. Disable this option if the HUD becomes difficult to read. The game camera limits how much of a wide headset's view can be filled.

These modes are experimental. Test the fit and world scale on your headset before extended play. Tracking controls orientation only.

From a command prompt in the folder containing the main launcher, try these examples.

```bat
"Play Killzone 3 VR.cmd" -Mode Headset -Height 1080 -EyeWidth 1920 -Rate 90
"Play Killzone 3 VR.cmd" -Mode Headset -Cinema
"Play Killzone 3 VR.cmd" -Mode 5090 -FullWidth -AutoIPD -FitView -Aim Right
"Play Killzone 3 VR.cmd" -Mode Simulator -FullWidth -IPD 63 -FitView -Aim Left
"Play Killzone 3 VR.cmd" -Mode Simulator -SetupOnly
```

- `-SwapEyes` reverses eye order. Check depth before playing.
- `-Fov 110` sets the horizontal projection angle. Values from 80 to 135 are accepted. A wide headset field of view can expose the edges of the game image.
- `-Cinema` keeps the screen view during gameplay. `-Mute` suppresses game audio.
- Use only one of `-FullWidth` and `-FullEyes`. The command menu defaults to Packed stereo with the game’s original eye spacing and the full frame.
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
