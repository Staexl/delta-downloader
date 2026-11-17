/* Unit test for src\associations.c. Every registry write happens inside a sandbox: HKEY_CURRENT_USER
 * and HKEY_LOCAL_MACHINE are redirected for this process with RegOverridePredefKey to keys under
 * HKCU\Software\DeltaDownloaderTest\<unique>. The sandbox keys are opened before the redirect, the
 * test aborts before any write if a redirect fails, and the redirects and the sandbox are removed
 * on every path out of main. */
#include "associations.h"
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define SANDBOX_BASE L"Software\\DeltaDownloaderTest"
#define EXE L"C:\\Tools\\Delta\\DeltaDownloader.exe"
#define EXE_SPACES L"C:\\Program Files\\Delta Downloader\\Delta Downloader.exe"
#define OTHER_CMD L"\"C:\\Fake\\BitTorrent.exe\" \"%1\" /SHELLASSOC"
#define MAGNET L"Software\\Classes\\magnet"
#define MAGNET_CMD L"Software\\Classes\\magnet\\shell\\open\\command"
#define TORRENT L"Software\\Classes\\.torrent"
#define DELTA_MAGNET L"Software\\Classes\\DeltaDownloader.magnet"
#define DELTA_TORRENT L"Software\\Classes\\DeltaDownloader.torrent"
#define CAPS L"Software\\DeltaDownloader\\Capabilities"

static HKEY g_user, g_machine;     /* sandbox roots standing in for HKCU and HKLM */
static int g_failures_in_case;

#define CHECK(condition) do { if (!(condition)) { g_failures_in_case++; wprintf(L"    check failed (line %d): %hs\n", __LINE__, #condition); } } while (0)

/* ------------------------------------------------------------ registry helpers (redirected) */

static void put(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *text) {
    LONG status = RegSetKeyValueW(root, key, name, REG_SZ, text, (DWORD)((wcslen(text) + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) { g_failures_in_case++; wprintf(L"    setup write failed: %ls\n", key); }
}

static int get(HKEY root, const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD characters) {
    DWORD bytes = characters * (DWORD)sizeof(wchar_t);
    out[0] = 0;
    return RegGetValueW(root, key, name, RRF_RT_REG_SZ, NULL, out, &bytes) == ERROR_SUCCESS;
}

static int equals(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *expected) {
    wchar_t value[1400];
    return get(root, key, name, value, 1400) && !wcscmp(value, expected);
}

static int has_value(HKEY root, const wchar_t *key, const wchar_t *name) {
    wchar_t value[1400];
    return get(root, key, name, value, 1400);
}

static int key_exists(HKEY root, const wchar_t *key) {
    HKEY handle;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS) return 0;
    RegCloseKey(handle);
    return 1;
}

/* Text dump of a key and everything below it, to compare "unchanged" as a whole. */
static void dump(HKEY root, const wchar_t *key, wchar_t *out, size_t capacity) {
    HKEY handle;
    out[0] = 0;
    if (RegOpenKeyExW(root, key, 0, KEY_READ, &handle) != ERROR_SUCCESS) { wcscpy(out, L"<absent>"); return; }
    wchar_t line[1600], name[300];
    for (DWORD i = 0;; i++) {
        DWORD name_length = 300, type, bytes = sizeof(line) - 16;
        wchar_t data[700];
        bytes = sizeof(data);
        if (RegEnumValueW(handle, i, name, &name_length, NULL, &type, (BYTE *)data, &bytes) != ERROR_SUCCESS) break;
        swprintf(line, 1600, L"[%ls] %ls (%lu)=%ls\n", key, name, (unsigned long)type, type == REG_SZ ? data : L"?");
        if (wcslen(out) + wcslen(line) + 1 < capacity) wcscat(out, line);
    }
    for (DWORD i = 0;; i++) {
        DWORD name_length = 300;
        if (RegEnumKeyExW(handle, i, name, &name_length, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
        wchar_t child[700], text[8000];
        swprintf(child, 700, L"%ls\\%ls", key, name);
        dump(root, child, text, 8000);
        if (wcslen(out) + wcslen(text) + 1 < capacity) wcscat(out, text);
    }
    RegCloseKey(handle);
}

static void reset(void) {
    RegDeleteTreeW(g_user, NULL);
    RegDeleteTreeW(g_machine, NULL);
}

/* The other program, set up like the real machine. */
static void install_other_program(void) {
    put(HKEY_CURRENT_USER, MAGNET, NULL, L"Magnet URI");
    put(HKEY_CURRENT_USER, MAGNET, L"URL Protocol", L"");
    put(HKEY_CURRENT_USER, MAGNET, L"Content Type", L"application/x-magnet");
    put(HKEY_CURRENT_USER, MAGNET L"\\DefaultIcon", NULL, L"C:\\Fake\\maindoc.ico");
    put(HKEY_CURRENT_USER, MAGNET L"\\shell", NULL, L"open");
    put(HKEY_CURRENT_USER, MAGNET_CMD, NULL, OTHER_CMD);
    put(HKEY_CURRENT_USER, TORRENT, NULL, L"BitTorrent");
    put(HKEY_CURRENT_USER, TORRENT, L"Content Type", L"application/x-bittorrent");
    put(HKEY_CURRENT_USER, TORRENT L"\\OpenWithProgids", L"BitTorrent", L"");
}

static int other_program_intact(void) {
    return equals(HKEY_CURRENT_USER, MAGNET, NULL, L"Magnet URI")
        && has_value(HKEY_CURRENT_USER, MAGNET, L"URL Protocol")
        && equals(HKEY_CURRENT_USER, MAGNET, L"Content Type", L"application/x-magnet")
        && equals(HKEY_CURRENT_USER, MAGNET L"\\DefaultIcon", NULL, L"C:\\Fake\\maindoc.ico")
        && equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, OTHER_CMD)
        && equals(HKEY_CURRENT_USER, TORRENT, NULL, L"BitTorrent")
        && equals(HKEY_CURRENT_USER, TORRENT, L"Content Type", L"application/x-bittorrent")
        && has_value(HKEY_CURRENT_USER, TORRENT L"\\OpenWithProgids", L"BitTorrent");
}

static int no_delta_traces(void) {
    return !key_exists(HKEY_CURRENT_USER, DELTA_MAGNET) && !key_exists(HKEY_CURRENT_USER, DELTA_TORRENT)
        && !key_exists(HKEY_CURRENT_USER, L"Software\\DeltaDownloader")
        && !has_value(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"Delta Downloader")
        && !has_value(HKEY_CURRENT_USER, TORRENT L"\\OpenWithProgids", L"DeltaDownloader.torrent");
}

static int delta_listed(int magnet) {
    if (!equals(HKEY_CURRENT_USER, CAPS, L"ApplicationName", L"Delta Downloader")) return 0;
    if (!equals(HKEY_CURRENT_USER, CAPS, L"ApplicationDescription", L"Download manager for web links and torrents")) return 0;
    if (!equals(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"Delta Downloader", L"Software\\DeltaDownloader\\Capabilities")) return 0;
    return magnet ? equals(HKEY_CURRENT_USER, CAPS L"\\URLAssociations", L"magnet", L"DeltaDownloader.magnet")
                  : equals(HKEY_CURRENT_USER, CAPS L"\\FileAssociations", L".torrent", L"DeltaDownloader.torrent");
}

/* ------------------------------------------------------------ cases */

static void case_other_program(void) {
    wchar_t before[8000], after[8000];
    install_other_program();
    dump(HKEY_CURRENT_USER, MAGNET, before, 8000);
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(assoc_set(L"torrent", 1, EXE));
    CHECK(other_program_intact());
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET, NULL, L"URL:Magnet link"));
    CHECK(has_value(HKEY_CURRENT_USER, DELTA_MAGNET, L"URL Protocol"));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, L"\"" EXE L"\" --open \"%1\""));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT, NULL, L"Torrent file"));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, L"\"" EXE L"\" --open \"%1\""));
    CHECK(delta_listed(1) && delta_listed(0));
    CHECK(has_value(HKEY_CURRENT_USER, TORRENT L"\\OpenWithProgids", L"DeltaDownloader.torrent"));
    CHECK(assoc_registered(L"magnet", EXE) && assoc_registered(L"torrent", EXE));
    dump(HKEY_CURRENT_USER, MAGNET, after, 8000);
    CHECK(!wcscmp(before, after));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(other_program_intact());
    dump(HKEY_CURRENT_USER, MAGNET, after, 8000);
    CHECK(!wcscmp(before, after));
    CHECK(no_delta_traces());
    CHECK(!assoc_registered(L"magnet", EXE) && !assoc_registered(L"torrent", EXE));
}

static void case_nothing_registered(void) {
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(assoc_set(L"torrent", 1, EXE));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, L"\"" EXE L"\" --open \"%1\""));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET, NULL, L"URL:Magnet link"));
    CHECK(has_value(HKEY_CURRENT_USER, MAGNET, L"URL Protocol"));
    CHECK(equals(HKEY_CURRENT_USER, TORRENT, NULL, L"DeltaDownloader.torrent"));
    CHECK(assoc_registered(L"magnet", EXE) && assoc_registered(L"torrent", EXE));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
    CHECK(!has_value(HKEY_CURRENT_USER, TORRENT, NULL));
    CHECK(no_delta_traces());
    CHECK(!assoc_registered(L"magnet", EXE) && !assoc_registered(L"torrent", EXE));
}

static void case_machine_wide_handler(void) {
    put(HKEY_LOCAL_MACHINE, MAGNET_CMD, NULL, L"\"C:\\Machine\\App.exe\" \"%1\"");
    put(HKEY_LOCAL_MACHINE, TORRENT, NULL, L"MachineApp.torrent");
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(assoc_set(L"torrent", 1, EXE));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
    CHECK(!has_value(HKEY_CURRENT_USER, TORRENT, NULL));
    CHECK(assoc_registered(L"magnet", EXE) && assoc_registered(L"torrent", EXE));
    CHECK(delta_listed(1) && delta_listed(0));
    CHECK(equals(HKEY_LOCAL_MACHINE, TORRENT, NULL, L"MachineApp.torrent"));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(no_delta_traces());
    CHECK(equals(HKEY_LOCAL_MACHINE, MAGNET_CMD, NULL, L"\"C:\\Machine\\App.exe\" \"%1\""));
    CHECK(equals(HKEY_LOCAL_MACHINE, TORRENT, NULL, L"MachineApp.torrent"));
}

static void case_taken_over_later(void) {
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(assoc_set(L"torrent", 1, EXE));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, L"\"" EXE L"\" --open \"%1\""));
    install_other_program();   /* the other program takes the class and the default afterwards */
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(other_program_intact());
    CHECK(no_delta_traces());
}

static void case_idempotent(void) {
    wchar_t once[16000], twice[16000], text[16000];
    install_other_program();
    CHECK(assoc_set(L"magnet", 1, EXE) && assoc_set(L"torrent", 1, EXE));
    dump(HKEY_CURRENT_USER, L"Software", once, 16000);
    CHECK(assoc_set(L"magnet", 1, EXE) && assoc_set(L"torrent", 1, EXE));
    dump(HKEY_CURRENT_USER, L"Software", twice, 16000);
    CHECK(!wcscmp(once, twice));
    CHECK(assoc_set(L"magnet", 0, EXE) && assoc_set(L"torrent", 0, EXE));
    dump(HKEY_CURRENT_USER, L"Software", once, 16000);
    CHECK(assoc_set(L"magnet", 0, EXE) && assoc_set(L"torrent", 0, EXE));
    dump(HKEY_CURRENT_USER, L"Software", text, 16000);
    CHECK(!wcscmp(once, text));
    CHECK(other_program_intact() && no_delta_traces());
    /* disabling on a completely clean profile is also harmless */
    reset();
    CHECK(assoc_set(L"magnet", 0, EXE) && assoc_set(L"torrent", 0, EXE));
    CHECK(no_delta_traces());
}

static void case_spaces_in_path(void) {
    const wchar_t *expected = L"\"" EXE_SPACES L"\" --open \"%1\"";
    CHECK(assoc_set(L"magnet", 1, EXE_SPACES) && assoc_set(L"torrent", 1, EXE_SPACES));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, expected));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, expected));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, expected));
    CHECK(assoc_registered(L"magnet", EXE_SPACES) && assoc_registered(L"torrent", EXE_SPACES));
    CHECK(!assoc_registered(L"magnet", EXE));   /* a different executable is not "this" Delta */
    CHECK(assoc_set(L"magnet", 0, EXE_SPACES) && assoc_set(L"torrent", 0, EXE_SPACES));
    CHECK(no_delta_traces() && !key_exists(HKEY_CURRENT_USER, MAGNET));
}

static void case_capabilities_lifetime(void) {
    install_other_program();
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(delta_listed(1));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(!key_exists(HKEY_CURRENT_USER, CAPS));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"Delta Downloader"));
    CHECK(!key_exists(HKEY_CURRENT_USER, L"Software\\DeltaDownloader"));

    CHECK(assoc_set(L"magnet", 1, EXE) && assoc_set(L"torrent", 1, EXE));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(delta_listed(0));                                   /* torrent keeps Capabilities and the Default apps entry */
    CHECK(!has_value(HKEY_CURRENT_USER, CAPS L"\\URLAssociations", L"magnet"));
    CHECK(!key_exists(HKEY_CURRENT_USER, DELTA_MAGNET) && key_exists(HKEY_CURRENT_USER, DELTA_TORRENT));
    CHECK(assoc_registered(L"torrent", EXE) && !assoc_registered(L"magnet", EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(no_delta_traces());
    CHECK(other_program_intact());

    /* disabling torrent first, keeping magnet */
    CHECK(assoc_set(L"magnet", 1, EXE) && assoc_set(L"torrent", 1, EXE));
    CHECK(assoc_set(L"torrent", 0, EXE));
    CHECK(delta_listed(1));
    CHECK(!has_value(HKEY_CURRENT_USER, TORRENT L"\\OpenWithProgids", L"DeltaDownloader.torrent"));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(no_delta_traces() && other_program_intact());
}

static void case_foreign_delta_key_survives(void) {
    put(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"Unrelated", L"keep me");
    CHECK(assoc_set(L"magnet", 1, EXE) && assoc_set(L"magnet", 0, EXE));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"Unrelated", L"keep me"));
    CHECK(!key_exists(HKEY_CURRENT_USER, CAPS));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
}

#define EXE_A L"C:\\Old Place\\DeltaDownloader.exe"
#define EXE_B L"D:\\New Place\\DeltaDownloader.exe"
#define CMD_A L"\"" EXE_A L"\" --open \"%1\""
#define CMD_B L"\"" EXE_B L"\" --open \"%1\""

static void case_moved_refresh(void) {
    CHECK(assoc_set(L"magnet", 1, EXE_A) && assoc_set(L"torrent", 1, EXE_A));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, CMD_A));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", CMD_A));
    CHECK(!assoc_registered(L"magnet", EXE_B));          /* the switch shows off after a move */
    CHECK(assoc_set(L"magnet", 1, EXE_B) && assoc_set(L"torrent", 1, EXE_B));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, TORRENT, NULL, L"DeltaDownloader.torrent"));
    CHECK(assoc_registered(L"magnet", EXE_B) && assoc_registered(L"torrent", EXE_B));
    CHECK(!assoc_registered(L"magnet", EXE_A) && !assoc_registered(L"torrent", EXE_A));
    {   /* nothing anywhere names the old path */
        wchar_t text[16000];
        dump(HKEY_CURRENT_USER, L"Software", text, 16000);
        CHECK(!wcsstr(text, L"Old Place"));
        CHECK(wcsstr(text, L"New Place") != NULL);
    }
}

static void case_moved_disable(void) {
    CHECK(assoc_set(L"magnet", 1, EXE_A) && assoc_set(L"torrent", 1, EXE_A));
    CHECK(assoc_set(L"magnet", 0, EXE_B) && assoc_set(L"torrent", 0, EXE_B));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
    CHECK(!key_exists(HKEY_CURRENT_USER, DELTA_MAGNET) && !key_exists(HKEY_CURRENT_USER, DELTA_TORRENT));
    CHECK(!has_value(HKEY_CURRENT_USER, TORRENT, NULL));
    CHECK(!key_exists(HKEY_CURRENT_USER, CAPS));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\RegisteredApplications", L"Delta Downloader"));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(no_delta_traces());
}

static void case_moved_then_taken_over(void) {
    CHECK(assoc_set(L"magnet", 1, EXE_A) && assoc_set(L"torrent", 1, EXE_A));
    install_other_program();
    CHECK(assoc_set(L"magnet", 1, EXE_B) && assoc_set(L"torrent", 1, EXE_B));
    CHECK(other_program_intact());
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(delta_listed(1) && delta_listed(0));
    CHECK(assoc_set(L"magnet", 0, EXE_B) && assoc_set(L"torrent", 0, EXE_B));
    CHECK(other_program_intact());
    CHECK(no_delta_traces());
}

static void case_magnet_record_and_foreign_value(void) {
    put(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"Unrelated", L"keep me");
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", L"\"" EXE L"\" --open \"%1\""));
    CHECK(assoc_set(L"magnet", 0, EXE));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"Unrelated", L"keep me"));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET) && !key_exists(HKEY_CURRENT_USER, CAPS));
    /* and from a moved path */
    CHECK(assoc_set(L"magnet", 1, EXE_A) && assoc_set(L"magnet", 0, EXE_B));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"Unrelated", L"keep me"));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
}

/* Registrations written by builds before 2.0 used --add, which let a link holding a quote add options. */
#define OLD_A L"\"" EXE_A L"\" --add \"%1\""
#define OLD_EXE L"\"" EXE L"\" --add \"%1\""

static void write_old_registration(const wchar_t *exe_command, int with_record) {
    put(HKEY_CURRENT_USER, DELTA_MAGNET, NULL, L"URL:Magnet link");
    put(HKEY_CURRENT_USER, DELTA_MAGNET, L"URL Protocol", L"");
    put(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, exe_command);
    put(HKEY_CURRENT_USER, DELTA_TORRENT, NULL, L"Torrent file");
    put(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, exe_command);
    put(HKEY_CURRENT_USER, MAGNET, NULL, L"URL:Magnet link");
    put(HKEY_CURRENT_USER, MAGNET, L"URL Protocol", L"");
    put(HKEY_CURRENT_USER, MAGNET_CMD, NULL, exe_command);
    put(HKEY_CURRENT_USER, TORRENT, NULL, L"DeltaDownloader.torrent");
    if (with_record) put(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", exe_command);
}

static void case_upgrade_from_add_command(void) {
    write_old_registration(OLD_A, 1);
    CHECK(assoc_set(L"magnet", 1, EXE_A) && assoc_set(L"torrent", 1, EXE_A));      /* same path: only the command form changes */
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, CMD_A));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, CMD_A));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, CMD_A));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", CMD_A));
    CHECK(assoc_registered(L"magnet", EXE_A) && assoc_registered(L"torrent", EXE_A));
    {
        wchar_t text[16000];
        dump(HKEY_CURRENT_USER, L"Software", text, 16000);
        CHECK(wcsstr(text, L"--add") == NULL);
    }
    CHECK(assoc_set(L"magnet", 0, EXE_A) && assoc_set(L"torrent", 0, EXE_A));
    CHECK(no_delta_traces() && !key_exists(HKEY_CURRENT_USER, MAGNET));
}

static void case_upgrade_from_add_command_moved(void) {
    write_old_registration(OLD_A, 1);
    CHECK(assoc_set(L"magnet", 1, EXE_B) && assoc_set(L"torrent", 1, EXE_B));      /* the executable moved as well */
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, CMD_B));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", CMD_B));
    {
        wchar_t text[16000];
        dump(HKEY_CURRENT_USER, L"Software", text, 16000);
        CHECK(wcsstr(text, L"--add") == NULL && wcsstr(text, L"Old Place") == NULL);
    }
}

static void case_upgrade_without_record(void) {
    /* an older build that never wrote the MagnetCommand record: the --add command of this very executable is Delta's own */
    write_old_registration(OLD_EXE, 0);
    CHECK(assoc_set(L"magnet", 1, EXE));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, L"\"" EXE L"\" --open \"%1\""));
    CHECK(equals(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand", L"\"" EXE L"\" --open \"%1\""));
    CHECK(assoc_set(L"magnet", 0, EXE) && assoc_set(L"torrent", 0, EXE));
    CHECK(!key_exists(HKEY_CURRENT_USER, MAGNET));
}

static void case_old_registration_taken_over(void) {
    write_old_registration(OLD_A, 1);
    install_other_program();                                                       /* another program owns magnet now */
    CHECK(assoc_set(L"magnet", 1, EXE_B) && assoc_set(L"torrent", 1, EXE_B));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, OTHER_CMD));                  /* left alone, not upgraded */
    CHECK(equals(HKEY_CURRENT_USER, MAGNET, NULL, L"Magnet URI"));
    CHECK(!has_value(HKEY_CURRENT_USER, L"Software\\DeltaDownloader", L"MagnetCommand"));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_MAGNET L"\\shell\\open\\command", NULL, CMD_B));   /* Delta's own ProgID still moves to --open */
    CHECK(assoc_set(L"magnet", 0, EXE_B) && assoc_set(L"torrent", 0, EXE_B));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, OTHER_CMD));
}

static void case_registered_command_is_open(void) {
    CHECK(assoc_set(L"magnet", 1, EXE_SPACES) && assoc_set(L"torrent", 1, EXE_SPACES));
    CHECK(equals(HKEY_CURRENT_USER, MAGNET_CMD, NULL, L"\"" EXE_SPACES L"\" --open \"%1\""));
    CHECK(equals(HKEY_CURRENT_USER, DELTA_TORRENT L"\\shell\\open\\command", NULL, L"\"" EXE_SPACES L"\" --open \"%1\""));
}

static void case_bad_arguments(void) {
    CHECK(!assoc_set(L"nonsense", 1, EXE));
    CHECK(!assoc_set(NULL, 1, EXE));
    CHECK(!assoc_set(L"magnet", 1, L""));
    CHECK(!key_exists(HKEY_CURRENT_USER, L"Software\\Classes") || no_delta_traces());
}

/* ------------------------------------------------------------ sandbox */

typedef struct { const wchar_t *name; void (*run)(void); } TestCase;

int wmain(void) {
    static const TestCase cases[] = {
        { L"1 another program owns both (enable, disable)", case_other_program },
        { L"2 nothing registered: Delta becomes handler, then leaves no trace", case_nothing_registered },
        { L"3 handler only under HKLM is not shadowed", case_machine_wide_handler },
        { L"4 program takes over after Delta: disable leaves it alone", case_taken_over_later },
        { L"5 enable twice and disable twice are harmless", case_idempotent },
        { L"6 spaces in the executable path are quoted", case_spaces_in_path },
        { L"7 Capabilities and Default apps entry live while either kind is on", case_capabilities_lifetime },
        { L"8 an unrelated value under Software\\DeltaDownloader survives", case_foreign_delta_key_survives },
        { L"9 bad arguments are rejected", case_bad_arguments },
        { L"10 moved exe: enable again repoints handler, ProgIDs and record", case_moved_refresh },
        { L"11 moved exe: disable from the new path removes everything", case_moved_disable },
        { L"12 moved exe and another program took magnet: left alone, stale record removed", case_moved_then_taken_over },
        { L"13 MagnetCommand removed on disable, unrelated value survives", case_magnet_record_and_foreign_value },
        { L"14 earlier --add registration is upgraded to --open (same path)", case_upgrade_from_add_command },
        { L"15 earlier --add registration is upgraded and repointed (moved exe)", case_upgrade_from_add_command_moved },
        { L"16 earlier --add registration without a record is upgraded", case_upgrade_without_record },
        { L"17 earlier --add registration, then another program took magnet: left alone", case_old_registration_taken_over },
        { L"18 registered command is --open with the path quoted", case_registered_command_is_open },
    };
    wchar_t base_path[200], user_path[260], machine_path[260];
    HKEY base = NULL, user_override = NULL, machine_override = NULL;
    int redirected_user = 0, redirected_machine = 0, passed = 0, total = (int)(sizeof(cases) / sizeof(cases[0])), aborted = 0;

    swprintf(base_path, 200, SANDBOX_BASE L"\\t%lu_%lu", (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    swprintf(user_path, 260, L"%ls\\hkcu", base_path);
    swprintf(machine_path, 260, L"%ls\\hklm", base_path);

    /* Open the sandbox keys before any redirect is installed. */
    if (RegCreateKeyExW(HKEY_CURRENT_USER, user_path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &user_override, NULL) != ERROR_SUCCESS
        || RegCreateKeyExW(HKEY_CURRENT_USER, machine_path, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &machine_override, NULL) != ERROR_SUCCESS) {
        wprintf(L"ABORT: could not create the sandbox keys\n");
        aborted = 1;
    }
    g_user = user_override;
    g_machine = machine_override;

    if (!aborted) {
        if (RegOverridePredefKey(HKEY_CURRENT_USER, user_override) == ERROR_SUCCESS) redirected_user = 1;
        if (redirected_user && RegOverridePredefKey(HKEY_LOCAL_MACHINE, machine_override) == ERROR_SUCCESS) redirected_machine = 1;
        if (!redirected_user || !redirected_machine) { wprintf(L"ABORT: could not redirect the registry roots; nothing was written\n"); aborted = 1; }
    }

    if (!aborted) {
        assoc_set_notify(0);
        for (int i = 0; i < total; i++) {
            reset();
            g_failures_in_case = 0;
            cases[i].run();
            if (!g_failures_in_case) passed++;
            wprintf(L"%ls  %ls\n", g_failures_in_case ? L"FAIL" : L"PASS", cases[i].name);
        }
        wprintf(L"%d of %d cases passed\n", passed, total);
    }

    /* Always restore the redirects and remove the sandbox, success or not. */
    if (redirected_machine) RegOverridePredefKey(HKEY_LOCAL_MACHINE, NULL);
    if (redirected_user) RegOverridePredefKey(HKEY_CURRENT_USER, NULL);
    if (user_override) RegCloseKey(user_override);
    if (machine_override) RegCloseKey(machine_override);
    RegDeleteTreeW(HKEY_CURRENT_USER, base_path);
    RegDeleteKeyW(HKEY_CURRENT_USER, SANDBOX_BASE);   /* only succeeds when no other sandbox is left */
    if (RegOpenKeyExW(HKEY_CURRENT_USER, base_path, 0, KEY_READ, &base) == ERROR_SUCCESS) {
        RegCloseKey(base);
        wprintf(L"WARNING: sandbox key was not removed\n");
        return 2;
    }
    return !aborted && passed == total ? 0 : 1;
}
