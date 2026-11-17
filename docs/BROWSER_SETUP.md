# Connect Chrome or Edge to Delta

The browser extension sends links to the Delta Downloader app on this computer: web links (HTTP and HTTPS) and magnet links. It does not intercept your browser's own downloads, and it does not read cookies or sign-in details.

Two small pieces make it work. The extension lives in the browser. A "native messaging host" is Delta's own program (`DeltaDownloader.exe --native-host`), which the browser starts on demand and which hands the link to the running Delta, or starts Delta if it is closed. The browser finds that host through a per-user registry entry that `install-browser.ps1` creates.

## Set up (about two minutes)

1. Keep `DeltaDownloader.exe` where you want it to stay (by default the script looks for `submission\DeltaDownloader.exe` in this project folder; use `-ExePath` for another place). If you move it later, run the script again.
2. **Load the extension.**
   - Chrome: open `chrome://extensions`. Edge: open `edge://extensions`.
   - Turn on **Developer mode**, choose **Load unpacked**, and pick the project's `browser-extension` folder.
   - Copy the **ID** the browser shows for "Delta Downloader" (32 letters, a to p). The version should read 1.1.0.
3. **Register the host.** In PowerShell, from the project folder:

   ```
   ./install-browser.ps1 -ExtensionId YOUR_EXTENSION_ID
   ```

   Windows PowerShell 5.1 and PowerShell 7 both work. No administrator access is needed. Add `-ExePath "C:\path\to\DeltaDownloader.exe"` if Delta is not in `submission\`. Add `-DryRun` first if you want to see what would be written without writing anything.
4. Close the browser's extension page and try it: right-click a link and choose **Download with Delta Downloader**. The same entry appears on magnet links.

If you load the same folder in both Chrome and Edge the extension ID is normally the same. If the two browsers show different IDs, pass both: `-ExtensionId ID1,ID2`.

## Using it

- **Right-click a link**, image, video or audio element: **Download with Delta Downloader**. It works on `http://`, `https://` and `magnet:` links.
- **Toolbar button**: opens a small window where you can paste a link (HTTP, HTTPS or magnet) or use the current tab's address. The window also shows Delta's reply to the last right-click.
- After a right-click send, the toolbar icon shows a green check for a few seconds when Delta took the link, or a red `!` when it did not. Click the icon to read the reason.
- Delta starts by itself if it is not running. If it is running, the window is brought forward.
- Replies you may see: "Sent to Delta." / "Starting Delta. The link will be added when it opens." / "Delta did not add this link. It may already be in the list." / "Delta is open but not answering. Try again in a moment." / "Use a valid HTTP, HTTPS or magnet link."
- Links that need you to be signed in, pages that stream video, and DRM-protected media cannot be handed over: copy the direct file link instead.

## Exactly what `install-browser.ps1` writes

| What | Where |
|---|---|
| Host manifest file (name `com.delta.downloader`, `path` to `DeltaDownloader.exe`, `type` stdio, `allowed_origins` with `chrome-extension://<ID>/`) | `browser-extension\com.delta.downloader.json` in this project folder |
| Registry key, default value = path of that manifest | `HKEY_CURRENT_USER\Software\Google\Chrome\NativeMessagingHosts\com.delta.downloader` |
| Registry key, default value = path of that manifest | `HKEY_CURRENT_USER\Software\Microsoft\Edge\NativeMessagingHosts\com.delta.downloader` |

Nothing else: no administrator rights, nothing under `HKEY_LOCAL_MACHINE`, no browser preference or download setting, no scheduled task. Only the extension ID you give may use the host: the browser refuses any other extension.

## Undo

```
./install-browser.ps1 -Uninstall
```

removes the two registry keys and the manifest file (`-Uninstall -DryRun` only lists them). Then remove the extension on the browser's extensions page. Delta itself is not touched.

## If something goes wrong

| Message in the extension | What it means and what to do |
|---|---|
| "Delta is not connected to this browser yet. Follow docs\BROWSER_SETUP.md" | The host is not registered for this browser. Run `install-browser.ps1` (step 3), then try again. |
| "Delta does not recognise this extension." | The extension ID differs from the one registered, for example because you loaded the folder from another place. Run `install-browser.ps1` again with the ID shown on the extensions page. |
| "Delta did not answer. Try again" | The host program started but ended without a reply, or the path in the manifest is wrong (Delta was moved or deleted). Run `install-browser.ps1` again. |
| "Delta is open but not answering" | Delta's window exists but is busy or hung. Wait a moment; if it stays, close Delta from Task Manager and try again. |
| "Delta did not add this link. It may already be in the list." | Delta refused it: a duplicate, or not something Delta can download. Check the list in Delta. |

## Magnet links and .torrent files outside the browser

Separately from the extension, Delta can register itself in Windows for magnet links and `.torrent` files (Settings in Delta). Windows then calls `DeltaDownloader.exe --open "<link or file>"`, which hands it to the running Delta or starts it. That does not need the extension or this script.

Protocol reference: [Chrome native messaging](https://developer.chrome.com/docs/extensions/develop/concepts/native-messaging) and [Edge native messaging](https://learn.microsoft.com/en-us/microsoft-edge/extensions/developer-guide/native-messaging).

Not done and not claimed: the extension has been checked with scripts against the host, but this guide has not been run in a real Chrome or Edge on this computer.
