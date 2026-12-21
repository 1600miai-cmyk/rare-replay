/* Tests the guard's parsing: NVIDIA's capture log lines and the Instant Replay shortcut. */
#define GUARD_TEST
#include "../src/guard/guard.c"
#include <stdio.h>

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

    printf(failures ? "%d test(s) failed\n" : "all tests passed\n", failures);
    return failures ? 1 : 0;
}
