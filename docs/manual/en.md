# α6700 Pre-Capture v5.8.21 User Manual

[简体中文](zh-CN.md)

For **Sony ILCE-6700 (α6700), firmware Ver.2.00**. This guide covers the v5.8.21 pre-release. Screenshots show the factory menus running the release modules in QEMU, with some values set for illustration. The startup half-press, body-slot registration, and extended shooting and playback still need physical-camera retesting for this release.

## 1. Install or update

The camera must already have the [Himpq/Pilot](https://github.com/Himpq/Pilot) AP runtime (ABI v2) and CP UIPC v4. Flashing Pilot writes to camera flash. An interrupted write, incompatible patch, or verification failure can cause boot failure, brick the camera, or cause data loss. Check supported versions and risks in the upstream documentation. To the extent permitted by applicable law, this project and its maintainers are not liable for losses arising from installation, flashing, updating, or recovery of the Pilot base.

1. Download and extract the [v5.8.21 bilingual package](https://github.com/zhuorantiancheng/a6700-precapture/releases/tag/v5.8.21). Compare the ZIP's SHA-256 with the checksum asset. Use `Get-FileHash -Algorithm SHA256 <ZIP path>` in PowerShell, or run `sha256sum -c SHA256SUMS` at the extracted archive root on Linux to check the extracted files.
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
2. Turn **Pre-Capture** on, return to live view, and wait for the pre-capture icon. When restoring pre-capture on startup, activation also waits for the shutter button to be released. Half-pressing while the icon is loading still focuses normally. If you held the shutter button during startup, release it before pressing again.
3. Hold the shutter halfway down to buffer frames. Press it fully when you want to save the buffered frames along with the ensuing burst. Release the half-press without pressing fully to discard that buffer.
4. Release the shutter, wait for the card write to finish, then press Playback. Start with a short burst and check the captured images, remaining shot count, and playback.

![Pre-Capture options](images/en/options.png)

## 3. Menu settings

| Option | Use |
| --- | --- |
| **Pre-Capture** | Turns pre-capture on or off. Requires electronic shutter and continuous shooting. If the module switches the shutter from mechanical to electronic, turning pre-capture off attempts to restore mechanical shutter in that mode. If you started with electronic shutter, it stays selected. |
| **Range** | Choose 0.1, 0.2, 0.3, 0.5, 0.8, or 1.0 seconds, or 5 or 10 frames. Existing 15-frame settings revert to 5 frames. Actual counts depend on burst speed, format, and available buffer space. |
| **Trigger** | Choose **Half-Press (S1)**, **AF-ON Button**, or **S1 or AF-ON**. Hold the trigger to buffer frames and press the shutter fully to save. |
| **RAW Reserve** | Choose **Strict (8)**, **Safe (6, Rec.)**, **Balanced (4)**, or **Max (2 Slots)**. A larger reserve leaves more room for the burst. A smaller reserve may retain more RAW frames before release and makes repeated bursts more likely to hit buffer limits. |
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
4. Switching to a registered body slot recalls its own pre-capture switch. Returning to a regular photo mode restores the shared switch state for regular modes. The camera's M1–M4 card slots retain their factory behavior. This module remembers pre-capture for body slots 1–3. Use the same SD card with the saved settings when checking recall.

![Camera Set. Memory in the Shooting menu](images/en/memory-menu.png)

![MR Memory with pre-capture off in the demonstration](images/en/memory-slots.png)

## 6. Disable and troubleshoot

- **No pre-capture icon.** Release the trigger and check photo mode, electronic shutter, and continuous drive. Check that both modules are listed for loading. If the startup check refuses to enable pre-capture, verify the camera firmware and both parts of the Pilot runtime.
- **Unexpected shot count, interrupted burst, or stalled playback.** Stop shooting, release the shutter, and wait for the card activity indicator to go out. Turn off pre-capture and check regular shooting.
- **Disable or remove the module.** With the camera idle, turn off pre-capture and disable the controller under **Module Info & Switch**. Reboot to check it is no longer loaded, then power off, back up the card, and remove its entry from the load list. Keep Menu UI if any other modules depend on it. Use the upstream instructions for Pilot base removal.

## 7. Capture logs and report a bug

1. Turn on **Setup → Operation Customize → Pilot → Pre-Capture → Trace** and reproduce the issue once with the same settings. Trace turns off on reboot.
2. If the camera responds, turn **Trace** off to save the session summary. Wait for card activity to finish and power off before removing the card. Copy `precap_trace.txt` and `stage4_log.txt` from `pilot/modules/pilot_precapture_ctrl/`. Include Pilot's `module.log` if available.
3. Open the [Pre-Capture bug report form](https://github.com/zhuorantiancheng/a6700-precapture/issues/new?template=precapture-bug.yml). Include firmware and pre-capture package versions, shooting settings, steps to reproduce, and expected and actual behavior. Drag the logs into **Log files**, or attach a ZIP containing only the logs. Issues and their attachments are public. Remove serial numbers and private paths from your copies first.
4. If the issue occurs before the menu is available or a freeze prevents you from turning Trace off, submit the steps and any existing logs and explain what happened.
