// Camera observer and foreground F9 shortcut for Ethanol's isolated mission sessions.
// Uses ViceHook's documented script API (see licenses/VICEHOOK_NOTICE.md).
#include "sdk/natives.h"
static void watch() {
    int last=-1, prior=-1;
    unsigned count=0;
    for (;;) {
        // A fade or loading screen breaks the sequence. It is never a scene.
        int next=0;
        if (!DLC::GET_IS_LOADING_SCREEN_ACTIVE() && CAM::IS_SCREEN_FADED_IN() && !CAM::IS_INTERPOLATING_FROM_SCRIPT_CAMS())
            next=CAM::IS_GAMEPLAY_CAM_RENDERING() ? 1 : 2;
        if (next != prior) { count=0; prior=next; }
        if (count < 40) ++count;
        if (next!=last && count >= (next==0?2u:next==1?20u:12u)) {
            logLine(next==0?"Ethanol camera transition":next==1?"Ethanol camera gameplay":"Ethanol camera scripted");
            last=next;
        }
        WAIT(100);
    }
}
static void replayPicker(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL held, BOOL released) {
    if (key==VK_F9 && !held && !released) logLine("Ethanol picker requested");
}
BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason==DLL_PROCESS_ATTACH) {
        scriptRegister(module,watch);
        keyboardHandlerRegister(replayPicker);
    } else if (reason==DLL_PROCESS_DETACH) {
        keyboardHandlerUnregister(replayPicker);
        scriptUnregister(module);
    }
    return TRUE;
}
