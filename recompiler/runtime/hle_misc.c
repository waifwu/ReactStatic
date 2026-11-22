/* ADVAPI32, OLE32, WINMM, DSOUND, DINPUT8/DINPUT and DDRAW HLE.
 * COM interfaces are listed slot by slot; a slot without an implementation is a
 * logged stub that returns 0 and is reported at the end of the run. */
#include "hle.h"
#include "layout.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

static int iid_is(const uint8_t iid[16], const char *text)
{
    /* text: {xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx} */
    uint8_t g[16];
    unsigned d1, d2, d3, b[8];
    if (sscanf(text, "{%8x-%4x-%4x-%2x%2x-%2x%2x%2x%2x%2x%2x}", &d1, &d2, &d3, &b[0], &b[1], &b[2], &b[3], &b[4], &b[5],
               &b[6], &b[7]) != 11)
        return 0;
    g[0] = (uint8_t)d1; g[1] = (uint8_t)(d1 >> 8); g[2] = (uint8_t)(d1 >> 16); g[3] = (uint8_t)(d1 >> 24);
    g[4] = (uint8_t)d2; g[5] = (uint8_t)(d2 >> 8); g[6] = (uint8_t)d3; g[7] = (uint8_t)(d3 >> 8);
    for (int i = 0; i < 8; i++) g[8 + i] = (uint8_t)b[i];
    return memcmp(g, iid, 16) == 0;
}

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
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u);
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
    hle_log("  CoCreateInstance %s %s -> generic stub object\n", g1, g2);
    wr32(ARG(4), com_new(&cls_unknown, 0));
    return 0;
}

/* ------------------------------------------------------------------ DINPUT8 */
static uint32_t di_CreateDevice(HleCtx *c);
static uint32_t did_GetDeviceState(HleCtx *c) { memset(G2H(ARG(2)), 0, ARG(1)); return 0; }
static uint32_t did_GetDeviceData(HleCtx *c) { if (ARG(3)) wr32(ARG(3), 0); return 0; }

#define DI8 "IDirectInput8A"
static const HleDef di8_methods[] = {
    QI_ADDREF_RELEASE(DI8),
    MI(DI8, "CreateDevice", 16, di_CreateDevice), MI(DI8, "EnumDevices", 20, ok0), M(DI8, "GetDeviceStatus", 8),
    M(DI8, "RunControlPanel", 12), M(DI8, "Initialize", 12), M(DI8, "FindDevice", 16),
    M(DI8, "EnumDevicesBySemantics", 24), M(DI8, "ConfigureDevices", 20),
};
static ComClass cls_di8 = { DI8, di8_methods, sizeof di8_methods / sizeof di8_methods[0], NULL, 0 };

#define DID "IDirectInputDevice8A"
static const HleDef did8_methods[] = {
    QI_ADDREF_RELEASE(DID),
    M(DID, "GetCapabilities", 8), M(DID, "EnumObjects", 16), M(DID, "GetProperty", 12), MI(DID, "SetProperty", 12, ok0),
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
    hle_log("  device %s -> %08x\n", g, dev);
    wr32(ARG(2), dev);
    return 0;
}

static uint32_t i_DirectInput8Create(HleCtx *c)
{
    wr32(ARG(3), com_new(&cls_di8, 0));
    return 0;
}

/* ------------------------------------------------------------------ DSOUND */
static uint32_t s_DirectSoundCreate8(HleCtx *c)
{
    if (ARG(1)) wr32(ARG(1), 0);
    if (!hle_config()->sound) {
        hle_log("  no sound device (MBR_SOUND unset): E_INVALIDARG, as the Wine reference with audio disabled\n");
        return 0x80070057u;
    }
    hle_log("  MBR_SOUND=1 but DirectSound is not emulated yet\n");
    return 0x88780078u; /* DSERR_NODRIVER */
}

/* ------------------------------------------------------------------ DDRAW (version probe only) */
#define IDD_COMMON(I) \
    QI_ADDREF_RELEASE(I), M(I, "Compact", 4), M(I, "CreateClipper", 16), M(I, "CreatePalette", 20), \
    MI(I, "CreateSurface", 16, dd_CreateSurface), M(I, "DuplicateSurface", 12), M(I, "EnumDisplayModes", 20), \
    M(I, "EnumSurfaces", 20), M(I, "FlipToGDISurface", 4), M(I, "GetCaps", 12), M(I, "GetDisplayMode", 8), \
    M(I, "GetFourCCCodes", 12), M(I, "GetGDISurface", 8), M(I, "GetMonitorFrequency", 8), M(I, "GetScanLine", 8), \
    M(I, "GetVerticalBlankStatus", 8), M(I, "Initialize", 8), M(I, "RestoreDisplayMode", 4), \
    MI(I, "SetCooperativeLevel", 12, ok0)

#define IDDS_COMMON(I) \
    QI_ADDREF_RELEASE(I), M(I, "AddAttachedSurface", 8), M(I, "AddOverlayDirtyRect", 8), M(I, "Blt", 24), \
    M(I, "BltBatch", 16), M(I, "BltFast", 24), M(I, "DeleteAttachedSurface", 12), M(I, "EnumAttachedSurfaces", 12), \
    M(I, "EnumOverlayZOrders", 16), M(I, "Flip", 12), M(I, "GetAttachedSurface", 12), M(I, "GetBltStatus", 8), \
    M(I, "GetCaps", 8), M(I, "GetClipper", 8), M(I, "GetColorKey", 12), M(I, "GetDC", 8), M(I, "GetFlipStatus", 8), \
    M(I, "GetOverlayPosition", 12), M(I, "GetPalette", 8), M(I, "GetPixelFormat", 8), M(I, "GetSurfaceDesc", 8), \
    M(I, "Initialize", 12), M(I, "IsLost", 4), M(I, "Lock", 20), M(I, "ReleaseDC", 8), M(I, "Restore", 4), \
    M(I, "SetClipper", 8), M(I, "SetColorKey", 12), M(I, "SetOverlayPosition", 12), M(I, "SetPalette", 8), \
    M(I, "Unlock", 8), M(I, "UpdateOverlay", 24), M(I, "UpdateOverlayDisplay", 8), M(I, "UpdateOverlayZOrder", 12)

static uint32_t dd_CreateSurface(HleCtx *c);
static const ComClass *dd_query(const uint8_t iid[16]);
static const ComClass *dds_query(const uint8_t iid[16]);

static const HleDef dd1_methods[] = { IDD_COMMON("IDirectDraw"), M("IDirectDraw", "SetDisplayMode", 16),
                                      M("IDirectDraw", "WaitForVerticalBlank", 12) };
static const HleDef dd2_methods[] = { IDD_COMMON("IDirectDraw2"), M("IDirectDraw2", "SetDisplayMode", 24),
                                      M("IDirectDraw2", "WaitForVerticalBlank", 12),
                                      M("IDirectDraw2", "GetAvailableVidMem", 16) };
static const HleDef dds1_methods[] = { IDDS_COMMON("IDirectDrawSurface") };
static const HleDef dds3_methods[] = { IDDS_COMMON("IDirectDrawSurface3"), M("IDirectDrawSurface3", "GetDDInterface", 8),
                                       M("IDirectDrawSurface3", "PageLock", 8), M("IDirectDrawSurface3", "PageUnlock", 8),
                                       M("IDirectDrawSurface3", "SetSurfaceDesc", 12) };
static const HleDef dds4_methods[] = { IDDS_COMMON("IDirectDrawSurface4"), M("IDirectDrawSurface4", "GetDDInterface", 8),
                                       M("IDirectDrawSurface4", "PageLock", 8), M("IDirectDrawSurface4", "PageUnlock", 8),
                                       M("IDirectDrawSurface4", "SetSurfaceDesc", 12),
                                       M("IDirectDrawSurface4", "SetPrivateData", 20),
                                       M("IDirectDrawSurface4", "GetPrivateData", 16),
                                       M("IDirectDrawSurface4", "FreePrivateData", 8),
                                       M("IDirectDrawSurface4", "GetUniquenessValue", 8),
                                       M("IDirectDrawSurface4", "ChangeUniquenessValue", 4) };
static ComClass cls_dd1 = { "IDirectDraw", dd1_methods, sizeof dd1_methods / sizeof dd1_methods[0], dd_query, 0 };
static ComClass cls_dd2 = { "IDirectDraw2", dd2_methods, sizeof dd2_methods / sizeof dd2_methods[0], dd_query, 0 };
static ComClass cls_dds1 = { "IDirectDrawSurface", dds1_methods, sizeof dds1_methods / sizeof dds1_methods[0], dds_query, 0 };
static ComClass cls_dds3 = { "IDirectDrawSurface3", dds3_methods, sizeof dds3_methods / sizeof dds3_methods[0], dds_query, 0 };
static ComClass cls_dds4 = { "IDirectDrawSurface4", dds4_methods, sizeof dds4_methods / sizeof dds4_methods[0], dds_query, 0 };

static const ComClass *dd_query(const uint8_t iid[16])
{
    if (iid_is(iid, "{6c14db80-a733-11ce-a521-0020af0be560}")) return &cls_dd1; /* IID_IDirectDraw */
    if (iid_is(iid, "{b3a6f3e0-2b43-11cf-a2de-00aa00b93356}")) return &cls_dd2; /* IID_IDirectDraw2 */
    return NULL; /* IDirectDraw4/7 are not offered by DirectDrawCreate objects here */
}

static const ComClass *dds_query(const uint8_t iid[16])
{
    if (iid_is(iid, "{6c14db81-a733-11ce-a521-0020af0be560}")) return &cls_dds1;
    if (iid_is(iid, "{da044e00-69b2-11d0-a1d5-00aa00b8dfbb}")) return &cls_dds3;
    if (iid_is(iid, "{0b2b8630-ad35-11d0-8ea6-00609797ea5b}")) return &cls_dds4;
    return NULL;
}

static uint32_t dd_CreateSurface(HleCtx *c)
{
    uint32_t desc = ARG(1);
    hle_log("  surface desc: flags %08x caps %08x\n", rd32(desc + 4), rd32(desc + 0x68));
    wr32(ARG(2), com_new(&cls_dds1, 16));
    return 0;
}

static uint32_t d_DirectDrawCreate(HleCtx *c)
{
    wr32(ARG(1), com_new(&cls_dd1, 0));
    return 0;
}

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
    { "DSOUND.DLL", "DirectSoundCreate8", -1, "gxx", s_DirectSoundCreate8 },
    { "DDRAW.DLL", "DirectDrawCreateEx", -1, "xxgx", NULL },
    /* reached through GetProcAddress by the DirectX version probe */
    { "DDRAW.DLL", "DirectDrawCreate", 12, "xxx", d_DirectDrawCreate },
    { "DINPUT.DLL", "DirectInputCreateA", 16, "xxxx", NULL },
};
const size_t hle_misc_count = sizeof hle_misc / sizeof hle_misc[0];
