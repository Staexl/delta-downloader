/* Registers Delta as a per-user choice for magnet links and .torrent files.
 *
 * Enabling adds Delta's own ProgID, its Capabilities and a RegisteredApplications entry (what
 * puts Delta in Windows' Default apps and Open with lists). Delta becomes the handler directly
 * only when no program at all is registered. Disabling removes only what Delta wrote. */
#include "associations.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>

#define ASSOC_TEXT 1280
#define APP_KEY L"Software\\DeltaDownloader"
#define CAPS_KEY L"Software\\DeltaDownloader\\Capabilities"
#define REGAPPS_KEY L"Software\\RegisteredApplications"
#define REGAPPS_NAME L"Delta Downloader"
#define MAGNET_RECORD L"MagnetCommand"
#define MAGNET_CLASS L"Software\\Classes\\magnet"
#define TORRENT_EXT L"Software\\Classes\\.torrent"

static int g_notify = 1;

void assoc_set_notify(int enabled) { g_notify = enabled; }

/* Removing something that is already absent is not a failure. */
static int done(LONG status) { return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND; }

static LONG put(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *text) {
    return RegSetKeyValueW(root, key, name, REG_SZ, text, (DWORD)((wcslen(text) + 1) * sizeof(wchar_t)));
}

/* Reads a REG_SZ; returns 1 and fills buffer only when the value exists. */
static int get(HKEY root, const wchar_t *key, const wchar_t *name, wchar_t *buffer, DWORD characters) {
    DWORD bytes = characters * (DWORD)sizeof(wchar_t);
    buffer[0] = 0;
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, buffer, &bytes) != ERROR_SUCCESS) { buffer[0] = 0; return 0; }
    return 1;
}

static int has_default(HKEY root, const wchar_t *key) {
    wchar_t text[ASSOC_TEXT];
    return get(root, key, NULL, text, ASSOC_TEXT) && text[0];
}

static int has_value(HKEY root, const wchar_t *key, const wchar_t *name) {
    wchar_t text[ASSOC_TEXT];
    return get(root, key, name, text, ASSOC_TEXT);
}

static int key_exists(HKEY root, const wchar_t *key) {
    HKEY handle;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS) return 0;
    RegCloseKey(handle);
    return 1;
}

/* Deletes the key only when it has no subkeys and no values. */
static void delete_if_empty(HKEY root, const wchar_t *key) {
    HKEY handle;
    DWORD subkeys = 1, values = 1;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS) return;
    LONG status = RegQueryInfoKeyW(handle, NULL, NULL, NULL, &subkeys, NULL, NULL, &values, NULL, NULL, NULL, NULL);
    RegCloseKey(handle);
    if (status == ERROR_SUCCESS && !subkeys && !values) RegDeleteKeyW(root, key);
}

static int is_magnet(const wchar_t *kind) { return !wcscmp(kind, L"magnet"); }
static const wchar_t *progid(int magnet) { return magnet ? L"DeltaDownloader.magnet" : L"DeltaDownloader.torrent"; }

static void class_key(wchar_t *out, int magnet) { swprintf(out, 160, L"Software\\Classes\\%ls", progid(magnet)); }

/* "--open" takes the link from the raw command line and refuses one that holds a double quote,
 * so a hostile magnet link cannot add options such as --state. Builds before 2.0 wrote "--add". */
static void command_for(wchar_t *out, size_t capacity, const wchar_t *executable) {
    swprintf(out, capacity, L"\"%ls\" --open \"%%1\"", executable);
}

static void legacy_command_for(wchar_t *out, size_t capacity, const wchar_t *executable) {
    swprintf(out, capacity, L"\"%ls\" --add \"%%1\"", executable);
}

static int write_progid(int magnet, const wchar_t *command) {
    wchar_t key[160], command_key[200];
    class_key(key, magnet);
    swprintf(command_key, 200, L"%ls\\shell\\open\\command", key);
    int ok = put(HKEY_CURRENT_USER, key, NULL, magnet ? L"URL:Magnet link" : L"Torrent file") == ERROR_SUCCESS
        && put(HKEY_CURRENT_USER, command_key, NULL, command) == ERROR_SUCCESS;
    if (ok && magnet) ok = put(HKEY_CURRENT_USER, key, L"URL Protocol", L"") == ERROR_SUCCESS;
    return ok;
}

static int write_capabilities(int magnet) {
    int ok = put(HKEY_CURRENT_USER, CAPS_KEY, L"ApplicationName", L"Delta Downloader") == ERROR_SUCCESS
        && put(HKEY_CURRENT_USER, CAPS_KEY, L"ApplicationDescription", L"Download manager for web links and torrents") == ERROR_SUCCESS
        && put(HKEY_CURRENT_USER, REGAPPS_KEY, REGAPPS_NAME, L"Software\\DeltaDownloader\\Capabilities") == ERROR_SUCCESS;
    if (!ok) return 0;
    return magnet ? put(HKEY_CURRENT_USER, CAPS_KEY L"\\URLAssociations", L"magnet", progid(1)) == ERROR_SUCCESS
                  : put(HKEY_CURRENT_USER, CAPS_KEY L"\\FileAssociations", L".torrent", progid(0)) == ERROR_SUCCESS;
}

static int enable_kind(int magnet, const wchar_t *executable) {
    wchar_t command[ASSOC_TEXT];
    command_for(command, ASSOC_TEXT, executable);
    if (!write_progid(magnet, command) || !write_capabilities(magnet)) return 0;
    /* Delta becomes the handler directly only when nothing is registered, per user or machine-wide.
     * The command it wrote is remembered in MagnetCommand, so a moved executable can refresh it
     * while a program that took the class over since is left alone. */
    if (magnet) {
        const wchar_t *open_command = MAGNET_CLASS L"\\shell\\open\\command";
        wchar_t current[ASSOC_TEXT], stored[ASSOC_TEXT], legacy[ASSOC_TEXT];
        legacy_command_for(legacy, ASSOC_TEXT, executable);
        int have_current = get(HKEY_CURRENT_USER, open_command, NULL, current, ASSOC_TEXT) && current[0];
        int have_stored = get(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD, stored, ASSOC_TEXT) && stored[0];
        if (!have_current && !has_default(HKEY_LOCAL_MACHINE, open_command)) {
            if (put(HKEY_CURRENT_USER, MAGNET_CLASS, NULL, L"URL:Magnet link") != ERROR_SUCCESS
                || put(HKEY_CURRENT_USER, MAGNET_CLASS, L"URL Protocol", L"") != ERROR_SUCCESS
                || put(HKEY_CURRENT_USER, open_command, NULL, command) != ERROR_SUCCESS
                || put(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD, command) != ERROR_SUCCESS) return 0;
        } else if (have_current && ((have_stored && !wcscmp(current, stored)) || !wcscmp(current, legacy) || !wcscmp(current, command))) {
            /* Still a command Delta wrote (an older path, or the "--add" form of an earlier build, or this
             * executable's own command): point it at this executable with the current command. */
            if (put(HKEY_CURRENT_USER, open_command, NULL, command) != ERROR_SUCCESS
                || put(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD, command) != ERROR_SUCCESS) return 0;
        } else if (has_value(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD)) {
            /* Another program owns the class now; the record is stale. */
            if (!done(RegDeleteKeyValueW(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD))) return 0;
        }
    } else {
        if (put(HKEY_CURRENT_USER, TORRENT_EXT L"\\OpenWithProgids", progid(0), L"") != ERROR_SUCCESS) return 0;
        if (!has_default(HKEY_CURRENT_USER, TORRENT_EXT) && !has_default(HKEY_LOCAL_MACHINE, TORRENT_EXT)
            && put(HKEY_CURRENT_USER, TORRENT_EXT, NULL, progid(0)) != ERROR_SUCCESS) return 0;
    }
    return 1;
}

static int disable_kind(int magnet, const wchar_t *executable) {
    wchar_t key[160], value[ASSOC_TEXT];
    int ok = 1;
    class_key(key, magnet);
    ok &= done(RegDeleteTreeW(HKEY_CURRENT_USER, key));
    if (magnet) {
        ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, CAPS_KEY L"\\URLAssociations", L"magnet"));
        delete_if_empty(HKEY_CURRENT_USER, CAPS_KEY L"\\URLAssociations");
        /* Delete the magnet class only while it is still the command Delta wrote: this executable,
         * or the recorded command of a previous location. */
        wchar_t stored[ASSOC_TEXT];
        int have_stored = get(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD, stored, ASSOC_TEXT) && stored[0];
        if (get(HKEY_CURRENT_USER, MAGNET_CLASS L"\\shell\\open\\command", NULL, value, ASSOC_TEXT)
            && (StrStrIW(value, executable) || (have_stored && !wcscmp(value, stored))))
            ok &= done(RegDeleteTreeW(HKEY_CURRENT_USER, MAGNET_CLASS));
        ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, APP_KEY, MAGNET_RECORD));
    } else {
        ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, CAPS_KEY L"\\FileAssociations", L".torrent"));
        delete_if_empty(HKEY_CURRENT_USER, CAPS_KEY L"\\FileAssociations");
        ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, TORRENT_EXT L"\\OpenWithProgids", progid(0)));
        delete_if_empty(HKEY_CURRENT_USER, TORRENT_EXT L"\\OpenWithProgids");
        if (get(HKEY_CURRENT_USER, TORRENT_EXT, NULL, value, ASSOC_TEXT) && !wcscmp(value, progid(0)))
            ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, TORRENT_EXT, NULL));
    }
    /* When neither kind is registered any more, drop the Capabilities and the Default apps entry. */
    wchar_t other[160];
    class_key(other, 1);
    int any = key_exists(HKEY_CURRENT_USER, other);
    class_key(other, 0);
    any |= key_exists(HKEY_CURRENT_USER, other);
    if (!any) {
        ok &= done(RegDeleteTreeW(HKEY_CURRENT_USER, CAPS_KEY));
        ok &= done(RegDeleteKeyValueW(HKEY_CURRENT_USER, REGAPPS_KEY, REGAPPS_NAME));
        delete_if_empty(HKEY_CURRENT_USER, APP_KEY);
    }
    return ok;
}

int assoc_set(const wchar_t *kind, int enable, const wchar_t *executable) {
    if (!kind || !executable || !executable[0]) return 0;
    if (wcscmp(kind, L"magnet") && wcscmp(kind, L"torrent")) return 0;
    int magnet = is_magnet(kind);
    int ok = enable ? enable_kind(magnet, executable) : disable_kind(magnet, executable);
    if (ok && g_notify) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return ok;
}

int assoc_registered(const wchar_t *kind, const wchar_t *executable) {
    wchar_t key[200], value[ASSOC_TEXT];
    if (!kind || !executable || !executable[0]) return 0;
    class_key(key, is_magnet(kind));
    wcscat(key, L"\\shell\\open\\command");
    return get(HKEY_CURRENT_USER, key, NULL, value, ASSOC_TEXT) && StrStrIW(value, executable) != NULL;
}
