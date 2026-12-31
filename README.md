# Killzone 3 VR · K3XPC-vr

**Killzone 3’s original 3D TV mode already draws a separate view for each eye.** This unofficial Windows OpenXR mod sends those views to your headset and adds head tracking and independent controller aiming. Keep your weapon pointed at a target while you look around, or aim by looking where you want to shoot.

**[Download the Windows x64 ZIP](https://github.com/jfbobier/K3XPC-vr/releases/download/v1.2.1-vr.3/K3XPC-1.2.1-vr.3-win64.zip)** · [Latest release and checksum](https://github.com/jfbobier/K3XPC-vr/releases/latest) · [Quest controls](#meta-quest-touch-controls) · [Detailed setup](vr/K3VR/README.md)

## Before you start

- Bring your own **European Killzone 3 (BCES01007)** and **update 1.14**. The ZIP includes the VR version of the PC port, launcher, build tools and simulator. It contains no game files.
- Use 64-bit Windows 10 or 11, an AVX2 processor, a Vulkan graphics driver and .NET Framework 4.8. For headset play, connect your headset and controllers and start your active Windows OpenXR runtime.
- **No headset yet?** The bundled **Simulator** shows both eyes on your monitor. Use the game window for input. You can [simulate head turns and hand aiming](vr/K3VR/README.md#choose-your-aiming-hand) too.

## From download to your first firefight

1. Extract the whole ZIP into your writable game folder. With an [existing PC installation](vr/K3VR/README.md#existing-pc-folder), `Killzone VR Settings.exe`, `K3VR` and `game` should sit side by side. If your files are arranged by disc and update, use the [second layout](vr/K3VR/README.md#extracted-disc-and-update).
2. Open **Killzone VR Settings.exe** from the Killzone 3 folder. Select **Killzone 3**. The app starts in **Simulator** on first use. For VR, switch **Launch profile** to **OpenXR headset** before setting **Resolution per eye** and **Game FPS**.
3. Under **Aim with**, choose **Right controller** (default), **Left controller** or **Headset**. Start with **Packed stereo**. Click **Play Killzone 3** to save and launch. The first local build and shader preparation can take 30 minutes or longer.
4. For a quick test, start an offline **Botzone** match and spawn. Face forward and press **F7**. With controller aim, point the **green dot** at a wall and fire. Turn your head while keeping the controller steady. Your view should move while your aim stays on the wall.

**Playing the campaign?** Menus, movies and scripted sequences appear on a floating screen. The view opens up when you gain camera control. Movies can fall back to 2D. When aiming by hand, follow the green dot even if the game’s crosshair stays centered. Play seated. Tracking is rotational. Leaning forward or reaching out won’t move the camera or gun.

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

## Tune the picture for your headset

| Launcher setting | What it changes |
| --- | --- |
| **Packed stereo** (default) | Expands each eye from half the requested width. Start here for the lowest GPU load. |
| **Full-width stereo** | Draws the full horizontal detail for each eye. Try this first if distant targets look soft. |
| **Supersampling** | Doubles the vertical resolution of Full-width stereo. It draws twice as many scene pixels as Full-width stereo. |
| **Match headset IPD** | Uses the eye spacing reported by OpenXR for the world. The weapon keeps its original depth. |
| **Fit view and HUD to lenses** | Adjusts each eye’s view and moves the HUD inward. Try this if the ammo counter or radar is cut off. Text can get smaller. |

Eye spacing and lens fit are off by default. Try them one at a time. If you upgraded from vr.2, your old Full-width selection now appears as **Supersampling**.

![Killzone 3 launcher with right controller aim, Full-width stereo, headset IPD and lens fit selected](vr/launcher/settings.png)

The RTX 5090 example above requests 3840 × 2160 per eye and caps the game at 100 FPS. To check actual performance, play for a minute and run `K3VR/Measure VR.cmd`. **Unique** counts fresh game frames. **XR** also counts repeated frames.

## If something feels wrong

- **Only the monitor shows the game.** Check the launch profile, connect the headset before launching and confirm the Windows OpenXR runtime is active.
- **The weapon follows my head.** Check that your chosen controller is tracking. The mod falls back to head aim if tracking drops. The separate `Play Killzone 3 VR.cmd` menu defaults to head aim and Packed stereo.
- **The game won’t start.** Check `K3VR/Local/build.log` for setup errors and `K3VR/Local/play.log` for runtime errors. Back up `K3VR/Local/userdata` before upgrading. Share only relevant log lines with personal paths removed.

[Simulator tests](vr/K3VR/TESTS.md) covered the campaign opening and Botzone on a Radeon 780M. Physical headsets, Touch controllers, Vision Pro streaming and RTX 5090 performance still need testing.

## Credits and development

Built on [K3XPC 1.2.1](README-upstream.md) by [dodoflump](https://github.com/dodoflump/K3XPC), with the [Khronos OpenXR loader](https://github.com/KhronosGroup/OpenXR-SDK) and a patched [OpenXR Simulator](https://github.com/elliotttate/OpenXR-Simulator).

[Build from source](vr/BUILD.md) · [Resolution and command-line options](vr/K3VR/README.md#adjust-resolution-and-depth) · [Killzone 2 VR](https://github.com/jfbobier/K2XPC-VR)
