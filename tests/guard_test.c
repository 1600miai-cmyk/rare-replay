/*
 * Tests the guard's parsing (NVIDIA's capture log lines, the Instant Replay shortcut) and its retries.
 * Time, waits, the process list and the keyboard are replaced: nothing is pressed and no real guard is touched.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <tlhelp32.h>
#include <sddl.h>
#include <stdio.h>

static ULONGLONG fakeNow = 1000000;
static int presses;

static ULONGLONG WINAPI FakeTickCount(void) { return fakeNow; }
static DWORD WINAPI FakeWait(HANDLE handle, DWORD ms) { (void)handle; fakeNow += ms; return WAIT_TIMEOUT; }
static HANDLE WINAPI FakeSnapshot(DWORD flags, DWORD pid) { (void)flags; (void)pid; return INVALID_HANDLE_VALUE; }
static UINT WINAPI FakeSendInput(UINT count, LPINPUT inputs, int size) { (void)inputs; (void)size; presses++; return count; }

#define GetTickCount64 FakeTickCount
#define WaitForSingleObject FakeWait
#define CreateToolhelp32Snapshot FakeSnapshot
#define SendInput FakeSendInput
#include "../src/guard/guard.c"

static int failures;

static void Check(int condition, const char *name)
{
    printf("%s  %s\n", condition ? "ok  " : "FAIL", name);
    if (!condition) failures++;
}

static DvrState State(const char *text, size_t *consumed)
{
    return LastDvrState(text, strlen(text), consumed);
}

static int Hotkey(const char *json, BYTE keys[MAX_HOTKEY_KEYS])
{
    return ParseHotkey(json, strlen(json), keys);
}

int main(void)
{
    size_t consumed;

    /* Lines copied from a real NVIDIA auto-disable. */
    const char *autoDisable =
        "[21:21:59:06:154][R][CNTNR:12620:17864] CCaptureSession::IsDVRDisableRequired YES : err(121:0) hr(0X80004005)\n"
        "[21:21:59:06:309][R][CNTNR:12620:17864] CCaptureControl::DisableIR: Auto-Disable IR Session\n"
        "[21:21:59:06:309][R][CNTNR:12620:17864] DVR Active = false\n"
        "[21:21:59:06:311][R][CNTNR:12620:13576] CCaptureSession::StopDVRCapture: IN\n";
    Check(State(autoDisable, &consumed) == DVR_OFF, "auto-disable reads as off");
    Check(consumed == strlen(autoDisable), "every complete line is consumed");

    Check(State("x DVR Active = false\ny DVR Active = true\n", &consumed) == DVR_ON, "the last line wins (restart)");
    Check(State("x DVR Active = true\ny DVR Active = false\n", &consumed) == DVR_OFF, "the last line wins (cut)");
    Check(State("nothing about replay\n", &consumed) == DVR_UNKNOWN, "no DVR line is unknown");

    const char *partial = "a DVR Active = true\nb DVR Active = fal";
    Check(State(partial, &consumed) == DVR_ON, "a half-written line is ignored");
    Check(consumed == strlen("a DVR Active = true\n"), "a half-written line is left for later");
    Check(State("DVR Active = ", &consumed) == DVR_UNKNOWN && consumed == 0, "a marker with no line end is unknown");
    Check(State("", &consumed) == DVR_UNKNOWN && consumed == 0, "an empty read is unknown");

    BYTE keys[MAX_HOTKEY_KEYS];
    Check(Hotkey("{\"DVRToggle\": [\n 18,\n 16,\n 121\n ]}", keys) == 3 && keys[0] == 18 && keys[1] == 16 && keys[2] == 121,
          "the NVIDIA format is read");
    Check(Hotkey("{\"DVRSave\":[18,83],\"DVRToggle\":[17,82]}", keys) == 2 && keys[1] == 'R', "other shortcuts are skipped");
    Check(Hotkey("{\"DVRToggle\": []}", keys) == 0, "an empty shortcut is refused");
    Check(Hotkey("{\"DVRToggle\": [121]}", keys) == 0, "a key with no modifier is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 16]}", keys) == 0, "modifiers alone are refused");
    Check(Hotkey("{\"DVRToggle\": [18, 13]}", keys) == 0, "Enter is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 91]}", keys) == 0, "the Windows key is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 121, 16]}", keys) == 0, "a modifier after the key is refused");
    Check(Hotkey("{\"DVRToggle\": [17, 18, 16, 16, 121]}", keys) == 0, "more than four keys is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 9999]}", keys) == 0, "an out-of-range number is refused");
    Check(Hotkey("{\"DVRToggle\": [18, \"x\"]}", keys) == 0, "text inside the list is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 121", keys) == 0, "an unfinished list is refused");
    Check(Hotkey("{\"Other\": 1}", keys) == 0, "a missing shortcut is refused");
    Check(Hotkey("{\"DVRToggle\": [18, 115]}", keys) == 0, "Alt+F4 is refused");
    Check(Hotkey("{\"DVRToggle\": [17, 87]}", keys) == 0, "Ctrl+W is refused");
    Check(Hotkey("{\"DVRToggle\": [17, 81]}", keys) == 0, "Ctrl+Q is refused");
    Check(Hotkey("{\"DVRToggle\": [17, 16, 81]}", keys) == 3, "Ctrl+Shift+Q is allowed");
    Check(Hotkey("{\"DVRToggle\": [1 8, 121]}", keys) == 0, "digits split by a space are refused");
    Check(Hotkey("{\"DVRToggle\": [18, 121,]}", keys) == 0, "a trailing comma is refused");

    /* The NVIDIA app is closed: the process list is empty and no NVIDIA file is configured. */
    g_state = DVR_OFF;
    Restore();
    Check(presses == 0 && g_retryNotBefore == 0, "with the NVIDIA app closed nothing is pressed or scheduled");
    g_retryNotBefore = fakeNow - 1;
    Restore();
    Check(presses == 0 && g_retryNotBefore == fakeNow + BACKOFF_MS, "with the NVIDIA app closed a due retry waits again");

    printf(failures ? "%d test(s) failed\n" : "all tests passed\n", failures);
    return failures ? 1 : 0;
}
