# NR Video

Makes videos in browsers and media players sharper while they play, on KDE Plasma (Wayland) with an AMD graphics card.
The picture is taken from the player's window, run through FSR 4 and one pass of neural rendering, and put back exactly where it was:
in a window, in the middle of a web page, or full screen. Games are never touched: only programs on the browser and player lists are looked at.

## What happens to a frame

1. KWin hands over the player's window (no screen recording of anything else). A browser may give the same picture on every refresh of the
   screen: only new ones are worked on, and the video's own rate is read from them unless the browser's helper knows it (24, 25, 30, 50, 60 and their 23.976 kind).
2. The video's part of it is brought back to the video's own size.
3. FSR 4 enlarges it beyond the size it is shown at (1.5x by default), and it is scaled down again: super resolution.
4. One pass of [Everlit](https://github.com/ClaudesMinion/Everlit) (`libamdnr_vk`).
5. If wanted, LSFG (Lossless Scaling) makes one or two frames in between: 2x or 3x.
6. The result is laid over the video. Clicks go through to the player; windows above the video stay above it.

A video that is already as large as its place on the screen goes through the same steps, with FSR's sharpening added: without it, this would soften the picture.

**Network.** Efficient, or Full: NVIDIA's larger network, a stronger change for nearly twice the GPU time (Performance at 2560x1440, on battery at 600 MHz:
25 ms and 49 ms per picture). It switches while the video plays: the next network is made ready beside the one that runs, one to three seconds on battery, about ten the
very first time. Full has to be installed by Everlit's setup; if it cannot start, Efficient runs and the window says so. Quiet does not hold it back.

**NR quality.** Performance (a smaller network picture) or Native (every pixel, about five times the work). NR works once on each picture of the video,
never on the frames LSFG makes.

**Quiet.** On by default, under "Playback". Holds NR at Performance and LSFG at 2x or less, and caps the GPU's clock at the lowest that still has every
picture ready in time. The clock goes back when the video pauses or stops, while a game runs, and after a crash. It never goes above a range you set
yourself, and leaves "lowest clocks" alone. Needs write access to the amdgpu clock files (the Legion app's udev rule gives it to the wheel group).

**Auto HDR.** Off by default, under "HDR", when HDR is on in the display settings. The video is shown in HDR10: up to about 80 % white it keeps its
brightness, above that it rises to the peak you set. Paper white 203 is the white of the page around it, whatever KDE's SDR brightness is.
White subtitles and title cards rise too. The same maths as Everlit's Auto HDR.

**LSFG.** Off, 2x or 3x under "Frame generation". It uses the installed lsfg-vk 2 and the `lsfg-vk.dll` of Lossless Scaling from Steam, both unchanged;
`~/.config/lsfg-vk/conf.toml` is only read. lsfg-vk is made for games: it would work on the whole sheet over the screen and show its frames right
behind each other. So the video alone is shown to it on a surface that is no screen, a small Vulkan layer of ours below it (`src/layer`) collects the
frames, and the engine shows each at its time, evenly spread. Nothing is made up across a scene cut. The picture comes later by half (2x) or two thirds (3x)
of a video frame plus the time to work on it, and the sound follows. Each frame is aimed at one refresh of the screen. More frames than the screen
can show are not made: 60 fps at 3x would be 180, so on 165 Hz it runs at 2x, and the window says so.

**Sound.** The picture comes out a little later than the player meant it to. That delay is measured on every frame, and the player's sound is held
back by the same amount. It moves there over four seconds, so the change is not heard. Nothing to set; "Sound in step" turns it off.

## Install

    tools/install.sh            # for this user, no root
    tools/install.sh --remove

It needs Plasma 6, Qt 6, PipeWire, Vulkan 1.3 with `VK_EXT_descriptor_buffer`, a built Everlit checkout (`-DAMDNR_DIR=`, default
`~/dev/linux-amdnr-rdna3`, the name it had at first) and the FSR 4 library of fsr4-vk (`/opt/lichii-bin/lib/amd_fidelityfx_upscaler_vk.so`, from the Lichii package).

For browsers, also load the helper: `chrome://extensions` → Developer mode → Load unpacked → `~/.local/lib/nr-video/extension`.
It tells the app where the video is in the page, how large it really is and its frame rate. It sends nothing over the network. Without it the video is found by its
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

LSFG adds 2 to 5 ms per video frame at 2560x1600, about 1 ms in a page. Frames left out of a clip and made again by it, against the real ones
(720p, higher is closer):

| Film scene | Frame before, repeated | LSFG 2x | LSFG 3x |
| --- | --- | --- | --- |
| fast motion | 27.4 dB (3x: 25.3) | 36.1 dB | 34.3 dB |
| moderate | 35.6 dB (3x: 34.0) | 36.1 dB | 35.4 dB |
| calm | 43.1 dB (3x: 39.7) | 45.6 dB | 43.8 dB |

## Limits

- Protected streams (Netflix and the like) may reach the app as black. Not tested.
- The sound of the whole browser is held, not only of the one tab: a browser plays everything through one program.
- When it switches on or off there can be one very short break in the player's sound.
- One video at a time.
- About 1.2 GB of graphics memory while on; 2.1 GB measured full screen at 2560x1600 with LSFG.
- The first second of a video, and a moment after resizing, show the player's own picture.

## Tests

`ctest --test-dir build` checks the sound delay, the reading of the video's rate, the time there is for a picture, the timing of LSFG's frames, Quiet's clock control and every control of the window. `build/fg_bench` scores LSFG on a file. `build/nrv-bench` measures picture and time on a file. `build/hold_try <pid> <ms> <seconds>` holds one program's sound.

## Built on

- [lsfg-vk](https://lsfg-vk.dev) and Lossless Scaling; used as installed, not included
- [fsr4-vk](https://github.com/Astyyyyy/fsr4-vk) (GPL-3), AMD FSR 4.1.1 on Vulkan; loaded, not included
- DLSSNR-RDNA3 (GPL-3)
