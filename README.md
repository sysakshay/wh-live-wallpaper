# 🎥 Live Video Wallpaper for Windhawk (`live-video-wallpaper`)

> **Hardware-Accelerated Video Desktop Wallpaper for Windows 10 & 11**  
> Play local `.mp4`, `.m4v`, `.mov`, `.wmv`, and `.webm` videos (or entire folders) on your desktop via **Direct3D 11 + Windows Media Foundation**, with a built-in real-time profiler HUD.

[![Author: AKS HAY](https://img.shields.io/badge/Author-AKS%20HAY-blue.svg?style=for-the-badge)](https://github.com/sysakshay) [![Twitter / X](https://img.shields.io/badge/Twitter-@iamtouchingyou-1DA1F2.svg?style=for-the-badge&logo=twitter)](https://twitter.com/iamtouchingyou) [![License: GPL-3.0](https://img.shields.io/badge/License-GPL--3.0-green.svg?style=for-the-badge)](LICENSE) [![Platform: Windhawk](https://img.shields.io/badge/Platform-Windhawk-orange.svg?style=for-the-badge)](https://windhawk.net/)

> ## ⚠️ **Quick Notes**
> * **Supported Formats:** `.mp4`, `.m4v`, `.mov`, `.wmv`, and `.webm` (single files, multi-selection, or folders).
> * **Fastest Setup:** Press <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>G</kbd> on your desktop to pick a video, multi-select (`Ctrl`/`Shift`), or click **Select This Folder**.
> * **Windows 11 Context Menu:** Enable **Explorer Right-Click Menu** in Settings to see *"Set as live wallpaper"* (under **Show more options** on Windows 11).
> * **Smart Pause & Recovery:** Pauses automatically on fullscreen apps, laptop battery (configurable), or lock/RDP, and recovers from `Win+D` / Show Desktop and D3D device loss.

---

## 🏞️ Feature Gallery

### Selecting Wallpapers & Folders

| Action | Preview |
| :--- | :--- |
| **Pick a Video (<kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>G</kbd>)** | ![Selecting Wallpaper](previews/selecting_wallpaper.gif) |
| **Select a Folder (`Select This Folder`)** | ![Selecting Folder](previews/selecting_folder.gif) |

### Playlist & Cycling

| Action | Preview |
| :--- | :--- |
| **Cycle Wallpapers (<kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>←</kbd> / <kbd>→</kbd>)** | ![Cycling Wallpaper](previews/cycling_wallpaper.gif) |

Enable **Cycle this wallpaper automatically** in Settings (active only when a folder with 2+ videos or multiple files are selected) to switch **after each video ends** or on a **timed interval** (`30s` to `1h`), in **sequential** or **shuffle** order.

### Performance Profiler HUD

| Feature | Preview |
| :--- | :--- |
| **Live Diagnostics (<kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>D</kbd>)** | ![Performance Profiler HUD](previews/live_wallpaper_profiler.png) |

---

## 🎮 Controls & Hotkeys

| Shortcut | Action | Description |
| :--- | :--- | :--- |
| <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>G</kbd> | **📂 Open Picker** | Select a single video, multi-select (`Ctrl`/`Shift`), or click **Select This Folder**. |
| <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>←</kbd> / <kbd>→</kbd> | **◀▶ Cycle Wallpaper** | Switch to the previous or next video in the active folder or selection. |
| <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>H</kbd> | **🙈 Show / Hide** | Hide and pause the live wallpaper and audio, or show and resume playback. |
| <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>D</kbd> | **📊 Profiler HUD** | Toggle the live diagnostics overlay (off by default — enable in Settings). |

---

## ⚙️ Settings Overview

| Section | Options | Notes |
| :--- | :--- | :--- |
| **🎬 Wallpaper Source** | Video or folder path | Local file or directory path (or press <kbd>Ctrl</kbd> + <kbd>Alt</kbd> + <kbd>G</kbd>) |
| **🔁 Playlist & Cycling** | Auto-cycle, Timing, Order | Active only when multiple wallpapers or a folder with 2+ videos are selected |
| **🖥️ Display & Scaling** | `Fill` / `Cover` / `Fit` + `Span` / `Clone` | Per-monitor aspect scaling in `Clone`, or one continuous video in `Span` |
| **🔊 Audio** | Mute toggle, Volume (`0%`–`100%`) | Restores mute/volume state automatically when unpausing |
| **⚡ Power & Performance** | Target FPS (`Monitor` / `60` / `30` / `15`), Battery mode, Occlusion rate | Pauses on fullscreen apps, battery (optional), and lock/RDP |
| **⌨️ Shortcuts & Menu** | Hotkey toggles + Explorer right-click menu | Optional *"Set as live wallpaper"* verb (virtualized in Explorer, no registry writes) |

---

## 🛠️ Building from Source

The single-file Windhawk mod [live-video-wallpaper.wh.cpp](live-video-wallpaper.wh.cpp) is assembled from `src/` using `tools/build.py`:

```powershell
py tools/build.py --stats
```

Edit files in `src/` (`LiveVideoWallpaper.cpp`, `PerformanceProfiler.cpp`, `PerformanceProfiler.h`) and run `py tools/build.py` to regenerate [live-video-wallpaper.wh.cpp](live-video-wallpaper.wh.cpp).

---

## 👤 Author & License

* **Author:** AKS HAY ([GitHub](https://github.com/sysakshay))
* **Twitter / X:** [@iamtouchingyou](https://twitter.com/iamtouchingyou)
* **License:** [GPL-3.0](LICENSE)
