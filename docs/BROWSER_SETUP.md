# Connect Chrome or Edge to Delta

The browser extension (version 1.4.0) hands things from your browser to the Delta Downloader app on this computer:

- **Your browser's downloads.** Delta takes them with the page's cookies and referrer, so sign-in links and hotlink-protected files work. If Delta cannot take one, Chrome keeps it.
- **Videos.** Direct video files and HLS streams (`.m3u8`) are saved by Delta. Video pages (YouTube and similar) go through yt-dlp.
- **Links.** HTTP, HTTPS and magnet links from the right-click menu or the toolbar window, and `.torrent` files.

Two small pieces make it work. The extension lives in the browser. A "native messaging host" is Delta's own program (`DeltaDownloader.exe --native-host`), which the browser starts on demand and which hands the request to the running Delta, or starts Delta if it is closed. The browser finds that host through a per-user registry entry that `install-browser.ps1` creates.

## Set up (about two minutes)

1. Keep `DeltaDownloader.exe` where you want it to stay (by default the script looks for `submission\DeltaDownloader.exe` in this project folder; use `-ExePath` for another place). If you move it later, run the script again.
2. **Load the extension.**
   - Chrome: open `chrome://extensions`. Edge: open `edge://extensions`.
   - Turn on **Developer mode**, choose **Load unpacked**, and pick the project's `browser-extension` folder.
   - Copy the **ID** the browser shows for "Delta Downloader" (32 letters, a to p). The version should read 1.4.0.
3. **Register the host.** In PowerShell, from the project folder:

   ```
   ./install-browser.ps1 -ExtensionId YOUR_EXTENSION_ID
   ```

   Windows PowerShell 5.1 and PowerShell 7 both work. No administrator access is needed. Add `-ExePath "C:\path\to\DeltaDownloader.exe"` if Delta is not in `submission\`. Add `-DryRun` first if you want to see what would be written without writing anything.
4. Open the toolbar window (the Δ button). It should say **Connected** with Delta's version.
5. **Chrome 158 and later: also register machine-wide.** Since version 158, Chrome no longer finds a per-user host for an extension loaded with **Load unpacked**: the extension then reports "Delta is not connected to this browser yet" even though step 3 succeeded (Chrome's own log, started with `--enable-logging`, says "Can't find manifest for native messaging host com.delta.downloader"). Run the script once more from a PowerShell window opened **as administrator**:

   ```
   ./install-browser.ps1 -ExtensionId YOUR_EXTENSION_ID -MachineWide
   ```

   This adds the same entries under `HKEY_LOCAL_MACHINE`, which Chrome still reads. It takes effect at once, without restarting Chrome.

If you load the same folder in both Chrome and Edge the extension ID is normally the same. If the two browsers show different IDs, pass both: `-ExtensionId ID1,ID2`.

## Updating from an older version

Replace the files in the `browser-extension` folder (keep the same folder so the ID stays the same), then open `chrome://extensions` and press **Reload** on Delta Downloader. Version 1.2.0 asked for new permissions (below) and 1.3.0 and 1.4.0 add none; the browser may show the extension as needing review until you accept them.

## Permissions, and why

| Permission | Used for |
|---|---|
| `nativeMessaging` | Talking to the Delta program on this computer. |
| `downloads` | Noticing your browser's downloads so Delta can take them, and giving one back to Chrome when Delta cannot. |
| `cookies` | Sending the cookies for the download's address with it, so sign-in and hotlink-protected files work. Cookies go only to your own Delta app, never over the network by the extension. |
| `webRequest` | Seeing video and stream addresses a page loads (nothing is changed or blocked), and telling a normal download from a form submission. |
| `contextMenus` | The right-click entries. |
| `storage` | The catching switch, the last result and the per-tab video list. |
| `notifications` | Short notes such as "Delta is downloading file.zip" or the reason Delta could not take something. |
| Access to all sites | The video and cookie features work on any site, and the small "Download" button over videos needs a script in each page. |

No remote code, no analytics, nothing is sent anywhere except to the Delta program on this computer.

## Using it

- **Downloads in the browser** go to Delta by themselves. The toolbar window has a **Catch browser downloads** switch; switch it off and Chrome keeps everything again.
- **Let Chrome keep one download:** hold **Alt** and click the link. Downloads from `blob:` addresses, from forms that POST, from private (incognito) windows, and from other extensions are always left to Chrome.
- **`.torrent` files** are downloaded by Chrome first; when one finishes, Delta opens it and Chrome's list entry is removed (the file stays in your downloads folder).
- **Magnet links:** a normal click on a magnet link goes to Delta. If Delta cannot take it, the browser opens it the usual way.
- **Right-click** a link, image, video or audio element: **Download with Delta Downloader**. On a video: **Download this video with Delta**. On the page itself: **Download the video on this page with Delta**.
- **Videos on a page:** the toolbar icon shows how many videos or streams it saw on the current tab. Open the toolbar window to see the list and press **Download** next to one. **Download the video on this page (yt-dlp)** hands the whole page to yt-dlp.
- **Video or MP3, and the quality** (1.3.0): above the video list, choose **Video** or **MP3 audio**, and for video a quality: **Best quality**, or a cap from 2160p down to 360p. Delta takes the largest picture that fits the cap (the smallest one when every picture is taller). **MP3 audio** saves the sound only, with the title, artist and the thumbnail as cover art; it needs ffmpeg. The choice is remembered, shown next to each video in the list, and also used by the right-click menu and the button over videos, which reads **Download MP3** in MP3 mode.
- **Hover over a video** (at least 240 by 135 pixels) and a **Download** button appears in its corner. It is hidden in full screen. With the keyboard: focus the video, press Tab, then Enter.
- After a send, the toolbar icon shows a green check for a few seconds when Delta took it, or a red `!` when it did not. The toolbar window shows the last result.
- Delta starts by itself if it is not running. Downloads caught from the browser do not bring Delta to the front.

## Video pages need yt-dlp and ffmpeg

Saving a page video (YouTube and similar) uses two free tools. Install them once, from PowerShell:

```
winget install yt-dlp.yt-dlp
winget install Gyan.FFmpeg
```

Open Delta again afterwards. The toolbar window shows which one is missing and has a Copy button. Direct video files and plain HLS streams do not need them, unless you save them as MP3: MP3 always needs ffmpeg.

## Exactly what `install-browser.ps1` writes

| What | Where |
|---|---|
| Host manifest file (name `com.delta.downloader`, `path` to `DeltaDownloader.exe`, `type` stdio, `allowed_origins` with `chrome-extension://<ID>/`) | `browser-extension\com.delta.downloader.json` in this project folder |
| Registry key, default value = path of that manifest | `HKEY_CURRENT_USER\Software\Google\Chrome\NativeMessagingHosts\com.delta.downloader` |
| Registry key, default value = path of that manifest | `HKEY_CURRENT_USER\Software\Microsoft\Edge\NativeMessagingHosts\com.delta.downloader` |

With `-MachineWide` (administrator only) the same two keys are also written under `HKEY_LOCAL_MACHINE\SOFTWARE\Google\Chrome\NativeMessagingHosts\` and `HKEY_LOCAL_MACHINE\SOFTWARE\Microsoft\Edge\NativeMessagingHosts\`.

Nothing else: no browser preference or download setting, no scheduled task. Only the extension ID you give may use the host: the browser refuses any other extension.

## Undo

```
./install-browser.ps1 -Uninstall
```

removes the two registry keys and the manifest file (`-Uninstall -DryRun` only lists them). If you registered machine-wide, run `./install-browser.ps1 -Uninstall -MachineWide` as administrator instead. Then remove the extension on the browser's extensions page. Delta itself is not touched.

## If something goes wrong

| Message or symptom | What it means and what to do |
|---|---|
| "Delta is not connected to this browser yet. Follow docs\BROWSER_SETUP.md" | The browser cannot find the host. Run `install-browser.ps1` (step 3). If it still appears in Chrome 158 or later, register machine-wide (step 5). |
| A page video fails with "Requested format is not available" | YouTube needs a JavaScript runtime for signed-in downloads. Delta passes Deno or Node.js to yt-dlp when one is installed (`winget install DenoLand.Deno`, or Node.js from nodejs.org); without one it leaves your YouTube cookies out, so public videos still download. Press Retry on the job after installing. |
| "Delta does not recognise this extension." | The extension ID differs from the one registered, for example because you loaded the folder from another place. Run `install-browser.ps1` again with the ID shown on the extensions page. |
| "Delta did not answer. Try again" | The host program started but ended without a reply, or the path in the manifest is wrong (Delta was moved or deleted). Run `install-browser.ps1` again. |
| "Delta is open but not answering" | Delta's window exists but is busy or hung. Wait a moment; if it stays, close Delta from Task Manager and try again. |
| "Delta could not add this download." | Delta declined it (list full, bad destination, unreadable torrent). Chrome keeps the download. Check Delta. |
| "Video pages need yt-dlp. Install it with: winget install yt-dlp.yt-dlp" | See the winget commands above. |
| "MP3 needs ffmpeg. Install it with: winget install Gyan.FFmpeg" | Install ffmpeg with that command, open Delta again, then send the video again (or choose **Video** instead). |
| "Delta can't use this link." | Delta rejected the address (for example it is too long or has a user name in it). Use the direct link. |
| The extension does nothing after an update | Open `chrome://extensions` and press Reload on Delta Downloader, then refresh open tabs (older tabs keep the old page script until refreshed). |
| A download still goes to Chrome | Catching is switched off in the toolbar window, you held Alt, the link was a `blob:` or form download, or Delta refused it (see the notification). |
| Another download manager takes the file first | Programs such as Internet Download Manager hook the browser's network layer and grab certain file types before any extension sees them. Turn off that program's browser integration if you want Delta to have them. |
| No videos listed | Play the video first; the list fills as the page loads media. Videos from sites like YouTube are fragments, so use **Download the video on this page (yt-dlp)**. |

## If Internet Download Manager (IDM) is installed

IDM's "advanced browser integration" watches the browser's network traffic and takes file downloads (anything served as a binary file, PDF, archive and the like) before Chrome or this extension sees them. On a computer with IDM that integration answers the request itself ("204 Intercepted by the IDM Advanced Integration"), so Delta never gets to catch those downloads. This was seen on the development computer, even in a separate test Chrome.

To let Delta catch downloads, open IDM, go to **Downloads > Options > General** and switch off **Use advanced browser integration** (wording as found in IDM's own program file; the menu path may differ between IDM versions). Delta's extension does not change any IDM setting. Links you send from the right-click menu or the toolbar window are not affected, because Delta downloads those itself.

## Magnet links and .torrent files outside the browser

Separately from the extension, Delta can register itself in Windows for magnet links and `.torrent` files (Settings in Delta). Windows then calls `DeltaDownloader.exe --open "<link or file>"`, which hands it to the running Delta or starts it. That does not need the extension or this script.

Protocol reference: [Chrome native messaging](https://developer.chrome.com/docs/extensions/develop/concepts/native-messaging) and [Edge native messaging](https://learn.microsoft.com/en-us/microsoft-edge/extensions/developer-guide/native-messaging).

Checked: the extension itself, in a separate Chrome 158 with a stand-in for the native host (`node tests\browser\run.mjs`); the real host and Delta with `tests\run_native_host.py`; and end to end in a real Chrome 158 profile, where a YouTube page video went from the Download button to a finished file.
