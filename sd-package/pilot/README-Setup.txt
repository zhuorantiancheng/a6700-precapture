α6700 Pre-Capture v5.9.0 pre-release

After changing image quality or buffer reserve, pre-capture uses the final camera setting. Release the shutter before changing the range. Pre-capture supports electronic-shutter Hi and Hi+.

Update both the pre-capture controller and the Pilot menu. Range choices depend on the image format, available buffer units and burst rate. If a reserve change makes the current range unavailable, it falls back automatically. Lossless RAW omits the 2-unit option. Time mode also enforces the available frame limit.

Pre-capture is available in electronic-shutter Hi and Hi+. Mid and Lo reject manual enable and startup recall. After a downshift, new pre-capture is blocked while the previous shutter event and any buffered work finish. Returning to Hi or Hi+ can restore the saved setting.


For a Hi half-press freeze, enable pre-capture, turn on Trace, and wait for live view and pre-capture standby before half-pressing once. Keep precap_trace.txt, stage4_log.txt, their .prev.txt copies, and module.log if present. CP_FIRST lines capture the initial shutter dispatch, frame classification and live-view processing.

The capture hooks stay installed when switching between Hi+ and Hi. Pre-capture resumes when the previous half-press ends and its frames drain.

In Hi, pre-capture frames arriving before the capture state is ready are released by the stock discard sequence. Ready frames continue to buffer.

This build fixes ordinary capture on a Hi half-press and keeps pre-capture in Hi and Hi+.

This candidate supports pre-capture in Hi+ and Hi. After a drive change, it waits for shutter release and the previous capture pipeline to drain before resuming. Mid and Lo use stock capture. Fully power off the camera before replacing the module.
Read manual/en.md in the release archive before installation.
Online manual https://github.com/zhuorantiancheng/a6700-precapture/blob/main/docs/manual/en.md

Requires ILCE-6700 Ver.2.00, Pilot AP (ABI v2), and CP UIPC v4.
Power off the camera and back up the SD card's pilot directory.
Update both shared libraries together and keep existing settings.
Merge the two entries into an existing modules.json, with the menu module first.
In photo mode, choose the electronic shutter and continuous shooting.
Open Setup → Operation Customize → Pilot → Pre-Capture.
Start with 5 Frames, Half-Press (S1), and Safe (6, Rec.).
