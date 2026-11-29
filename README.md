# windhawk-mods

Local [Windhawk](https://windhawk.net/) mods.

| Mod | What it does |
| --- | --- |
| [Capture Shield](capture-shield.wh.cpp) | Adds **Screenshot** and **Hide from screen capture** to every window's title bar menu, plus a settings list of windows that are always hidden from screenshots, recordings and screen sharing. |
| [Snip Plus](snip-plus.wh.cpp) | Adds **Google Lens** to the Win+Shift+S capture bar (next to Color picker) and **Copy link** (upload to catbox / litterbox) to the Quick markup toolbar of Snipping Tool. |

## Install

1. Open Windhawk and choose **Create a new mod**.
2. Replace the editor's contents with the `.wh.cpp` file.
3. Click **Compile Mod**, then **Exit editing mode**.

Each mod's settings and notes are in the Details / Settings tabs.

## Notes on Snip Plus

- Snipping Tool's UI is system XAML (WinUI 2 in a XAML island). The mod adds its buttons through XAML diagnostics, the technique used by the Windhawk styler mods by m417z.
- Win+Shift+S starts a new Snipping Tool process that ends right after the snip; the mod holds that exit until the upload finishes (30 s at most).
- **Google Lens** puts the snip on litterbox for 1 hour and opens `lens.google.com/uploadbyurl`. Anyone with that link can see the image until it expires.
- **Copy link** uploads to catbox.moe by default. Anonymous catbox uploads are public and can't be deleted; set a catbox userhash or switch to litterbox in the settings.
- Work in progress: tested on Snipping Tool 11.2609 (Windows 11).

## License

GPL-3.0. Snip Plus contains code adapted from the Windhawk styler mods by m417z, which are GPL-3.0.
