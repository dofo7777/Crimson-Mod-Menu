# Crimson Studio

Crimson Studio is a camera and recording mod for Crimson Desert. It uses the Crimson Mod Menu page, embedded controls, game fonts, command drawing, capture streams and preview texture on API v1 with registration ABI v1. The editor runs inside the game. Use the matching host build with draw_to_texture_d3d11, set_page_texture and set_capture_exclusion.

## Build and open

Build Crimson Mod Menu first. Run build.ps1 in this directory using the same Windows toolchain. The script checks out dependencies into the ignored deps directory. The mod binary is build/CrimsonStudio.asi. With the game closed, install it alongside the matching CrimsonModMenu.asi in bin64 using an ASI loader. Copy the build folder’s CrimsonStudio media subfolder into bin64 under CrimsonStudio, preserving the media directory and license. Keep both modules loaded until game shutdown.

For the full recording feature set include avcodec-63.dll, avformat-63.dll, avutil-61.dll, swresample-7.dll and LICENSE.txt under CrimsonStudio/media. These libraries come from the [FFmpeg shared build](https://github.com/FFmpeg-Builds/FFmpeg-Builds/releases/tag/autobuild-2027-01-01-12-40). The editor and all photo formats except AVIF work without this folder. Video then depends on Windows Media Foundation and the installed hardware encoders. Keep the matching Crimson Mod Menu host installed separately.

Press F12 during gameplay or use Open in the Crimson Studio entry in Crimson Mod Menu. Release F12, then press it again to close the editor or stop a recording. Escape also works in the editor. The host must support CRIMSON_HOTKEY_OWN_PREVIEW. Check CrimsonStudio.log in bin64 for registration and open events.

Select Camera on the left to switch between Camera, Views and Motion. Click the picture to focus it. Drag with the left mouse button to rotate, use WASD to move and use Q and E to change height. Hold Shift for half speed. Scroll over the picture to zoom. In Framing, drag to pan a crop or drag its lower right corner to adjust the aspect ratio. Turn off Game clicks to control the preview.

Lens groups field of view, focal length, depth of field and roll. A field of view of zero follows the focal length using a 24 mm frame height. Set both values to zero to keep the game's projection. With depth of field enabled, set focus distance, aperture and bokeh size. A zero focal length uses 45 mm for the depth pass. Position groups movement speed, coordinates and orientation. Add a key directly from Camera or Views. The Curve tab controls interpolation and the Template tab contains target lock and preset moves.

## Views and motion

Save a named camera in Views. Click any name to recall it even with Timeline collapsed. Recalling a view stops the current rehearsal. Add a keyframe to copy the current camera into Motion. Replacing or deleting the saved view leaves existing keys intact.

In Motion, choose a keyframe or click its dot on Timeline. Duration and Curve control the transition to the next key. Choose smooth, linear, cubic ease in, cubic ease out, sine, quintic, hold or Bézier. Drag either handle on the Bézier graph to change timing. With three or more keys, Spline curves the camera position through adjacent keys. Travel speed scales the whole sequence.

Use Preview to run the game camera without recording. Pause and resume from the same point, or drag the timeline to scrub. Preview restarts from the beginning once the sequence has ended. It leaves the game simulation in its current state. Choose Preset motion for recording a sequence or Manual motion to steer the camera.

Add text or an image in Layers. Put image files in the CrimsonStudio folder beside the game executable and enter the filename. The current project saves there as project.json. Keep separate copies for different projects.

## Capture and export

The three sources are scene only, game interface and all included overlays. The editor excludes its own page from all three. Photos and video save one file. Choose Edited (default) or Original in Output. Original refers to the selected source before edits. Edited dimensions scale the cropped picture. Larger exports do not increase game rendering resolution.

Auto saves HDR as Ultra HDR JPEG and SDR as PNG. PNG, standard JPEG and TIFF export SDR. DDS is available for image sequences. Selecting an HDR format for SDR input cannot restore clipped highlights. The Output indicator follows the selected format and actual encoder. Force HDR video applies only to video.

| HDR photo | File | Playback |
| --- | --- | --- |
| Ultra HDR JPEG | .jpg | Ordinary viewers show the SDR base. Compatible viewers combine it with the embedded gain map for HDR. |
| AVIF HDR | .avif | 10 bit AV1 with BT.2020 primaries and PQ transfer. Requires the four media libraries for export and an HDR capable AVIF viewer for playback. |
| JPEG XR | .jxr | Half float linear scRGB for Windows HDR workflows. Requires a viewer that supports JPEG XR and scRGB. |

Ultra HDR JPEG uses [libultrahdr](https://github.com/google/libultrahdr) and [libjpeg-turbo](https://github.com/libjpeg-turbo/libjpeg-turbo), both linked statically. This software is based in part on the work of the Independent JPEG Group.

## Video and sound

In Output select Auto or a detected hardware format (H.264, HEVC or AV1) and set the target bitrate from 1 to 400 Mbps per file. The recording indicator counts output frames, including previous segments, and shows the stop shortcut. Changing either during a take closes the current MP4 and starts another after the current exposure finishes. Dragging the bitrate slider commits the new rate on release. Camera playback and total recorded time carry over. The picker lists formats that pass MP4 negotiation with a 720p input on the game graphics adapter. A saved format that is unavailable reverts to Auto. Check CrimsonStudio.log for the detected formats. Actual support depends on the driver, format, dimensions and simultaneous encoder sessions. If a replacement encoder fails to start, recording continues with the previous settings.

HDR video is available when the separate 10-bit probe succeeds. With HDR video enabled and an HDR source, Auto and HEVC request HEVC Main 10 with GPU conversion to P010 and BT.2020 PQ signaling in the MP4 container. A compatible encoder is required. Check color in your target player as some encoders omit color information in the video stream. H.264 uses SDR. AV1 can use HDR when the adapter passes the corresponding 10 bit probe. For SDR, Auto tries H.264, HEVC and AV1 in order of availability. The HDR control requests the game's own HDR mode on a supported display. HDR video alone does not change the game output.

When simulation control is available, the editor pauses the world by default. Recording releases it unless Pause in video is enabled. Real time uses capture timestamps. Select a simulation rate of 30, 60, 90 or 120 to wait for a new capture after each requested simulation step. Check CrimsonStudio.log for Step sync. Game update return waits for the engine update to finish. Clock only uses the time step when the update callback is unavailable. Track recording also checks that the renderer received the requested pose. A capture index identifies a new image and cannot establish an exact simulation tick in a pipelined renderer. For quarter speed use 120 with 30 fps output. Cinema shutter defaults to Real time. It blends an intermediate capture with the next output frame in linear light when both are available. With a slower source it writes a single exposure without pausing the game. For exact pairs choose 60 simulation steps for 30 fps output or 120 steps for 60 fps output. This can take longer than the duration of the clip. The shutter applies to original and edited recordings. Cinema preview hides the editor and uses the scene with a default aspect of 2.39 to 1. Click to return.

Game audio subscribes to the game's Wwise main mix and writes stereo AAC at 48 kHz. The recorder aligns sound to capture time or joins short slices from simulation ticks to skip render waits. Slow playback lowers pitch. Missing blocks can cause silence and discontinuities. Time lapse omits audio. The direct GPU writer targets 256 kbps AAC and saves MP4 fragments while recording. Stop the take to finalize a regular MP4. After an unexpected exit, completed fragments may be readable, but the last partial fragment can be lost. The system writer targets 192 kbps and requires a clean stop. Check CrimsonStudio.log for the active writer.

For time lapse select Real time, disable Cinema shutter, and set Interval to the simulation time between captured frames. With a working simulation clock and Pause in video off, the target multiplier is the interval in seconds times the output frame rate. Each game update advances by at most 0.1 seconds. A one second interval takes at least ten updates. Real recording speed depends on rendering and encoding throughput. The duration limit and camera track follow simulation time. Without the hook or with Pause in video enabled, the interval follows real time. If the game mix is unavailable, turn off Game audio to record video alone.

For OBS, install [Spout2 Capture](https://github.com/Off-World-Live/obs-spout2-plugin), enable OBS in Output and select Crimson Studio in a Spout2 Capture source on the same GPU. The sender can use edited or original frames. Desktop capture still sees the editor.

## Current limits

Features depend on independent game signatures. A missing hook can disable a control. Native HDR, depth of field, simulation timing and game audio require verification in your game build. Some effects and audio may follow real time even when the world is paused. Daylight changes visual time. Character hiding, game supersampling and independent input passthrough are unavailable. Avoid running Fly Mode or World Builder alongside the camera hooks. Save recordings before exiting the game.

## Offline verification

The build checks controls in every host language, canvas dimensions, interpolation, project persistence, color and photo pixels. Set STUDIO_GPU_TEST to 1 to include shared GPU textures, Spout sender discovery and MP4 readback. STUDIO_GAME_EXE can point to a local game executable to verify camera, environment, simulation, display signatures and audio exports without running the game. The probe substitutes hook installation and disables writes.

After the host and mod builds finish, run render.ps1 with Image set to a local landscape screenshot and GameRoot set to the game folder. Language defaults to zho-cn. The tool links against the host test objects and writes six PNG files in build. Run it after the host build has finished writing those objects.

## Credits

Camera and environment modules adapt [Crimson Desert World Builder](https://github.com/Moon-yungg/crimson-desert-world-builder) by Moon-yungg, revision 0bdb7a1ece725f4b07b47411fba82507fe901577, including Fly Mode by dofo7777 and Zappenduster and the camera work credited to CrimsonDesertTelemetry. Other dependencies include MinHook, Spout2 and JSON for Modern C++ 3.11.3. Include their respective license notices with distributions.
