# GDReplay

Targets **Geometry Dash 2.2091** and **Geode 6.1.0** (set in `mod.json`; the build action reads the Geode version from there).

Render your Geometry Dash run to a clean MP4 (no UI, no mod menus) you can post to YouTube, TikTok or Discord.

## How to use

1. Open a level page (or the pause menu) and press **Render: OFF** so it turns **Render: ON**.
2. Play the level. Every restart starts a fresh recording, so deaths are discarded.
3. When you finish the level (plus the end delay) or quit from the pause menu, the video is saved to
   `<mod save folder>/renders/` (or your custom Output Folder) and a notification tells you the file name.

## Platform support

| Platform | Encoder | Audio | Notes |
|----------|---------|-------|-------|
| Windows  | FFmpeg  | Yes   | Install FFmpeg, add to PATH or set **FFmpeg Path**. |
| macOS    | FFmpeg  | Yes   | `brew install ffmpeg`. Homebrew folders are searched automatically. `h264_videotoolbox` gives hardware encoding. |
| Android  | MediaCodec (hardware H.264) | No (for now) | Output size is rounded down to a multiple of 16. Files land in the Geode launcher's save folder. |
| iOS      | AVFoundation | Yes | Files land in the app's save folder. |
| Linux    | Windows build via Proton/Wine | Yes | There is no native Linux Geometry Dash. Install Geode in your Proton prefix and use the **Windows** `.geode`. Set **FFmpeg Path** to a Windows `ffmpeg.exe` inside the prefix. |

## Building

**Option A: GitHub (no setup)**
1. Create a GitHub repo and upload everything in this folder.
2. Open the *Actions* tab and run **Build GDReplay**. It builds Windows, macOS, iOS, Android32 and Android64.
3. Download the combined artifact. It contains one `.geode` file that works on every platform.
4. Drop the `.geode` file into the game's `geode/mods/` folder (or install it through the Geode launcher on mobile).

**Option B: locally**
1. Install the [Geode SDK + CLI](https://docs.geode-sdk.org/getting-started/).
2. Run `geode build` (add `--platform android64` / `ios` etc. when cross compiling).

Before publishing, change `id` and `developer` in `mod.json`.

## How the menu hiding works

- Desktop: frames are read from the OpenGL back buffer **before** the buffer swap, and the mod's hook runs first.
  ImGui-style overlays (cheat menus) draw after that point, so they never reach the video.
- Mobile: frames are read at the end of the scene draw, before the platform presents them.
- On every platform, while a frame is drawn, nodes in the scene that are not the PlayLayer (notifications,
  nodes other mods add, the pause menu) and the end-level screen are hidden.
- Anything another mod adds *inside* the PlayLayer (hitboxes, labels, etc.) is not hidden. Turn those off
  in that mod while rendering.

## Known limitations

- Android has no audio yet (MediaMuxer cannot put mp3 into an MP4 without an extra decode/encode step).
- Sound effects are never captured, only the level song. Start positions are not handled.
- Desktop output size other than the window size is scaled by FFmpeg, mobile by a simple nearest-neighbour scaler.
  For best quality leave width/height at 0.
- Checked against the 2.2091 bindings and Geode 6.1.0 headers, but not yet compiled or run on every platform. If a job fails, send the lines containing `error:`.
- Desktop failures are logged to `renders/ffmpeg.log`.
