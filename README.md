# NR Video

Makes videos in browsers and media players sharper while they play, on KDE Plasma (Wayland) with an AMD graphics card.
The picture is taken from the player's window, run through FSR 4 and one pass of neural rendering, and put back exactly where it was:
in a window, in the middle of a web page, or full screen. Games are never touched: only programs on the browser and player lists are looked at.

## What happens to a frame

1. KWin hands over the player's window (no screen recording of anything else).
2. The video's part of it is brought back to the video's own size.
3. FSR 4 enlarges it beyond the size it is shown at (1.5x by default), and it is scaled down again: super resolution.
4. One pass of [DLSSNR-RDNA3](https://github.com/ClaudesMinion/linux-amdnr-rdna3) (`libamdnr_vk`).
5. The result is laid over the video. Clicks go through to the player; windows above the video stay above it.

A video that is already as large as its place on the screen goes through the same steps, with FSR's sharpening added: without it, this would soften the picture.

**Sound.** The picture comes out a little later than the player meant it to. That delay is measured on every frame, and the player's sound is held
back by the same amount. It moves there over four seconds, so the change is not heard. Nothing to set; "Sound in step" turns it off.

## Install

    tools/install.sh            # for this user, no root
    tools/install.sh --remove

It needs Plasma 6, Qt 6, PipeWire, Vulkan 1.3 with `VK_EXT_descriptor_buffer`, a built DLSSNR-RDNA3 checkout (`-DAMDNR_DIR=`, default
`~/dev/linux-amdnr-rdna3`) and the FSR 4 library of fsr4-vk (`/opt/lichii-bin/lib/amd_fidelityfx_upscaler_vk.so`, from the Lichii package).

For browsers, also load the helper: `chrome://extensions` → Developer mode → Load unpacked → `~/.local/lib/nr-video/extension`.
It tells the app where the video is in the page and how large it really is. It sends nothing over the network. Without it the video is found by its
movement, and its real size is taken from the setting "Assumed size".

## Use

Start **NR Video** from the menu. The icon in the task bar is there while the app is loaded:
left click opens the window, middle click switches on and off, right click has Enhance videos, Settings and Quit.
`nr-video --toggle` can be put on a keyboard shortcut.

## Measured (Radeon 8060S)

| Case | Time per frame |
| --- | --- |
| 720p30 full screen at 2560x1600, through 3840x2400 | 24 ms, every frame shown |
| Video in a browser page, about 1100x620 | 5 to 7 ms |
| 720p60 full screen | 13 ms; Automatic leaves out super resolution to keep up |

How it looks against the original, for FSR 4 alone (video scaled down first, then enlarged; higher is closer):

| Source | Plain player | FSR 4, 1.5x |
| --- | --- | --- |
| 540p → 1080p trailer | 38.19 dB, 62 % of the detail | 37.10 dB, 89 % of the detail |
| 1200p → 1600p game recording | 38.91 dB, 70 % | 37.91 dB, about 60 % |
| 800p → 1600p game recording | 35.94 dB, 56 % | 35.02 dB, 70 % |

So it is clearly sharper with small videos, and not a gain when the video is already nearly as large as the screen. It adds detail that looks right;
it does not bring back the original.

## Limits

- Protected streams (Netflix and the like) may reach the app as black. Not tested.
- The sound of the whole browser is held, not only of the one tab: a browser plays everything through one program.
- When it switches on or off there can be one very short break in the player's sound.
- One video at a time.
- About 1.2 GB of graphics memory while on.
- The first second of a video, and a moment after resizing, show the player's own picture.

## Tests

`ctest --test-dir build` checks the sound delay and every control of the window. `build/nrv-bench` measures picture and time on a file. `build/hold_try <pid> <ms> <seconds>` holds one program's sound.

## Built on

- [fsr4-vk](https://github.com/Astyyyyy/fsr4-vk) (GPL-3), AMD FSR 4.1.1 on Vulkan; loaded, not included
- DLSSNR-RDNA3 (GPL-3)
