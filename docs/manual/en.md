# α6700 Pre-Capture v5.9.0 User Manual

After changing image quality or buffer reserve, pre-capture uses the final camera setting. Release the shutter before changing the range. Pre-capture supports electronic-shutter Hi and Hi+.

Update both the pre-capture controller and the Pilot menu. Range choices depend on the image format, available buffer units and burst rate. If a reserve change makes the current range unavailable, it falls back automatically. Lossless RAW omits the 2-unit option. Time mode also enforces the available frame limit.

Pre-capture is available in electronic-shutter Hi and Hi+. Mid and Lo reject manual enable and startup recall. After a downshift, new pre-capture is blocked while the previous shutter event and any buffered work finish. Returning to Hi or Hi+ can restore the saved setting.


For a Hi half-press freeze, enable pre-capture, turn on Trace, and wait for live view and pre-capture standby before half-pressing once. Keep precap_trace.txt, stage4_log.txt, their .prev.txt copies, and module.log if present. CP_FIRST lines capture the initial shutter dispatch, frame classification and live-view processing.

The capture hooks stay installed when switching between Hi+ and Hi. Pre-capture resumes when the previous half-press ends and its frames drain.

In Hi, pre-capture frames arriving before the capture state is ready are released by the stock discard sequence. Ready frames continue to buffer.

This build fixes ordinary capture on a Hi half-press and keeps pre-capture in Hi and Hi+.

This candidate supports pre-capture in Hi+ and Hi. After a drive change, it waits for shutter release and the previous capture pipeline to drain before resuming. Mid and Lo use stock capture. Fully power off the camera before replacing the module.

[简体中文](zh-CN.md)

For **Sony ILCE-6700 (α6700), firmware Ver.2.00**. This guide covers v5.9.0. The v5.8.21 QEMU screenshots show the factory menus with some settings chosen for illustration. The startup half-press, body-slot registration, and extended shooting and playback still need physical-camera retesting for this release.

## 1. Install or update

The startup check reads the CP capture and notification controls without modifying them. Regular photo modes and body memory slots MR1–3 restore their saved Pre-Capture state once the module is ready, the shutter is released, and the camera is idle. Disarming while the shutter is half-pressed waits for the release so the stock release message is preserved. The controller logs `PRECAP_BOOT_RESIDUAL_LOCK` and blocks activation if it finds an old trigger or notification bypass.

The camera must already have the [Himpq/Pilot](https://github.com/Himpq/Pilot) AP runtime (ABI v2) and CP UIPC v4. Flashing Pilot writes to camera flash. An interrupted write, incompatible patch, or verification failure can cause boot failure, brick the camera, or cause data loss. Check supported versions and risks in the upstream documentation. To the extent permitted by applicable law, this project and its maintainers are not liable for losses arising from installation, flashing, updating, or recovery of the Pilot base.

1. Extract this candidate package. Compare the ZIP's SHA-256 with the supplied checksum file. Use `Get-FileHash -Algorithm SHA256 <ZIP path>` in PowerShell, or run `sha256sum -c SHA256SUMS` at the extracted archive root on Linux to check the extracted files.
2. Power off the camera, remove the SD card, and back up its entire `pilot/` directory, including existing settings and modules.
3. Copy both `pilot/pilot_menu_ui.so` and `pilot/pilot_precapture_ctrl.so` to `pilot/` at the root of the SD card. You can keep the offline manual on your computer.
4. Use the supplied `pilot/modules.json` if the card has none. Otherwise merge the two entries below into the existing file, keeping the other modules and settings. List the menu module before the controller. Keep one entry per module. Preserve `pilot/modules/pilot_precapture_ctrl/config.json` when updating. It stores pre-capture states and assignments.

```json
{
  "modules": [
    "pilot_menu_ui.so",
    "pilot_precapture_ctrl.so"
  ]
}
```

5. Reinsert the card, power on, and switch to photo mode. Go to **Setup → Operation Customize → Pilot → Pre-Capture**. The menu language follows the camera by default and can be changed in the supplied Menu UI.

![The Pilot entry in Setup](images/en/pilot-entry.png)

## 2. Take your first burst

1. Start in **S or A** mode. Select the electronic shutter and continuous shooting, such as **Hi+**. Choose **5 Frames**, **Half-Press (S1)**, and **Safe (6, Rec.)**.
2. Turn **Pre-Capture** on, return to live view, and wait for the pre-capture icon. The module requests the white standby icon after the activation is verified. It retries the display notification while the icon has yet to render. An automatic recall waits for an idle shutter. If a half-press overlaps a verified enable write, the controller keeps the trigger active for the native shutter release. If the write state cannot be verified, the controller preserves the trigger and locks further capture changes until restart.
3. Hold the shutter halfway down to buffer frames. Press it fully when you want to save the buffered frames along with the ensuing burst. Release the half-press without pressing fully to discard that buffer.
4. Release the shutter, wait for the card write to finish, then press Playback. Start with a short burst and check the captured images, remaining shot count, and playback.

![Pre-Capture options](images/en/options.png)

## 3. Menu settings

| Option | Use |
| --- | --- |
| **Pre-Capture** | Turns pre-capture on or off. Requires electronic shutter and continuous shooting. If the module switches the shutter from mechanical to electronic, turning pre-capture off attempts to restore mechanical shutter in that mode. If you started with electronic shutter, it stays selected. |
| **Range** | Choose 0.1, 0.2, 0.3, 0.5, 0.8, or 1.0 seconds, or 5 or 10 frames. Existing 15-frame settings revert to 5 frames. Actual counts depend on burst speed, format, and available buffer space. |
| **Trigger** | Choose **Half-Press (S1)**, **AF-ON Button**, or **S1 or AF-ON**. Hold the trigger to buffer frames and press the shutter fully to save. |
| **RAW Reserve** | **Strict (8)**, **Safe (6, Rec.)**, **Balanced (4)**, or **Max (2 Slots)**. One frame can occupy several units. The effective reserve fits at least two frames. Lossless RAW omits 2 Slots. |
| **Trace** | Turn on for troubleshooting, reproduce the issue, and turn it off to save the trace. Leave it off for normal shooting. |
| **Module Info & Switch** | Shows the module details and load-on-boot setting. See section 6 to disable the module. |

![Time-based Range options](images/en/range.png)

![Frame-count Range options](images/en/range-frames.png)

![Trigger options](images/en/trigger.png)

![RAW Reserve options](images/en/headroom.png)

## 4. Assign shortcuts in the factory menus

### Photo custom button

1. Open **Custom Key/Dial Set.** for photos. C1 and C3 are the first and third rows of **Rear1**. C2 is the second row of **Top**.
2. Open the button's row. Choose **Toggle Pre-Capture** from **Pre-Capture**, the final group under Setup.
3. The overview shows the assignment alongside the button. When you reopen the picker, the cursor and red dot should appear on **Toggle Pre-Capture**. You can assign one of C1, C2, and C3. Reassigning restores the previous button's factory assignment. You can also remove the override by choosing a factory option in the picker.

![C1 in the custom key overview](images/en/key-summary.png)

![Toggle Pre-Capture selected and assigned](images/en/key-picker.png)

### Photo Fn menu

1. Open **Fn Menu Settings** and choose a slot in the two rows of the photo **Function Menu**.
2. Select **Toggle Pre-Capture** in the final Setup group, **Pre-Capture**. Back in the grid, the assigned slot shows the pre-capture icon. You can assign multiple photo Fn slots.
3. Return to live view and open Fn. Select the pre-capture slot to toggle the feature. To remove the assignment, return to the picker and choose a factory function.

![Fn Menu Settings entry](images/en/fn-entry.png)

![Pre-capture icon in the photo Fn grid](images/en/fn-grid.png)

![The pre-capture option for an Fn slot](images/en/fn-picker.png)

## 5. Register to body slots 1, 2, and 3

1. In a regular photo mode such as S or A, set your shooting parameters and the pre-capture switch. Open **Shooting → Shooting Mode → Camera Set. Memory**.
2. On the **MR Memory** page, select body slot **1, 2, or 3**. **PreCap ON** appears in the lower left when the settings being registered have pre-capture enabled. The area is blank when the switch is off.
3. Press **OK**. When the state is saved to SD, the camera shows the MR slot and its pre-capture state. If you see `MR PreCap save failed`, check that the card is writable and try again. To change a slot's saved pre-capture state, register the slot again.
4. Regular photo modes share one saved Pre-Capture switch. MR1–3 each have their own saved switch. A successful manual toggle updates that mode on the card. The native registration menu can still save Pre-Capture together with the other camera settings. The camera's M1–M4 card slots retain their factory behavior. This module remembers pre-capture for body slots 1–3. Use the same SD card with the saved settings when checking recall.

![Camera Set. Memory in the Shooting menu](images/en/memory-menu.png)

![MR Memory with pre-capture off in the demonstration](images/en/memory-slots.png)

## 6. Disable and troubleshoot

- **No pre-capture icon.** Release the trigger and check photo mode, electronic shutter, and continuous drive. Check that both modules are listed for loading. If the startup check refuses to enable pre-capture, verify the camera firmware and both parts of the Pilot runtime.
- **Unexpected shot count, interrupted burst, or stalled playback.** Stop shooting, release the shutter, and wait for the card activity indicator to go out. Turn off pre-capture and check regular shooting. Include dial mode, shutter type, whether you restarted, and steps to reproduce in a report. Trace writes `precap_trace.txt` to the module directory, where you may also find `stage4_log.txt`. Redact sensitive details before sharing.
- **Disable or remove the module.** With the camera idle, turn off pre-capture and disable the controller under **Module Info & Switch**. Reboot to check it is no longer loaded, then power off, back up the card, and remove its entry from the load list. Keep Menu UI if any other modules depend on it. Use the upstream instructions for Pilot base removal.


## Tracing unexpected shots

To check regular shooting with Pre-Capture off, save it off in S or A before cold startup. Start Collect Mode, then half-press and release once in live view. To check MR recall, switch Pre-Capture on in one body slot and off in another. Cold-start in each slot with the same SD card and check that it restores its saved switch state once the camera is ready and the shutter is released. Stop collecting and keep `stage4_log.txt` and `precap_trace.txt`. The new `[SHUTTER]` entries sample both shutter button states, the native capture trigger source and the shooting state.


## Event log and detailed Trace

The module writes key events to `stage4_log.txt` with Trace off, including startup, memory recall,
pre-capture state changes, warnings and errors. A restart or log rollover preserves the immediate
previous event file as `stage4_log.prev.txt`.

Enable Trace to record detailed shutter, queue, buffer, and playback samples in `precap_trace.txt`.
The previous file is `precap_trace.prev.txt`. After an issue, save both current and previous files
from `pilot/modules/pilot_precapture_ctrl/` and include `pilot/module.log` if present.
A hard freeze or power loss may interrupt the final write. These files preserve the events written
before the interruption.
