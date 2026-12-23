/*
 * RareReplayGuard: turns NVIDIA Instant Replay back on when NVIDIA cuts it.
 *
 * It does nothing until NVIDIA writes a new "DVR Active = false" line to its capture log
 * (%ProgramData%\NVIDIA Corporation\ShadowPlay\CaptureCore.log). That line is written whether the cut
 * comes from the user, from an app, or from NVIDIA itself ("Auto-Disable IR Session"). The guard then
 * waits a few seconds, because NVIDIA also logs it while restarting capture, and presses the user's
 * Instant Replay shortcut, read from the overlay's ShareSettings.json.
 *
 * No window, no polling: the thread sleeps in WaitForMultipleObjects on a directory change and on a
 * quit event that the window and the installer use to stop it. One extra check runs once after logon.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <sddl.h>
#include <string.h>

#define SETTLE_MS            3000u           /* NVIDIA writes in bursts: read once per burst */
#define CONFIRM_MS           5000u           /* a restart logs false then true within this time */
#define VERIFY_MS            5000u
#define MAX_ATTEMPTS         3
#define BACKOFF_MS           (2u * 60u * 1000u)
#define PRESS_LIMIT          12              /* shortcut presses allowed per hour */
#define PRESS_WINDOW_MS      (60u * 60u * 1000u)
#define LOGON_CHECK_MS       (90u * 1000u)   /* NVIDIA starts Instant Replay by itself after logon */
#define NO_NVIDIA_RETRY_MS   (10u * 60u * 1000u)
#define MAX_SCAN_BYTES       (8ull * 1024u * 1024u)
#define MAX_SETTINGS_BYTES   (64u * 1024u)
#define MAX_OWN_LOG_BYTES    (200u * 1024u)
#define MAX_HOTKEY_KEYS      4

#define GUARD_MUTEX  L"Local\\RareReplayGuard"
#define QUIT_EVENT   L"Local\\RareReplayGuard.Quit"

typedef enum { DVR_UNKNOWN = -1, DVR_OFF = 0, DVR_ON = 1 } DvrState;

/* ---------- Pure parsing, shared with tests/guard_test.c ---------- */

/* State of the last complete "DVR Active = true|false" line in buf. *consumed: bytes up to the last '\n'. */
static DvrState LastDvrState(const char *buf, size_t len, size_t *consumed)
{
    static const char marker[] = "DVR Active = ";
    const size_t m = sizeof(marker) - 1;
    size_t end = len;
    while (end > 0 && buf[end - 1] != '\n') end--;
    *consumed = end;
    if (end <= m) return DVR_UNKNOWN;
    for (size_t i = end - m; i-- > 0;) {
        if (memcmp(buf + i, marker, m) != 0) continue;
        if (buf[i + m] == 't') return DVR_ON;
        if (buf[i + m] == 'f') return DVR_OFF;
    }
    return DVR_UNKNOWN;
}

static int IsModifierKey(int vk) { return vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU; }

static int IsAllowedKey(int vk)
{
    return IsModifierKey(vk) || (vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z') || (vk >= VK_F1 && vk <= VK_F24);
}

/*
 * Reads "DVRToggle": [18, 16, 121] from ShareSettings.json. Accepts only a real shortcut: 2 to 4 keys,
 * modifiers first, then exactly one letter, digit or F-key. Anything else returns 0 so a tampered file
 * cannot make the guard type arbitrary keys.
 */
static int ParseHotkey(const char *json, size_t len, BYTE keys[MAX_HOTKEY_KEYS])
{
    static const char name[] = "\"DVRToggle\"";
    const size_t n = sizeof(name) - 1;
    size_t i = 0;
    for (; i + n <= len; i++) if (memcmp(json + i, name, n) == 0) break;
    if (i + n > len) return 0;
    for (i += n; i < len && json[i] != '['; i++)
        if (json[i] != ':' && json[i] != ' ' && json[i] != '\t' && json[i] != '\r' && json[i] != '\n') return 0;
    if (i >= len) return 0;

    int count = 0, value = -1, ended = 0;
    for (i++; i < len; i++) {
        char c = json[i];
        if (c >= '0' && c <= '9') {
            if (ended) return 0;                                  /* "1 2" is not 12 */
            value = (value < 0 ? 0 : value) * 10 + (c - '0');
            if (value > 255) return 0;
        } else if (c == ',' || c == ']') {
            if (value < 0 || count == MAX_HOTKEY_KEYS || !IsAllowedKey(value)) return 0;
            keys[count++] = (BYTE)value;
            value = -1;
            ended = 0;
            if (c == ']') break;
        } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            ended = value >= 0;
        } else {
            return 0;
        }
    }
    if (i >= len || count < 2) return 0;
    for (int k = 0; k < count - 1; k++) if (!IsModifierKey(keys[k])) return 0;
    int key = keys[count - 1];
    if (IsModifierKey(key)) return 0;
    /* One modifier with F4, W or Q closes windows or apps: never press those. */
    if (count == 2 && (key == VK_F4 || key == 'W' || key == 'Q')) return 0;
    return count;
}

/* ---------- State ---------- */

static WCHAR g_logDir[MAX_PATH], g_logPath[MAX_PATH], g_oldLogPath[MAX_PATH];
static WCHAR g_settingsPath[MAX_PATH], g_ownLogPath[MAX_PATH];
static char g_buffer[64 * 1024];
static ULONGLONG g_offset, g_fileId;
static DvrState g_state = DVR_UNKNOWN;
static HANDLE g_quit;
static ULONGLONG g_presses[PRESS_LIMIT];
static int g_pressNext;
static ULONGLONG g_retryNotBefore;

static int Stopped(DWORD waitMs) { return WaitForSingleObject(g_quit, waitMs) == WAIT_OBJECT_0; }

/* ---------- Own log, read by the window ---------- */

static void Log(const char *message)
{
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (GetFileAttributesExW(g_ownLogPath, GetFileExInfoStandard, &info) && info.nFileSizeLow > MAX_OWN_LOG_BYTES)
        DeleteFileW(g_ownLogPath);
    HANDLE file = CreateFileW(g_ownLogPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[160];
    int length = wsprintfA(line, "%04u-%02u-%02u %02u:%02u:%02u  %.100s\r\n",
                           t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, message);
    DWORD written;
    WriteFile(file, line, (DWORD)length, &written, NULL);
    CloseHandle(file);
}

/* ---------- NVIDIA files ---------- */

static int KnownFolder(REFKNOWNFOLDERID id, const WCHAR *tail, WCHAR *out)
{
    PWSTR base = NULL;
    int ok = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, NULL, &base)) &&
             lstrlenW(base) + lstrlenW(tail) < MAX_PATH;
    if (ok) { lstrcpyW(out, base); lstrcatW(out, tail); }
    CoTaskMemFree(base);
    return ok;
}

static int ResolvePaths(void)
{
    WCHAR exe[MAX_PATH];
    DWORD length = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return 0;
    WCHAR *slash = exe + length;
    while (slash > exe && *slash != L'\\') slash--;
    if (slash - exe + 22 >= MAX_PATH) return 0;
    lstrcpyW(slash + 1, L"RareReplayGuard.log");
    lstrcpyW(g_ownLogPath, exe);

    return KnownFolder(&FOLDERID_ProgramData, L"\\NVIDIA Corporation\\ShadowPlay", g_logDir) &&
           KnownFolder(&FOLDERID_ProgramData, L"\\NVIDIA Corporation\\ShadowPlay\\CaptureCore.log", g_logPath) &&
           KnownFolder(&FOLDERID_ProgramData, L"\\NVIDIA Corporation\\ShadowPlay\\CaptureCore.old", g_oldLogPath) &&
           KnownFolder(&FOLDERID_LocalAppData, L"\\NVIDIA Corporation\\NVIDIA Overlay\\ShareSettings.json", g_settingsPath);
}

static HANDLE OpenShared(const WCHAR *path)
{
    return CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                       OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
}

/* The file's identity on its volume: it survives NVIDIA renaming CaptureCore.log to CaptureCore.old. */
static ULONGLONG FileId(HANDLE file)
{
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(file, &info)) return 0;
    return ((ULONGLONG)info.nFileIndexHigh << 32) | info.nFileIndexLow;
}

/* Reads what NVIDIA appended since *offset and returns the last DVR state in it, or DVR_UNKNOWN. */
static DvrState ScanOpen(HANDLE file, ULONGLONG *offset)
{
    DvrState last = DVR_UNKNOWN;
    LARGE_INTEGER size;
    if (GetFileSizeEx(file, &size)) {
        ULONGLONG length = (ULONGLONG)size.QuadPart;
        if (length < *offset) *offset = 0;                       /* truncated in place */
        if (length - *offset > MAX_SCAN_BYTES) *offset = length - MAX_SCAN_BYTES;
        for (;;) {
            LARGE_INTEGER at;
            at.QuadPart = (LONGLONG)*offset;
            DWORD got = 0;
            if (!SetFilePointerEx(file, at, NULL, FILE_BEGIN) ||
                !ReadFile(file, g_buffer, sizeof(g_buffer), &got, NULL) || got == 0) break;
            size_t consumed;
            DvrState state = LastDvrState(g_buffer, got, &consumed);
            if (state != DVR_UNKNOWN) last = state;
            if (consumed == 0) {
                if (got < sizeof(g_buffer)) break;               /* half-written line: next time */
                consumed = got;                                  /* a line longer than the buffer */
            }
            *offset += consumed;
            if (got < sizeof(g_buffer)) break;
        }
    }
    return last;
}

static DvrState ScanPath(const WCHAR *path, ULONGLONG *offset)
{
    HANDLE file = OpenShared(path);
    if (file == INVALID_HANDLE_VALUE) return DVR_UNKNOWN;
    DvrState state = ScanOpen(file, offset);
    CloseHandle(file);
    return state;
}

/*
 * Last DVR state in the lines NVIDIA added since the previous call, or DVR_UNKNOWN.
 * NVIDIA rotates its log every few minutes. Its last lines then sit in CaptureCore.old: they are read
 * there first, from where the previous call stopped, so no line (and no confirmation) is lost.
 */
static DvrState ReadNewLines(void)
{
    HANDLE file = OpenShared(g_logPath);
    if (file == INVALID_HANDLE_VALUE) return DVR_UNKNOWN;
    DvrState result = DVR_UNKNOWN;
    ULONGLONG id = FileId(file);
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size)) size.QuadPart = 0;
    /* Rotated, by rename (new file) or by copy then truncate (shorter file): finish the old part first. */
    if (g_fileId != 0 && (id != g_fileId || (ULONGLONG)size.QuadPart < g_offset)) {
        HANDLE old = OpenShared(g_oldLogPath);
        if (old != INVALID_HANDLE_VALUE) {
            result = ScanOpen(old, &g_offset);
            CloseHandle(old);
        }
        g_offset = 0;
    }
    g_fileId = id;
    DvrState latest = ScanOpen(file, &g_offset);
    CloseHandle(file);
    if (latest != DVR_UNKNOWN) result = latest;
    if (result != DVR_UNKNOWN) g_state = result;
    return result;
}

/*
 * NVIDIA's latest state from the whole log, then from CaptureCore.old if the log has none yet.
 * Read before every press, whatever the offsets say: pressing while Replay is on would turn it off.
 */
static DvrState CurrentState(void)
{
    ULONGLONG start = 0;
    DvrState state = ScanPath(g_logPath, &start);
    if (state == DVR_UNKNOWN) {
        start = 0;
        state = ScanPath(g_oldLogPath, &start);
    }
    return state;
}

static int IsOverlayRunning(void)
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    int found = 0;
    for (BOOL more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry))
        found = lstrcmpiW(entry.szExeFile, L"NVIDIA Overlay.exe") == 0;
    CloseHandle(snapshot);
    return found;
}

static int ReadHotkey(BYTE keys[MAX_HOTKEY_KEYS])
{
    static const BYTE fallback[] = { VK_MENU, VK_SHIFT, VK_F10 };
    int count = 0;
    HANDLE file = CreateFileW(g_settingsPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD got = 0;
        if (ReadFile(file, g_buffer, MAX_SETTINGS_BYTES, &got, NULL)) count = ParseHotkey(g_buffer, got, keys);
        CloseHandle(file);
    }
    if (count == 0) {
        memcpy(keys, fallback, sizeof(fallback));
        count = (int)sizeof(fallback);
    }
    return count;
}

/* ---------- Acting ---------- */

static int MayPress(void)
{
    ULONGLONG oldest = g_presses[g_pressNext];
    return oldest == 0 || GetTickCount64() - oldest > PRESS_WINDOW_MS;
}

static int PressHotkey(const BYTE *keys, int count)
{
    INPUT inputs[2 * MAX_HOTKEY_KEYS];
    ZeroMemory(inputs, sizeof(inputs));
    for (int i = 0; i < count; i++) {
        inputs[i].type = INPUT_KEYBOARD;
        inputs[i].ki.wVk = keys[i];
        inputs[2 * count - 1 - i].type = INPUT_KEYBOARD;
        inputs[2 * count - 1 - i].ki.wVk = keys[i];
        inputs[2 * count - 1 - i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    if (SendInput((UINT)(2 * count), inputs, sizeof(INPUT)) != (UINT)(2 * count)) return 0;
    g_presses[g_pressNext] = GetTickCount64();
    g_pressNext = (g_pressNext + 1) % PRESS_LIMIT;
    return 1;
}

static void Restore(void)
{
    if (GetTickCount64() < g_retryNotBefore) return;
    if (Stopped(CONFIRM_MS)) return;
    if (ReadNewLines() == DVR_ON) return;                      /* NVIDIA restarted capture by itself */

    for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
        if (!IsOverlayRunning()) {
            if (g_retryNotBefore) g_retryNotBefore = GetTickCount64() + BACKOFF_MS;   /* or Run would retry at once, forever */
            return;
        }
        ReadNewLines();
        if (CurrentState() == DVR_ON) {
            g_state = DVR_ON;
            g_retryNotBefore = 0;
            if (attempt > 1) Log("Instant Replay re-enabled");
            return;
        }
        if (!MayPress()) { Log("too many re-enables this hour; waiting"); break; }
        BYTE keys[MAX_HOTKEY_KEYS];
        int count = ReadHotkey(keys);
        Log(attempt == 1 ? "Instant Replay is off, re-enabling (attempt 1)" :
            attempt == 2 ? "Instant Replay is off, re-enabling (attempt 2)" :
                           "Instant Replay is off, re-enabling (attempt 3)");
        if (!PressHotkey(keys, count)) Log("Windows refused the shortcut (an elevated window has focus)");
        if (Stopped(VERIFY_MS)) return;
        if (ReadNewLines() == DVR_ON) { Log("Instant Replay re-enabled"); g_retryNotBefore = 0; return; }
    }
    g_retryNotBefore = GetTickCount64() + BACKOFF_MS;
    Log("could not re-enable Instant Replay; retrying in 2 min");
}

/* ---------- Waiting ---------- */

static void Harden(void)
{
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetDllDirectoryW(L"");
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions = { 0 };
    extensions.DisableExtensionPoints = 1;
    SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &extensions, sizeof(extensions));
    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images = { 0 };
    images.NoRemoteImages = 1;
    images.NoLowMandatoryLabelImages = 1;
    images.PreferSystem32Images = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof(images));
    PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY handles = { 0 };
    handles.RaiseExceptionOnInvalidHandleReference = 1;
    handles.HandleExceptionsPermanentlyEnabled = 1;
    SetProcessMitigationPolicy(ProcessStrictHandleCheckPolicy, &handles, sizeof(handles));
    /* Lowest CPU, I/O and memory priority: the guard never competes with a game. */
    SetPriorityClass(GetCurrentProcess(), PROCESS_MODE_BACKGROUND_BEGIN);
}

static HANDLE WatchLogFolder(OVERLAPPED *overlapped, BYTE *changes, DWORD size)
{
    HANDLE folder = CreateFileW(g_logDir, FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (folder == INVALID_HANDLE_VALUE) return NULL;
    if (!ReadDirectoryChangesW(folder, changes, size, FALSE, FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME,
                               NULL, overlapped, NULL)) {
        CloseHandle(folder);
        return NULL;
    }
    return folder;
}

static void Run(void)
{
    ULONGLONG ignored = 0;
    g_state = ScanPath(g_oldLogPath, &ignored);                /* just after a rotation the state is only there */
    ReadNewLines();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
    Log("started");

    static DWORD changes[256];                                 /* DWORD-aligned, as ReadDirectoryChangesW needs */
    OVERLAPPED overlapped = { 0 };
    overlapped.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!overlapped.hEvent) return;
    ULONGLONG logonCheckAt = GetTickCount64() + LOGON_CHECK_MS;
    HANDLE folder = NULL;

    for (;;) {
        if (!folder) folder = WatchLogFolder(&overlapped, (BYTE *)changes, sizeof(changes));
        /* Timed wake-ups: the logon check, and a retry after NVIDIA refused 3 restarts in a row. */
        ULONGLONG due = logonCheckAt;
        int retryPending = g_retryNotBefore != 0 && g_state == DVR_OFF;
        if (retryPending && (!due || g_retryNotBefore < due)) due = g_retryNotBefore;
        ULONGLONG now = GetTickCount64();
        DWORD timeout = due ? (now >= due ? 0 : (DWORD)(due - now)) : (folder ? INFINITE : NO_NVIDIA_RETRY_MS);
        HANDLE waits[2] = { g_quit, overlapped.hEvent };
        DWORD woke = WaitForMultipleObjects(folder ? 2 : 1, waits, FALSE, timeout);
        if (woke == WAIT_OBJECT_0) break;

        if (woke == WAIT_TIMEOUT) {
            now = GetTickCount64();
            if (logonCheckAt && now >= logonCheckAt) logonCheckAt = 0;
            else if (!retryPending || now < g_retryNotBefore) continue;
            ReadNewLines();
            if (g_state == DVR_OFF) Restore();
            continue;
        }

        DWORD bytes;
        if (!GetOverlappedResult(folder, &overlapped, &bytes, FALSE)) {
            CloseHandle(folder);                               /* folder removed: open it again later */
            folder = NULL;
            ResetEvent(overlapped.hEvent);
            continue;
        }
        if (Stopped(SETTLE_MS)) break;
        ResetEvent(overlapped.hEvent);
        if (!ReadDirectoryChangesW(folder, changes, sizeof(changes), FALSE,
                                   FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_FILE_NAME, NULL, &overlapped, NULL)) {
            CloseHandle(folder);
            folder = NULL;
        }
        if (ReadNewLines() == DVR_OFF) Restore();              /* only a new cut line triggers anything */
    }
    if (folder) { CancelIo(folder); CloseHandle(folder); }
    CloseHandle(overlapped.hEvent);
}

/* Only this user and SYSTEM may open the guard's mutex and quit event. Caller frees with LocalFree. */
static PSECURITY_DESCRIPTOR OwnerOnly(void)
{
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return NULL;
    BYTE buffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    PSECURITY_DESCRIPTOR descriptor = NULL;
    LPWSTR sid = NULL;
    if (GetTokenInformation(token, TokenUser, buffer, sizeof(buffer), &size) &&
        ConvertSidToStringSidW(((TOKEN_USER *)buffer)->User.Sid, &sid)) {
        WCHAR sddl[256];
        if (lstrlenW(sid) < 180) {
            wsprintfW(sddl, L"D:P(A;;GA;;;%s)(A;;GA;;;SY)", sid);
            ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, NULL);
        }
        LocalFree(sid);
    }
    CloseHandle(token);
    return descriptor;
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR commandLine, int show)
{
    (void)instance; (void)previous; (void)commandLine; (void)show;
    Harden();
    if (!ResolvePaths()) return 1;
    SECURITY_ATTRIBUTES security = { sizeof(security), OwnerOnly(), FALSE };
    if (!security.lpSecurityDescriptor) return 1;
    HANDLE mutex = CreateMutexW(&security, TRUE, GUARD_MUTEX);
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    /* The event must be new: one made by another program could stop the guard at will. */
    g_quit = CreateEventW(&security, TRUE, FALSE, QUIT_EVENT);
    DWORD error = GetLastError();
    LocalFree(security.lpSecurityDescriptor);
    if (!g_quit || error == ERROR_ALREADY_EXISTS) {
        Log("another program holds the guard's stop signal; not starting");
        return 1;
    }
    Run();
    Log("stopped");
    CloseHandle(g_quit);
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return 0;
}
