# OpenXR validation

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
