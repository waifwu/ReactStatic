/* ADVAPI32, OLE32, WINMM, DSOUND and DINPUT8/DINPUT HLE (DDRAW: hle_ddraw.c).
 * COM interfaces are listed slot by slot; a slot without an implementation is a
 * logged stub that returns 0 and is reported at the end of the run. */
#include "hle.h"
#include "layout.h"
#include "hle_gfx.h"
#include "hle_thread.h"
#include "hle_input.h"

#include "hle_dshow.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static uint32_t ok0(HleCtx *c) { (void)c; return 0; }

/* ------------------------------------------------------------------ ADVAPI32 */
#define HKEY_APP_PATHS 0x00000100u
static uint32_t a_RegOpenKeyExA(HleCtx *c)
{
    const char *sub = gstr(ARG(1));
    if (strcasestr(sub, "App Paths\\MeltyBlood")) { wr32(ARG(4), HKEY_APP_PATHS); return 0; }
    return 2; /* ERROR_FILE_NOT_FOUND */
}

static uint32_t a_RegQueryValueExA(HleCtx *c)
{
    if (ARG(0) != HKEY_APP_PATHS) return 2;
    const char *name = gstr(ARG(1));
    const char *base = getenv("MBR_BASE_GAME_GUEST_DIR");
    const char *v = strcasecmp(name, "Path") == 0 ? (base ? base : "C:\\Games\\MeltyBlood") : NULL;
    if (!v) return 2;
    uint32_t need = (uint32_t)strlen(v) + 1;
    if (ARG(3)) wr32(ARG(3), 1); /* REG_SZ */
    if (ARG(5)) {
        uint32_t have = rd32(ARG(5));
        wr32(ARG(5), need);
        if (ARG(4) && have < need) return 234; /* ERROR_MORE_DATA */
    }
    if (ARG(4)) gput_str(ARG(4), v, need);
    return 0;
}

static uint32_t a_RegCloseKey(HleCtx *c) { (void)c; return 0; }

/* ------------------------------------------------------------------ WINMM */
static uint32_t w_timeGetTime(HleCtx *c)
{
    (void)c;
    return 5000000u + (uint32_t)(hle_clock() * 1000.0); /* guest clock (hle_thread.c) */
}

/* ------------------------------------------------------------------ generic COM object */
#define QI_ADDREF_RELEASE(I) { "COM", I "::QueryInterface", 12, "xgx", com_QueryInterface }, \
    { "COM", I "::AddRef", 4, "", com_AddRef }, { "COM", I "::Release", 4, "", com_Release }
#define M(I, name, bytes) { "COM", I "::" name, bytes, "", NULL }
#define MI(I, name, bytes, fn) { "COM", I "::" name, bytes, "", fn }

static const HleDef unknown_methods[] = {
    QI_ADDREF_RELEASE("IUnknown"),
    M("IUnknown", "slot3", 4), M("IUnknown", "slot4", 4), M("IUnknown", "slot5", 4), M("IUnknown", "slot6", 4),
    M("IUnknown", "slot7", 4), M("IUnknown", "slot8", 4), M("IUnknown", "slot9", 4), M("IUnknown", "slot10", 4),
    M("IUnknown", "slot11", 4), M("IUnknown", "slot12", 4), M("IUnknown", "slot13", 4), M("IUnknown", "slot14", 4),
    M("IUnknown", "slot15", 4), M("IUnknown", "slot16", 4), M("IUnknown", "slot17", 4), M("IUnknown", "slot18", 4),
    M("IUnknown", "slot19", 4), M("IUnknown", "slot20", 4), M("IUnknown", "slot21", 4), M("IUnknown", "slot22", 4),
};
static ComClass cls_unknown = { "IUnknown (stub)", unknown_methods, sizeof unknown_methods / sizeof unknown_methods[0], NULL, 0 };

/* ------------------------------------------------------------------ OLE32 */
static uint32_t o_CoCreateInstance(HleCtx *c)
{
    char g1[40], g2[40];
    guid_str(ARG(0), g1);
    guid_str(ARG(3), g2);
    if (guid_eq(ARG(0), "{e436ebb3-524f-11ce-9f53-0020af0ba770}")) return hle_dshow_create(ARG(3), ARG(4)); /* hle_dshow.c */
    hle_log("  CoCreateInstance %s %s -> generic stub object\n", g1, g2);
    wr32(ARG(4), com_new(&cls_unknown, 0));
    return 0;
}

/* ------------------------------------------------------------------ DINPUT8 */
static uint32_t di_CreateDevice(HleCtx *c);
/* extra bytes of a device object: +0 kind (1 keyboard, 2 mouse, 3 joystick (hle_input.c), 0 other), +4 joystick */
static uint32_t did_GetDeviceState(HleCtx *c)
{
    uint32_t n = ARG(1), out = ARG(2);
    if (rd32(com_extra(ARG(0))) == 3) { hle_input_joy_state((int)rd32(com_extra(ARG(0)) + 4), out, n); return 0; }
    memset(G2H(out), 0, n);
    if (rd32(com_extra(ARG(0))) == 1 && n == 256) {
        const uint8_t *k = hle_input_keys();
        for (int i = 0; i < 256; i++)
            if (k[i]) wr8(out + (uint32_t)i, 0x80);
    }
    return 0;
}
static uint32_t did_SetProperty(HleCtx *c)
{
    if (rd32(com_extra(ARG(0))) == 3) hle_input_joy_property((int)rd32(com_extra(ARG(0)) + 4), ARG(1), ARG(2));
    return 0;
}
static uint32_t did_GetDeviceData(HleCtx *c) { if (ARG(3)) wr32(ARG(3), 0); return 0; }

#define DI8 "IDirectInput8A"
static const HleDef di8_methods[] = {
    QI_ADDREF_RELEASE(DI8),
    MI(DI8, "CreateDevice", 16, di_CreateDevice), MI(DI8, "EnumDevices", 20, hle_input_EnumDevices), M(DI8, "GetDeviceStatus", 8),
    M(DI8, "RunControlPanel", 12), M(DI8, "Initialize", 12), M(DI8, "FindDevice", 16),
    M(DI8, "EnumDevicesBySemantics", 24), M(DI8, "ConfigureDevices", 20),
};
static ComClass cls_di8 = { DI8, di8_methods, sizeof di8_methods / sizeof di8_methods[0], NULL, 0 };

#define DID "IDirectInputDevice8A"
static const HleDef did8_methods[] = {
    QI_ADDREF_RELEASE(DID),
    M(DID, "GetCapabilities", 8), M(DID, "EnumObjects", 16), M(DID, "GetProperty", 12), MI(DID, "SetProperty", 12, did_SetProperty),
    MI(DID, "Acquire", 4, ok0), MI(DID, "Unacquire", 4, ok0), MI(DID, "GetDeviceState", 12, did_GetDeviceState),
    MI(DID, "GetDeviceData", 20, did_GetDeviceData), MI(DID, "SetDataFormat", 8, ok0),
    M(DID, "SetEventNotification", 8), MI(DID, "SetCooperativeLevel", 12, ok0), M(DID, "GetObjectInfo", 16),
    M(DID, "GetDeviceInfo", 8), M(DID, "RunControlPanel", 12), M(DID, "Initialize", 16), M(DID, "CreateEffect", 20),
    M(DID, "EnumEffects", 16), M(DID, "GetEffectInfo", 12), M(DID, "GetForceFeedbackState", 8),
    M(DID, "SendForceFeedbackCommand", 8), M(DID, "EnumCreatedEffectObjects", 16), M(DID, "Escape", 8),
    MI(DID, "Poll", 4, ok0), M(DID, "SendDeviceData", 20), M(DID, "EnumEffectsInFile", 20),
    M(DID, "WriteEffectToFile", 20), M(DID, "BuildActionMap", 16), M(DID, "SetActionMap", 16), M(DID, "GetImageInfo", 8),
};
static ComClass cls_did8 = { DID, did8_methods, sizeof did8_methods / sizeof did8_methods[0], NULL, 0 };

static uint32_t di_CreateDevice(HleCtx *c)
{
    char g[40];
    guid_str(ARG(1), g);
    uint32_t dev = com_new(&cls_did8, 16);
    uint32_t kind = strcasecmp(g, "{6f1d2b61-d5a0-11cf-bfc7-444553540000}") == 0 ? 1
                  : strcasecmp(g, "{6f1d2b60-d5a0-11cf-bfc7-444553540000}") == 0 ? 2 : 0;
    int joy = hle_input_joy_of_guid(ARG(1));
    if (joy >= 0) { kind = 3; wr32(com_extra(dev) + 4, (uint32_t)joy); }
    wr32(com_extra(dev), kind);
    hle_log("  device %s -> %08x%s\n", g, dev, kind == 1 ? " (keyboard)" : kind == 2 ? " (mouse)" : kind == 3 ? " (joystick)" : "");
    wr32(ARG(2), dev);
    return 0;
}

static uint32_t i_DirectInput8Create(HleCtx *c)
{
    wr32(ARG(3), com_new(&cls_di8, 0));
    return 0;
}

/* ------------------------------------------------------------------ DSOUND: hle_dsound.c */
uint32_t snd_DirectSoundCreate8(HleCtx *c);

/* ------------------------------------------------------------------ table */
const HleDef hle_misc[] = {
    { "ADVAPI32.DLL", "RegOpenKeyExA", -1, "xsxxx", a_RegOpenKeyExA },
    { "ADVAPI32.DLL", "RegQueryValueExA", -1, "xsxxxx", a_RegQueryValueExA },
    { "ADVAPI32.DLL", "RegCloseKey", -1, "", a_RegCloseKey },
    { "WINMM.DLL", "timeGetTime", -1, "", w_timeGetTime },
    { "OLE32.DLL", "CoInitialize", -1, "", ok0 },
    { "OLE32.DLL", "CoUninitialize", -1, "", ok0 },
    { "OLE32.DLL", "CoCreateInstance", -1, "gxxgx", o_CoCreateInstance },
    { "DINPUT8.DLL", "DirectInput8Create", -1, "xxgxx", i_DirectInput8Create },
    { "DSOUND.DLL", "DirectSoundCreate8", -1, "gxx", snd_DirectSoundCreate8 },
    { "DINPUT.DLL", "DirectInputCreateA", 16, "xxxx", NULL },
};
const size_t hle_misc_count = sizeof hle_misc / sizeof hle_misc[0];
