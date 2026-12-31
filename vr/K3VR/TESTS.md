# OpenXR validation

## 1.2.1-vr.3 optics and rendering

Windows, Radeon 780M, bundled OpenXR simulator, native stereo, offline Botzone and separate test saves. These checks cover the PC renderer and simulated tracking. The headset's optical alignment, controller feel, Vision Pro streaming and RTX 5090 performance remain unverified.

- **Match headset IPD** read 64.00 and 70.00 mm in separate runs. On foot, native world-eye offsets near ±35.7 mm became ±32.0 mm and ±35.0 mm respectively. The game-generated first-person weapon depth was unchanged.
- **Fit view and HUD to lenses** gave each eye a 777 × 540 region of a 960 × 540 source with horizontal origins of 0 and 183. The common HUD scale was 0.588. Both views showed the map, score and ammunition. The green marker followed the right controller. Firing reduced ammunition from 192 to 189. A 10° simulated head turn moved the view from −88.42° to −78.42° while weapon yaw held near −70.42°.
- At a 960 × 540 output request, **Full-width stereo** produced a packed 960 × 1104 frame containing two 960 × 540 views and padding. **Supersampling** produced 960 × 2208, with two 960 × 1080 views. Both used the same OpenXR output size.
- Fourteen roughly three-second gameplay intervals in each run averaged 16.8 fresh pairs/s with Full-width stereo and 10.6 with Supersampling. These were different Botzone spawns with different IPD settings. Treat them as observations only.
- With a 100 FPS cap and a 3840 × 2160 request, the simulator created two full-size OpenXR images and the renderer selected a 7680 × 2160 scene. Botzone delivered a 3840 × 4416 packed source containing two 3840 × 2160 views and padding. Lens fitting selected 3105 × 2160 from each image for this simulated headset. The 17 focused gameplay intervals after the first 80 seconds averaged 3.9 fresh pairs/s (3.7–4.0). The game exited normally. RTX 5090 performance still needs measurement.

To repeat the checks, select **Simulator**, **Full-width stereo**, **Match headset IPD** and **Fit view and HUD to lenses**, then start an offline Botzone game. Check `K3VR\Local\play.log` for `full width raster`, `OpenXR eye spacing`, `world eye offset`, `XR optics` and `projection`. Run **Measure VR.cmd** in K3VR for fresh game and OpenXR submission rates.

## Earlier builds

The staging build ran on Windows with a Radeon 780M and the bundled OpenXR Simulator. The simulator used side-by-side preview and a 90 Hz submission loop. The tests reached the Stahl Arms campaign area. They used automated inputs and a separate save profile.

## Observations

- A simulated turn of 20° right and 10° up moved the player's reported aim from −82.7°, 0° to −62.7°, 10°. Changing the simulated pose during pause did not accumulate a turn on resume.
- Timed left-stick input moved the soldier. Timed right-stick input turned the soldier by about 13°. A subsequent head movement adjusted the new heading. A simulated right trigger reached the primary fire action.
- The game switched between floating screen layers and stereo projection. Intro playback used a flat movie fallback. Stereo video, the full campaign, vehicles and later transitions have not been verified.
- A separate red/blue diagnostic confirmed eye order in the simulator. That standalone diagnostic subsequently reported Windows exception 0xC0000409 in amdxc64.dll during teardown. It is excluded from the distribution. The packaged game exited normally.

## Opening area on the Radeon 780M

| Requested per eye | Source per eye | Fresh frames/s | XR submissions/s | Samples |
| --- | --- | ---: | ---: | ---: |
| 960 × 540 | 480 × 540 | 14.6 | 89.4 | 14 |
| 1280 × 720 with FullEyes | 1280 × 1440 | 8.9 | 75.3 | 58 |
| 3840 × 2160 | 1920 × 2160 | 4.7 | 64.6 | 26 |

These figures are means of roughly three-second reports in focused stereo gameplay. The actions differ between runs. The simulator reduces post-processing and anti-aliasing settings. At 4K the integrated GPU stalled, some abrupt head motion was lost and the view occasionally reverted to screen mode. The integrated GPU is suitable for monitor-based functional checks only.

A physical headset, physical motion controllers, RTX 5090 and Apple Vision Pro streaming remain untested. Validate comfort, controller bindings, eye order, latency and actual fresh-frame delivery on the intended hardware.

## Controller aiming in Botzone

At 960 × 540 per eye the right-hand simulator test began with the camera and weapon near −35° yaw. With the headset stationary, a hand offset of 18° right and 8° down moved the weapon near −17°, −8°. A second offset of 26° left and 14° down moved it near −61°, −14°. Firing at both offsets reduced ammunition from 192 to 190. An impact appeared near the green marker. Turning the simulated head left by 14° while holding the controller direction steady moved the view near −49° while the weapon held near −61°.

The launcher checks cover both games, three profiles, three aiming choices, the initial right-hand selection and saved settings.
