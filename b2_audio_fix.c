/*
 * BioShock 2 Remastered Audio Fix (dsound.dll proxy)
 *
 * Runtime in-memory audio fix for BioShock 2 Remastered (Bioshock2HD.exe):
 *  1. SurroundFrontFix: stops 2D sounds and player-origin 3D sounds (dist < 45)
 *     from bleeding into rear speakers in 5.1 / 7.1 / Dolby Atmos.
 *  2. SpatialAtmos: Windows Spatial Audio (ISpatialAudioClient / Dolby Atmos)
 *     3D dynamic object bridge (with vertical height!) + 7.1 static bed.
 *  3. HRTF: Per-source 3D spherical HRTF (Woodworth ITD + Brown-Duda ILD +
 *     KEMAR pinna elevation) for headphones.
 *  4. ReverbFix: Prevents BioShock 2 Remastered's FMOD EventSystem from wiping
 *     active room reverb when opening menus / vending machines.
 *  5. WeaponBoost + MinChannels: Optional player-weapon category boost (for
 *     Patch 1.4 quiet-guns) and channel-cap bump to prevent combat dropouts.
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include "spatial_atmos.h"
#include "steam_hrtf.h"

static SteamHrtfEngine g_sh;
static SteamHrtfMaster g_sh_master;
static volatile int g_sh_ok;
static wchar_t g_sh_dir[MAX_PATH];
static char g_sh_sofa[MAX_PATH];

#define B2AF_VERSION "1.4.0"

/* ------------------------------------------------------------------ log */
static FILE *g_log;
static wchar_t g_dir[MAX_PATH];

static void open_log(void)
{
    wchar_t p[MAX_PATH];
    _snwprintf(p, MAX_PATH, L"%lsBioshock2AudioFix.log", g_dir);
    g_log = _wfopen(p, L"w");
    if (!g_log) {
        GetTempPathW(MAX_PATH, p);
        wcscat(p, L"Bioshock2AudioFix.log");
        g_log = _wfopen(p, L"w");
    }
}

static void logf_(const char *fmt, ...)
{
    va_list ap;
    SYSTEMTIME t;
    if (!g_log) return;
    GetLocalTime(&t);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
    fflush(g_log);
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

/* --------------------------------------------------------------- config */
static struct {
    int surround_front_fix;
    int spatial_atmos;
    int hrtf_on;
    int steam_air_shelf;
    float turn_smooth_ms;
    int reverb_fix;
    float weapon_boost;
    int min_channels;
    int log_file;
} cfg;

static const char DEFAULT_INI[] =
"; BioShock 2 Remastered Audio Fix " B2AF_VERSION "\r\n"
"; Edit and restart the game to apply.\r\n"
"[Audio]\r\n"
"; 1 = keep 2D sounds and player-origin 3D sounds (gunshots/plasmids) on the\r\n"
";     front soundstage in 5.1/7.1/Atmos instead of bleeding into rear speakers\r\n"
"SurroundFrontFix=1\r\n"
"; 1 = Windows Spatial Audio / Dolby Atmos 3D objects (with height!) + 7.1.4 bed\r\n"
";     for Dolby Atmos Home Theater OR Dolby Atmos for Headphones (auto-falls back if inactive)\r\n"
"SpatialAtmos=0\r\n"
"; OutputMode: Auto | HomeTheater | Headphones | SteamHRTF\r\n"
";   Auto        = automatically detects Dolby Atmos for Headphones vs Home Theater\r\n"
";   Headphones  = natural elevation, crisp 25ms turns, 0% height bleed, 0% center fill, 64 dynamic objects\r\n"
";   HomeTheater = soundbar/AVR elevation lift, height ambience bed, center fill\r\n"
";   SteamHRTF   = Valve Steam Audio 4.8.1 3D Binaural HRTF (free, no Dolby license required)\r\n"
"OutputMode=Auto\r\n"
"; Optional custom SOFA HRTF file path when using SteamHRTF (blank = built-in MIT KEMAR)\r\n"
"SteamHRTFSofa=\r\n"
"; 1 = MIT KEMAR diffuse-field air-shelf (+1.8 dB > 4.5 kHz, auto-off for custom SOFA)\r\n"
"SteamHRTFAirShelf=1\r\n"
"; 1 = per-source 3D binaural HRTF for HEADPHONES (keep 0 for speakers/soundbars)\r\n"
"HRTF=0\r\n"
"; 1 = prevent room reverb from getting wiped/stuck off after menus & vending\r\n"
"ReverbFix=1\r\n"
"; Multiplier for player weapon EventCategories (e.g. 1.4 to boost quiet guns,\r\n"
"; 1.0 = untouched; works alongside or instead of SoundMixStates.ini)\r\n"
"WeaponBoost=1.0\r\n"
"; Minimum FMOD virtual channels (prevents audio dropouts in Big Daddy fights)\r\n"
"MinChannels=256\r\n"
"; Height ambience (0-200) and center fill (0-60), in percent (Home Theater only)\r\n"
"HeightAmbience=65\r\n"
"CenterFill=18\r\n"
"; Optional gain trims in dB (-12 to +12) and turn smoothing in ms (0 = Auto)\r\n"
"DynamicGainDb=0\r\n"
"BedGainDb=0\r\n"
"TurnSmoothingMs=0\r\n"
"[Debug]\r\n"
"LogFile=0\r\n";

static void load_config(void)
{
    wchar_t ini[MAX_PATH], buf[64];
    _snwprintf(ini, MAX_PATH, L"%lsBioshock2AudioFix.ini", g_dir);
    if (GetFileAttributesW(ini) == INVALID_FILE_ATTRIBUTES) {
        FILE *f = _wfopen(ini, L"wb");
        if (f) { fputs(DEFAULT_INI, f); fclose(f); }
    }
    cfg.surround_front_fix = GetPrivateProfileIntW(L"Audio", L"SurroundFrontFix", 1, ini) != 0;
    cfg.spatial_atmos = GetPrivateProfileIntW(L"Audio", L"SpatialAtmos", 0, ini) != 0;
    {
        wchar_t mode_buf[64] = {0};
        wchar_t sofa_buf[MAX_PATH] = {0};
        wcsncpy(g_sh_dir, ini, MAX_PATH - 1);
        { wchar_t *sl = wcsrchr(g_sh_dir, L'\\'); if (sl) *(sl + 1) = L'\0'; }
        GetPrivateProfileStringW(L"Audio", L"SteamHRTFSofa", L"", sofa_buf, MAX_PATH, ini);
        if (sofa_buf[0]) WideCharToMultiByte(CP_UTF8, 0, sofa_buf, -1, g_sh_sofa, MAX_PATH, NULL, NULL);
        GetPrivateProfileStringW(L"Audio", L"OutputMode", L"Auto", mode_buf, 64, ini);
        if (_wcsicmp(mode_buf, L"SteamHRTF") == 0 || _wcsicmp(mode_buf, L"SteamAudio") == 0 ||
            _wcsicmp(mode_buf, L"Steam") == 0 || _wcsicmp(mode_buf, L"HRTF") == 0 || wcscmp(mode_buf, L"3") == 0) {
            cfg.spatial_atmos = 0;
            cfg.hrtf_on = 1;
        } else if (_wcsicmp(mode_buf, L"Headphones") == 0 || _wcsicmp(mode_buf, L"Headphone") == 0 || wcscmp(mode_buf, L"2") == 0)
            atmos_set_output_mode(ATMOS_MODE_HEADPHONES);
        else if (_wcsicmp(mode_buf, L"HomeTheater") == 0 || _wcsicmp(mode_buf, L"Speakers") == 0 || wcscmp(mode_buf, L"1") == 0)
            atmos_set_output_mode(ATMOS_MODE_HOME_THEATER);
        else
            atmos_set_output_mode(ATMOS_MODE_AUTO);
    }
    atmos_set_height_gain(GetPrivateProfileIntW(L"Audio", L"HeightAmbience", 65, ini) / 100.0f);
    atmos_set_center_fill(GetPrivateProfileIntW(L"Audio", L"CenterFill", 18, ini) / 100.0f);
    {
        wchar_t fbuf[64] = {0};
        GetPrivateProfileStringW(L"Audio", L"DynamicGainDb", L"0", fbuf, 64, ini);
        atmos_set_dyn_gain_db((float)_wtof(fbuf));
        GetPrivateProfileStringW(L"Audio", L"BedGainDb", L"0", fbuf, 64, ini);
        atmos_set_bed_gain_db((float)_wtof(fbuf));
        GetPrivateProfileStringW(L"Audio", L"TurnSmoothingMs", L"0", fbuf, 64, ini);
        cfg.turn_smooth_ms = (float)_wtof(fbuf);
        atmos_set_turn_smooth_ms(cfg.turn_smooth_ms);
    }
    cfg.steam_air_shelf = GetPrivateProfileIntW(L"Audio", L"SteamHRTFAirShelf", 1, ini) != 0;
    if (!cfg.hrtf_on)
        cfg.hrtf_on = cfg.spatial_atmos ? 0 : (GetPrivateProfileIntW(L"Audio", L"HRTF", 0, ini) != 0);
    cfg.reverb_fix = GetPrivateProfileIntW(L"Audio", L"ReverbFix", 1, ini) != 0;
    cfg.min_channels = GetPrivateProfileIntW(L"Audio", L"MinChannels", 256, ini);
    cfg.log_file = GetPrivateProfileIntW(L"Debug", L"LogFile", 0, ini) != 0;
    GetPrivateProfileStringW(L"Audio", L"WeaponBoost", L"1.0", buf, 64, ini);
    cfg.weapon_boost = clampf((float)_wtof(buf), 0.1f, 4.0f);
}

/* ----------------------------------------------------------- FMOD types */
typedef struct { void *instance; void *plugindata; unsigned short speakermask; } DspState;
typedef int (__stdcall *DspCB_t)(DspState *);
typedef int (__stdcall *DspRead_t)(DspState *, float *, float *, unsigned, int, int);

typedef struct {
    char name[32];
    unsigned version;
    int channels;
    DspCB_t create, release, reset;
    DspRead_t read;
    void *setposition;
    int numparameters;
    void *paramdesc;
    void *setparameter, *getparameter, *config;
    int configwidth, configheight;
    void *userdata;
} DspDesc;

typedef struct { float x, y, z; } FmodVec;

/* FMOD_REVERB_PROPERTIES (FMOD Ex 4.44: Instance at +0, Environment at +4, ..., Room at +20) */
typedef struct {
    int Instance;
    int Environment;
    float EnvSize;
    float EnvDiffusion;
    int Room;
    int RoomHF;
    int RoomLF;
    float DecayTime;
    float DecayHFRatio;
    float DecayLFRatio;
    int Reflections;
    float ReflectionsDelay;
    float ReflectionsPan[3];
    int Reverb;
    float ReverbDelay;
    float ReverbPan[3];
    float EchoTime;
    float EchoDepth;
    float ModulationTime;
    float ModulationDepth;
    float AirAbsorptionHF;
    float HFReference;
    float LFReference;
    float RoomRolloffFactor;
    float Diffusion;
    float Density;
    unsigned int Flags;
} FmodReverbProps;

typedef int (__stdcall *SysInit_t)(void *, int, unsigned, void *);
typedef int (__stdcall *SysFmt_t)(void *, int *, int *, int *, int *, int *, int *);
typedef int (__stdcall *SetI_t)(void *, int);
typedef int (__stdcall *GetI_t)(void *, int *);
typedef int (__stdcall *ObjPtr_t)(void *, void *);
typedef int (__stdcall *ObjPtr2_t)(void *, void *, void *);
typedef int (__stdcall *SndMode_t)(void *, unsigned *);
typedef int (__stdcall *SndFmt_t)(void *, int *, int *, int *, int *);
typedef int (__stdcall *ChMix_t)(void *, float, float, float, float, float, float, float, float);
typedef int (__stdcall *ChPl_t)(void *, float);
typedef int (__stdcall *ChPlayQ_t)(void *, unsigned char *);
typedef int (__stdcall *ChSetCG_t)(void *, void *);
typedef int (__stdcall *SysListen_t)(void *, int, const FmodVec *, const FmodVec *, const FmodVec *, const FmodVec *);
typedef int (__stdcall *Ch3DAttr_t)(void *, const FmodVec *, const FmodVec *);
typedef int (__stdcall *SysPlay_t)(void *, int, void *, int, void **);
typedef int (__stdcall *EvSetRev_t)(void *, const FmodReverbProps *);
typedef int (__stdcall *CatSetVol_t)(void *, float);
typedef int (__stdcall *CatGetInfo_t)(void *, int *, char **);

static SysInit_t o_init;
static SysFmt_t p_getSoftwareFormat;
static SetI_t p_setSoftwareChannels;
static ObjPtr_t p_getAdvanced, p_setAdvanced;
static ObjPtr2_t p_createDSP, p_cgAddDSP, p_createCG;
typedef int (__stdcall *CGGetVol_t)(void *, float *);
static ObjPtr_t p_getCurrentSound, p_cgAddGroup, p_getMasterCG, p_chGetCG, p_cgGetParent;
static CGGetVol_t p_cgGetVol;
static SndMode_t p_chGetMode;
static SndFmt_t p_sndGetFormat;
static ChMix_t p_chSpeakerMix;
static ChMix_t o_setSpeakerMix;
static ChPl_t o_set3DPanLevel;
typedef int (__stdcall *ChSetMode_t)(void *, unsigned);
static ChSetMode_t o_chSetMode;
static ChPlayQ_t p_chIsPlaying, p_chGetPaused;
static ChSetCG_t o_setChannelGroup;
static SysListen_t o_set3DListener;
static Ch3DAttr_t o_set3DAttr;
static SysPlay_t o_playSound;
static EvSetRev_t o_evSetReverb;
static CatSetVol_t o_catSetVol;
static CatGetInfo_t p_catGetInfo;

static int g_rate = 48000;
static int g_spkmode = 2;
static FmodVec g_lpos, g_lfwd, g_lup;
static volatile int g_lpos_valid;
static volatile int g_atmos_on;
static LONG g_play_logs, g_near_logs, g_slot_logs, g_rev_logs, g_cat_logs, g_lis_logs;

/* ------------------------------------------- HRTF / SpatialAtmos pool */
#define POOL_MAX ATMOS_MAX_VOICES
#define HRTF_DLY_N 64

typedef struct {
    void *cg;
    void *dsp;
    void *ch;
    void *parent_cg;
    volatile float px, py, pz;
    volatile float pan_level;
    volatile float cg_gain;
    float cur_gain, bed_send;
    volatile int pos_valid;
    float dly[HRTF_DLY_N];
    int wpos;
    float cur_dL, cur_dR;
    float shLx1, shLy1, shRx1, shRy1;
    float bqLx1, bqLx2, bqLy1, bqLy2;
    float bqRx1, bqRx2, bqRy1, bqRy2;
    SteamHrtfVoice sh_v;
} SpatialSlot;

static SpatialSlot g_slots[POOL_MAX];
static CRITICAL_SECTION g_pool_cs;
static volatile int g_pool_ready;
static int g_pool_count = POOL_MAX;
static int g_pool_init_idx = -1;

static int __stdcall atmos_bed_read(DspState *st, float *in, float *out, unsigned len, int inch, int outch)
{
    (void)st;
    if (g_atmos_on && atmos_is_active()) {
        atmos_push_bed(in, len, inch);
        if (len > 0 && outch > 0)
            memset(out, 0, (size_t)len * (size_t)outch * sizeof(float));
        return 0;
    }
    if (in != out && len > 0 && outch > 0)
        memcpy(out, in, (size_t)len * (size_t)outch * sizeof(float));
    return 0;
}

static DspDesc g_atmos_bed_desc = {
    "BioShock2 Spatial Atmos Bed", 0x00010000, 0,
    NULL, NULL, NULL, atmos_bed_read, NULL,
    0, NULL, NULL, NULL, NULL, 0, 0, NULL };

static int __stdcall steam_master_read(DspState *st, float *in, float *out, unsigned len, int inch, int outch)
{
    (void)st;
    if (in != out && len > 0 && outch > 0)
        memcpy(out, in, (size_t)len * (size_t)outch * sizeof(float));
    if (g_sh_ok && out && len > 0 && outch >= 2)
        steam_hrtf_master_process(&g_sh_master, out, len, outch);
    return 0;
}

static DspDesc g_steam_master_desc = {
    "BioShock2 SteamHRTF Master", 0x00010000, 0,
    NULL, NULL, NULL, steam_master_read, NULL,
    0, NULL, NULL, NULL, NULL, 0, 0, NULL };

static int __stdcall slot_create(DspState *st)
{
    int idx = g_pool_init_idx;
    if (idx >= 0 && idx < POOL_MAX) st->plugindata = &g_slots[idx];
    return 0;
}

static int __stdcall slot_release(DspState *st)
{
    st->plugindata = NULL;
    return 0;
}

static int is_mono_event(void *ch)
{
    void *snd = NULL;
    int ty, fmt, nch, bits;
    return p_getCurrentSound && p_sndGetFormat && !p_getCurrentSound(ch, &snd) && snd &&
           !p_sndGetFormat(snd, &ty, &fmt, &nch, &bits) && nch == 1;
}

static float calc_group_gain(void *grp)
{
    float g = 1.0f;
    int depth = 0;
    while (grp && depth < 8) {
        float v = 1.0f;
        void *par = NULL;
        if (p_cgGetVol && p_cgGetVol(grp, &v) == 0) g *= clampf(v, 0.0f, 2.0f);
        if (!p_cgGetParent || p_cgGetParent(grp, &par) != 0 || par == grp) break;
        grp = par;
        depth++;
    }
    /* Limit makeup gain to 1.5x so quiet categories keep their dynamics. */
    float shaped = sqrtf(clampf(g, 0.0f, 2.0f));
    return fminf(1.35f, g_atmos_on ? fminf(shaped, 1.5f*g) : shaped);
}

static int __stdcall slot_dsp_read(DspState *st, float *in, float *out, unsigned len, int inch, int outch)
{
    SpatialSlot *s = (SpatialSlot *)st->plugindata;
    unsigned n;
    if (!s || inch < 1 || outch < 2) {
        if (in != out && len > 0 && outch > 0)
            memcpy(out, in, (size_t)len * (size_t)outch * sizeof(float));
        return 0;
    }

    if (g_atmos_on && atmos_is_active()) {
        int slot_idx = (int)(s - g_slots);
        float sx = 0.0f, sy = 0.0f, sz = -1.5f;
        int valid = 0;
        if (s->pos_valid && g_lpos_valid && s->pan_level > 0.01f) {
            FmodVec lp = g_lpos, lf = g_lfwd, lu = g_lup;
            float fl = sqrtf(lf.x * lf.x + lf.y * lf.y + lf.z * lf.z);
            float ul = sqrtf(lu.x * lu.x + lu.y * lu.y + lu.z * lu.z);
            if (fl > 1e-4f && ul > 1e-4f) {
                lf.x /= fl; lf.y /= fl; lf.z /= fl;
                lu.x /= ul; lu.y /= ul; lu.z /= ul;
                float rx = lu.y * lf.z - lu.z * lf.y;
                float ry = lu.z * lf.x - lu.x * lf.z;
                float rz = lu.x * lf.y - lu.y * lf.x;
                float rl = sqrtf(rx * rx + ry * ry + rz * rz);
                if (rl > 1e-4f) {
                    rx /= rl; ry /= rl; rz /= rl;
                    float dx = s->px - lp.x, dy = s->py - lp.y, dz = s->pz - lp.z;
                    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
                    /* BioShock 2 FMOD coords are in meters/scaled units: ONLY snap exact origin (dist < 0.25)
                       so nearby world objects (0.7m+) stay 100% directional on a tight 1.0m..1.8m Atmos dome! */
                    float t = clampf((dist - 0.25f) / 0.45f, 0.0f, 1.0f);
                    t = t * t * (3.0f - 2.0f * t);
                    float dm = clampf(dist * 0.15f, 1.0f, 1.8f);
                    float scale = (dist > 1e-4f) ? (dm / dist) : 0.0f;
                    float tx = (dx * rx + dy * ry + dz * rz) * scale;
                    float ty = (dx * lu.x + dy * lu.y + dz * lu.z) * scale;
                    float tz = -(dx * lf.x + dy * lf.y + dz * lf.z) * scale;
                    sx = tx * t;
                    sy = ty * t;
                    sz = -1.5f * (1.0f - t) + tz * t;
                    valid = 1;
                }
            }
        }
        atmos_mix_source(slot_idx, in, out, len, inch, outch, sx, sy, sz, valid,
                         s->cg_gain, &s->cur_gain, &s->bed_send);
        return 0;
    }

    /* Valve Steam Audio 4.8.1 Measured Binaural HRTF (replaces analytic Woodworth/Brown-Duda when phonon.dll is loaded) */
    if (g_sh_ok && s->sh_v.fx) {
        float pan = s->pan_level;
        float dx_u = 0.0f, dy_u = 0.0f, dz_u = -1.0f;
        float blend = 0.0f;
        if (s->pos_valid && g_lpos_valid && pan > 0.01f) {
            FmodVec lp = g_lpos, lf = g_lfwd, lu = g_lup;
            float fl = sqrtf(lf.x * lf.x + lf.y * lf.y + lf.z * lf.z);
            float ul = sqrtf(lu.x * lu.x + lu.y * lu.y + lu.z * lu.z);
            if (fl > 1e-4f && ul > 1e-4f) {
                lf.x /= fl; lf.y /= fl; lf.z /= fl;
                lu.x /= ul; lu.y /= ul; lu.z /= ul;
                float rx = lu.y * lf.z - lu.z * lf.y;
                float ry = lu.z * lf.x - lu.x * lf.z;
                float rz = lu.x * lf.y - lu.y * lf.x;
                float rl = sqrtf(rx * rx + ry * ry + rz * rz);
                if (rl > 1e-4f) {
                    rx /= rl; ry /= rl; rz /= rl;
                    float ddx = s->px - lp.x, ddy = s->py - lp.y, ddz = s->pz - lp.z;
                    float dist = sqrtf(ddx * ddx + ddy * ddy + ddz * ddz);
                    /* Smoothstep near-field blend (0.25..0.75m) matching Atmos — zero hard pop at threshold! */
                    if (dist > 1e-4f) {
                        float t = clampf((dist - 0.25f) / 0.50f, 0.0f, 1.0f);
                        t = t * t * (3.0f - 2.0f * t);
                        if (t > 0.001f) {
                            dx_u = (ddx * rx + ddy * ry + ddz * rz) / dist;
                            dy_u = (ddx * lu.x + ddy * lu.y + ddz * lu.z) / dist;
                            dz_u = -(ddx * lf.x + ddy * lf.y + ddz * lf.z) / dist;
                            blend = clampf(pan * t, 0.0f, 1.0f);
                        }
                    }
                }
            }
        }
        float tgt_cg = s->cg_gain, cg = s->cur_gain;
        float mono_blk[512], lr_blk[1024];
        unsigned off = 0;
        while (off < len) {
            unsigned blk = len - off;
            if (blk > 512) blk = 512;
            for (n = 0; n < blk; n++) {
                cg += (tgt_cg - cg) * 0.01f;
                mono_blk[n] = in[(size_t)(off + n) * (size_t)inch] * cg;
            }
            steam_hrtf_voice_process(&g_sh, &s->sh_v, mono_blk, lr_blk, blk, dx_u, dy_u, dz_u, blend, 1.0f, 0);
            for (n = 0; n < blk; n++) {
                float oL = lr_blk[n * 2 + 0], oR = lr_blk[n * 2 + 1];
                float *po = out + (size_t)(off + n) * (size_t)outch;
                po[0] = steam_hrtf_soft_clip(oL, 0.88f, 0.98f);
                po[1] = steam_hrtf_soft_clip(oR, 0.88f, 0.98f);
                { int c; for (c = 2; c < outch; c++) po[c] = 0.0f; }
            }
            off += blk;
        }
        s->cur_gain = cg;
        return 0;
    }

    /* Per-source 3D spherical HRTF (Woodworth ITD + Broadband & Brown-Duda ILD + KEMAR elevation) */
    {
        float sr = (float)(g_rate > 8000 ? g_rate : 48000);
        float pan = s->pan_level;
        float tgt_dL = 0.0f, tgt_dR = 0.0f;
        float gL = 1.0f, gR = 1.0f;         /* broadband ILD */
        float aL = 1.0f, aR = 1.0f, back_att = 1.0f;
        float notch_hz = 8000.0f, notch_db = 0.0f;

        if (s->pos_valid && g_lpos_valid && pan > 0.01f) {
            FmodVec lp = g_lpos, lf = g_lfwd, lu = g_lup;
            float fl = sqrtf(lf.x * lf.x + lf.y * lf.y + lf.z * lf.z);
            float ul = sqrtf(lu.x * lu.x + lu.y * lu.y + lu.z * lu.z);
            if (fl > 1e-4f && ul > 1e-4f) {
                lf.x /= fl; lf.y /= fl; lf.z /= fl;
                lu.x /= ul; lu.y /= ul; lu.z /= ul;
                float rx = lu.y * lf.z - lu.z * lf.y;
                float ry = lu.z * lf.x - lu.x * lf.z;
                float rz = lu.x * lf.y - lu.y * lf.x;
                float rl = sqrtf(rx * rx + ry * ry + rz * rz);
                if (rl > 1e-4f) {
                    rx /= rl; ry /= rl; rz /= rl;
                    float dx = s->px - lp.x, dy = s->py - lp.y, dz = s->pz - lp.z;
                    float dist = sqrtf(dx * dx + dy * dy + dz * dz);
                    if (dist >= 0.5f) {
                        float lx = (dx * rx + dy * ry + dz * rz) / dist;
                        float ly = (dx * lu.x + dy * lu.y + dz * lu.z) / dist;
                        float lz = (dx * lf.x + dy * lf.y + dz * lf.z) / dist;
                        float lat = clampf(lx, -1.0f, 1.0f);
                        float th = asinf(lat);
                        float itd_samp = 0.0002551f * sr * (fabsf(th) + sinf(fabsf(th))) * pan;
                        if (itd_samp > (float)(HRTF_DLY_N - 4)) itd_samp = (float)(HRTF_DLY_N - 4);
                        if (lat > 0.0f) { tgt_dL = itd_samp; tgt_dR = 0.0f; }
                        else            { tgt_dL = 0.0f; tgt_dR = itd_samp; }
                        /* Broadband ILD + Brown-Duda frequency-dependent head shadow */
                        gR = clampf(1.0f + 0.15f * lat * pan - (lat < 0.0f ? -0.55f * lat * pan : 0.0f), 0.30f, 1.15f);
                        gL = clampf(1.0f - 0.15f * lat * pan - (lat > 0.0f ?  0.55f * lat * pan : 0.0f), 0.30f, 1.15f);
                        aR = clampf(1.0f + 0.65f * (lat - 1.0f) * pan, 0.14f, 1.0f);
                        aL = clampf(1.0f + 0.65f * (-lat - 1.0f) * pan, 0.14f, 1.0f);
                        if (lz < 0.0f) back_att = 1.0f + 0.50f * lz * pan; /* down to 0.50 behind */
                        float elev = asinf(clampf(ly, -1.0f, 1.0f));
                        float en = elev * (2.0f / 3.14159265f);
                        notch_hz = 7800.0f + en * (en > 0.0f ? 3600.0f : 2600.0f);
                        if (notch_hz > sr * 0.42f) notch_hz = sr * 0.42f;
                        notch_db = -8.0f * pan * (0.35f + 0.65f * fabsf(en));
                    }
                }
            }
        }

        float k_sh = 1.0f / tanf(3.14159265f * 1300.0f / sr);
        float inv_sh = 1.0f / (1.0f + k_sh);
        float b0L = (aL * back_att + k_sh) * inv_sh, b1L = (aL * back_att - k_sh) * inv_sh;
        float b0R = (aR * back_att + k_sh) * inv_sh, b1R = (aR * back_att - k_sh) * inv_sh;
        float a1_sh = (1.0f - k_sh) * inv_sh;

        float A = powf(10.0f, notch_db / 40.0f);
        float w0 = 2.0f * 3.14159265f * notch_hz / sr;
        float cw = cosf(w0), sw = sinf(w0);
        float q_alpha = sw / (2.0f * 2.0f);
        float pb0 = 1.0f + q_alpha * A, pb1 = -2.0f * cw, pb2 = 1.0f - q_alpha * A;
        float pa0 = 1.0f + q_alpha / A, pa1 = -2.0f * cw, pa2 = 1.0f - q_alpha / A;
        float ip0 = 1.0f / pa0;
        pb0 *= ip0; pb1 *= ip0; pb2 *= ip0; pa1 *= ip0; pa2 *= ip0;

        float cur_dL = s->cur_dL, cur_dR = s->cur_dR;
        float tgt_cg = s->cg_gain, cg = s->cur_gain;
        int wp = s->wpos;
        float shLx1 = s->shLx1, shLy1 = s->shLy1, shRx1 = s->shRx1, shRy1 = s->shRy1;
        float bqLx1 = s->bqLx1, bqLx2 = s->bqLx2, bqLy1 = s->bqLy1, bqLy2 = s->bqLy2;
        float bqRx1 = s->bqRx1, bqRx2 = s->bqRx2, bqRy1 = s->bqRy1, bqRy2 = s->bqRy2;

        for (n = 0; n < len; n++) {
            cg += (tgt_cg - cg) * 0.01f;
            float x = in[(size_t)n * (size_t)inch] * cg;
            s->dly[wp] = x;
            cur_dL += (tgt_dL - cur_dL) * 0.01f;
            cur_dR += (tgt_dR - cur_dR) * 0.01f;

            int iL = (int)cur_dL; float fL = cur_dL - (float)iL;
            float dL = s->dly[(wp - iL) & (HRTF_DLY_N - 1)];
            dL += (s->dly[(wp - iL - 1) & (HRTF_DLY_N - 1)] - dL) * fL;

            int iR = (int)cur_dR; float fR = cur_dR - (float)iR;
            float dR = s->dly[(wp - iR) & (HRTF_DLY_N - 1)];
            dR += (s->dly[(wp - iR - 1) & (HRTF_DLY_N - 1)] - dR) * fR;

            float yL = b0L * dL + b1L * shLx1 - a1_sh * shLy1;
            shLx1 = dL; shLy1 = yL;
            float yR = b0R * dR + b1R * shRx1 - a1_sh * shRy1;
            shRx1 = dR; shRy1 = yR;

            float oL = (pb0 * yL + pb1 * bqLx1 + pb2 * bqLx2 - pa1 * bqLy1 - pa2 * bqLy2) * gL;
            bqLx2 = bqLx1; bqLx1 = yL; bqLy2 = bqLy1; bqLy1 = oL / (gL > 0.01f ? gL : 1.0f);
            float oR = (pb0 * yR + pb1 * bqRx1 + pb2 * bqRx2 - pa1 * bqRy1 - pa2 * bqRy2) * gR;
            bqRx2 = bqRx1; bqRx1 = yR; bqRy2 = bqRy1; bqRy1 = oR / (gR > 0.01f ? gR : 1.0f);

            float *po = out + (size_t)n * (size_t)outch;
            po[0] = steam_hrtf_soft_clip(oL, 0.88f, 0.98f);
            po[1] = steam_hrtf_soft_clip(oR, 0.88f, 0.98f);
            { int c; for (c = 2; c < outch; c++) po[c] = 0.0f; }
            wp = (wp + 1) & (HRTF_DLY_N - 1);
        }

        s->wpos = wp; s->cur_dL = cur_dL; s->cur_dR = cur_dR; s->cur_gain = cg;
        s->shLx1 = shLx1; s->shLy1 = shLy1; s->shRx1 = shRx1; s->shRy1 = shRy1;
        s->bqLx1 = bqLx1; s->bqLx2 = bqLx2; s->bqLy1 = bqLy1; s->bqLy2 = bqLy2;
        s->bqRx1 = bqRx1; s->bqRx2 = bqRx2; s->bqRy1 = bqRy1; s->bqRy2 = bqRy2;
    }
    return 0;
}

static DspDesc g_slot_desc = {
    "BioShock2 3D Spatial", 0x00010000, 0,
    slot_create, slot_release, NULL, slot_dsp_read, NULL,
    0, NULL, NULL, NULL, NULL, 0, 0, NULL };

static void pool_init(void *sys)
{
    void *master = NULL;
    int i, ok = 0, limit = 32;
    if ((!cfg.hrtf_on && !g_atmos_on) || !sys || !p_createCG || !p_createDSP || !p_cgAddDSP || !p_cgAddGroup) return;
    if (g_atmos_on) {
        limit = ATMOS_MAX_VOICES;
        if (limit > POOL_MAX) limit = POOL_MAX;
        if (limit <= 0) return;
    } else if (cfg.hrtf_on) {
        g_sh_ok = steam_hrtf_init(&g_sh, g_sh_dir, g_rate > 8000 ? g_rate : 48000, g_sh_sofa);
        if (g_sh_ok) {
            if (cfg.turn_smooth_ms >= 5.0f) g_sh.turn_smooth_ms = cfg.turn_smooth_ms;
            steam_hrtf_master_init(&g_sh_master, g_rate > 8000 ? g_rate : 48000,
                                   cfg.steam_air_shelf && !g_sh.using_sofa);
            limit = 64;
            if (limit > POOL_MAX) limit = POOL_MAX;
            logf_("[ok] Valve Steam Audio 4.8.1 Binaural HRTF loaded (%s, airShelf=%d, slots=%d)",
                  g_sh.using_sofa ? g_sh_sofa : "MIT KEMAR", g_sh_master.air_shelf_on, limit);
        }
    }
    g_pool_count = limit;
    if (p_getMasterCG) p_getMasterCG(sys, &master);
    if (g_sh_ok && master && p_createDSP && p_cgAddDSP) {
        void *mdsp = NULL, *mconn = NULL;
        if (p_createDSP(sys, &g_steam_master_desc, &mdsp) == 0 && mdsp &&
            p_cgAddDSP(master, mdsp, &mconn) == 0) {
            logf_("[ok] SteamHRTF Master air-shelf & linked stereo limiter connected");
        }
    }
    EnterCriticalSection(&g_pool_cs);
    for (i = 0; i < limit; i++) {
        char nm[24];
        void *cg = NULL, *dsp = NULL, *conn = NULL;
        _snprintf(nm, sizeof nm, g_atmos_on ? "B2_ATMOS_%02d" : "B2_HRTF_%02d", i);
        if (p_createCG(sys, nm, &cg) == 0 && cg) {
            g_pool_init_idx = i;
            if (p_createDSP(sys, &g_slot_desc, &dsp) == 0 && dsp) {
                if (p_cgAddDSP(cg, dsp, &conn) == 0) {
                    if (master) p_cgAddGroup(master, cg);
                    memset(&g_slots[i], 0, sizeof g_slots[i]);
                    g_slots[i].cg = cg;
                    g_slots[i].dsp = dsp;
                    g_slots[i].pan_level = 1.0f;
                    if (g_sh_ok) steam_hrtf_voice_init(&g_sh, &g_slots[i].sh_v);
                    ok++;
                }
            }
        }
    }
    g_pool_init_idx = -1;
    g_pool_ready = (ok > 0);
    LeaveCriticalSection(&g_pool_cs);
    logf_("[ok] %s pool ready: %d/%d slots",
          g_atmos_on ? "SpatialAtmos 3D" : (g_sh_ok ? "Steam Audio 3D HRTF" : "HRTF 3D (fallback)"), ok, limit);
}

static SpatialSlot *pool_find(void *ch)
{
    int i;
    if (!g_pool_ready || !ch) return NULL;
    for (i = 0; i < g_pool_count; i++)
        if (g_slots[i].ch == ch) return &g_slots[i];
    return NULL;
}

static SpatialSlot *pool_acquire(void *ch)
{
    int i;
    SpatialSlot *slot = NULL;
    if (!g_pool_ready || !ch) return NULL;
    EnterCriticalSection(&g_pool_cs);
    for (i = 0; i < g_pool_count; i++) {
        if (g_slots[i].ch == ch) { slot = &g_slots[i]; break; }
    }
    if (!slot) {
        for (i = 0; i < g_pool_count; i++) {
            unsigned char playing = 0;
            if (!g_slots[i].cg || (g_atmos_on && atmos_obj_pending(i))) continue;
            if (!g_slots[i].ch || (p_chIsPlaying && (p_chIsPlaying(g_slots[i].ch, &playing) != 0 || !playing))) {
                slot = &g_slots[i];
                break;
            }
        }
    }
    if (slot) {
        if (g_atmos_on) atmos_reset_obj((int)(slot - g_slots));
        if (g_sh_ok) steam_hrtf_voice_request_reset(&slot->sh_v);
        slot->bed_send = 0.70f;
        slot->ch = ch;
        slot->parent_cg = NULL;
        slot->pos_valid = 0;
        slot->pan_level = 1.0f;
        slot->cg_gain = 1.0f;
        slot->cur_gain = 0.0f; /* fade in smoothly from 0 on new sound */
        memset(slot->dly, 0, sizeof slot->dly);
        slot->shLx1 = slot->shLy1 = slot->shRx1 = slot->shRy1 = 0.0f;
        slot->bqLx1 = slot->bqLx2 = slot->bqLy1 = slot->bqLy2 = 0.0f;
        slot->bqRx1 = slot->bqRx2 = slot->bqRy1 = slot->bqRy2 = 0.0f;
        slot->cur_dL = slot->cur_dR = 0.0f;
    }
    LeaveCriticalSection(&g_pool_cs);
    return slot;
}

/* ----------------------------------------------------------- FMOD hooks */
static int __stdcall setmode_hook(void *ch, unsigned mode)
{
    int r = o_chSetMode(ch, mode);
    if (r == 0 && (mode & 0x10) && (cfg.hrtf_on || g_atmos_on) && g_pool_ready && o_setChannelGroup && !pool_find(ch)) {
        unsigned char is_paused = 0;
        if (p_chGetPaused && p_chGetPaused(ch, &is_paused) == 0 && is_paused && is_mono_event(ch)) {
            void *prev_grp = NULL;
            float g = 1.0f;
            if (p_chGetCG) p_chGetCG(ch, &prev_grp);
            if (prev_grp) g = calc_group_gain(prev_grp);
            if (g >= 0.02f) {
                SpatialSlot *s = pool_acquire(ch);
                if (s && s->cg) {
                    if (prev_grp && prev_grp != s->cg) {
                        s->parent_cg = prev_grp;
                        s->cg_gain = g;
                    }
                    if (o_set3DPanLevel) o_set3DPanLevel(ch, 0.0f);
                    if (o_setSpeakerMix) o_setSpeakerMix(ch, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                    else if (p_chSpeakerMix) p_chSpeakerMix(ch, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                    o_setChannelGroup(ch, s->cg);
                    if (InterlockedIncrement(&g_slot_logs) <= 30)
                        logf_("[%s] 3D event -> slot %d (gain=%.2f via paused setMode)", g_atmos_on ? "SpatialAtmos" : "HRTF", (int)(s - g_slots), s->cg_gain);
                }
            }
        }
    }
    return r;
}

static int __stdcall setcg_hook(void *ch, void *grp)
{
    if ((cfg.hrtf_on || g_atmos_on) && g_pool_ready && grp) {
        SpatialSlot *s = pool_find(ch);
        if (s && s->cg && grp != s->cg) {
            /* Keep s->cg safely parented under master so temporary fmod_event groups
               never mute/destroy it; just track grp's volume! */
            s->parent_cg = grp;
            s->cg_gain = calc_group_gain(grp);
            return 0;
        }
    }
    return o_setChannelGroup(ch, grp);
}

static int __stdcall listener_hook(void *sys, int listener, const FmodVec *pos, const FmodVec *vel, const FmodVec *fwd, const FmodVec *up)
{
    if (listener == 0 && pos && fwd) {
        g_lpos = *pos;
        g_lfwd = *fwd;
        if (up) g_lup = *up;
        else { g_lup.x = 0.0f; g_lup.y = 1.0f; g_lup.z = 0.0f; }
        g_lpos_valid = 1;
        if (InterlockedIncrement(&g_lis_logs) <= 5) {
            logf_("[Listener] pos=(%.1f,%.1f,%.1f) fwd=(%.2f,%.2f,%.2f) up=(%.2f,%.2f,%.2f)",
                  g_lpos.x, g_lpos.y, g_lpos.z, g_lfwd.x, g_lfwd.y, g_lfwd.z, g_lup.x, g_lup.y, g_lup.z);
        }
    }
    return o_set3DListener(sys, listener, pos, vel, fwd, up);
}

static int __stdcall set3dattr_hook(void *ch, const FmodVec *pos, const FmodVec *vel)
{
    FmodVec adj;
    if (pos && (cfg.hrtf_on || g_atmos_on) && g_pool_ready) {
        SpatialSlot *s = pool_find(ch);
        if (!s && o_setChannelGroup) {
            /* Only move a channel to an Atmos/HRTF ChannelGroup while it is still PAUSED!
               Moving an already-playing channel across ChannelGroups mid-waveform causes audible pops. */
            unsigned char is_paused = 0;
            if (p_chGetPaused && p_chGetPaused(ch, &is_paused) == 0 && is_paused && is_mono_event(ch)) {
                void *prev_grp = NULL;
                float g = 1.0f;
                if (p_chGetCG) p_chGetCG(ch, &prev_grp);
                if (prev_grp) g = calc_group_gain(prev_grp);
                if (g >= 0.02f) {
                    s = pool_acquire(ch);
                    if (s && s->cg) {
                        if (prev_grp && prev_grp != s->cg) {
                            s->parent_cg = prev_grp;
                            s->cg_gain = g;
                        }
                        if (o_set3DPanLevel) o_set3DPanLevel(ch, 0.0f);
                        if (o_setSpeakerMix) o_setSpeakerMix(ch, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                        else if (p_chSpeakerMix) p_chSpeakerMix(ch, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                        o_setChannelGroup(ch, s->cg);
                        if (InterlockedIncrement(&g_slot_logs) <= 30)
                            logf_("[%s] 3D event -> slot %d (gain=%.2f via paused set3DAttributes)", g_atmos_on ? "SpatialAtmos" : "HRTF", (int)(s - g_slots), s->cg_gain);
                    }
                }
            }
        } else if (s && s->parent_cg) {
            s->cg_gain = calc_group_gain(s->parent_cg);
        }
        if (s) { s->px = pos->x; s->py = pos->y; s->pz = pos->z; s->pos_valid = 1; }
    }
    if (pos && cfg.surround_front_fix && g_spkmode >= 3 && g_lpos_valid) {
        float dx = pos->x - g_lpos.x, dy = pos->y - g_lpos.y, dz = pos->z - g_lpos.z;
        float dist = sqrtf(dx * dx + dy * dy + dz * dz);
        if (dist < 0.5f) {
            float flen = sqrtf(g_lfwd.x * g_lfwd.x + g_lfwd.y * g_lfwd.y + g_lfwd.z * g_lfwd.z);
            if (flen > 0.001f) {
                adj.x = g_lpos.x + (g_lfwd.x / flen) * 0.5f;
                adj.y = g_lpos.y + (g_lfwd.y / flen) * 0.5f;
                adj.z = g_lpos.z + (g_lfwd.z / flen) * 0.5f;
                pos = &adj;
            }
            if (o_setSpeakerMix) o_setSpeakerMix(ch, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
            else if (p_chSpeakerMix) p_chSpeakerMix(ch, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
            if (InterlockedIncrement(&g_near_logs) <= 30)
                logf_("[front-snap] 3D near-player dist=%.1f -> pushed forward", dist);
        }
    }
    return o_set3DAttr(ch, pos, vel);
}

static int __stdcall playsound_hook(void *sys, int chidx, void *snd, int paused, void **ch_out)
{
    int r = o_playSound(sys, chidx, snd, paused, ch_out);
    if (r == 0 && ch_out && *ch_out && p_chGetMode) {
        unsigned cm = 0;
        if (p_chGetMode(*ch_out, &cm) == 0) {
            int is3d = (cm & 0x10) != 0;
            int ty = 0, fm = 0, nch = 0, bits = 0;
            if (snd && p_sndGetFormat) p_sndGetFormat(snd, &ty, &fm, &nch, &bits);
            if ((cfg.hrtf_on || g_atmos_on) && g_pool_ready && is3d && nch == 1 && o_setChannelGroup) {
                void *prev_grp = NULL;
                float g = 1.0f;
                if (p_chGetCG) p_chGetCG(*ch_out, &prev_grp);
                if (prev_grp) g = calc_group_gain(prev_grp);
                SpatialSlot *s = pool_acquire(*ch_out);
                if (s && s->cg) {
                    if (prev_grp && prev_grp != s->cg) {
                        s->parent_cg = prev_grp;
                        s->cg_gain = g;
                    }
                    if (o_set3DPanLevel) o_set3DPanLevel(*ch_out, 0.0f);
                    if (o_setSpeakerMix) o_setSpeakerMix(*ch_out, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                    else if (p_chSpeakerMix) p_chSpeakerMix(*ch_out, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                    o_setChannelGroup(*ch_out, s->cg);
                    if (InterlockedIncrement(&g_slot_logs) <= 30)
                        logf_("[%s] 3D mono -> slot %d (gain=%.2f)", g_atmos_on ? "SpatialAtmos" : "HRTF", (int)(s - g_slots), s->cg_gain);
                }
            } else if (cfg.surround_front_fix && g_spkmode >= 3 && p_chSpeakerMix) {
                if (!is3d && nch <= 2) {
                    p_chSpeakerMix(*ch_out, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
                }
                if (InterlockedIncrement(&g_play_logs) <= 30)
                    logf_("[playSound] %s nch=%d mode=0x%08x%s", is3d ? "3D" : "2D", nch, cm, is3d ? "" : " -> front-only");
            }
        }
    }
    return r;
}

static int __stdcall setspeakermix_hook(void *ch, float fl, float fr, float c, float lfe, float bl, float br, float sl, float sr)
{
    if (cfg.surround_front_fix && g_spkmode >= 3 && p_chGetMode) {
        unsigned cm = 0;
        if (p_chGetMode(ch, &cm) == 0 && !(cm & 0x10)) {
            /* 2D sound: never allow fmod_event.dll to bleed it into rear/side speakers */
            bl = 0.0f; br = 0.0f; sl = 0.0f; sr = 0.0f;
        }
    }
    return o_setSpeakerMix(ch, fl, fr, c, lfe, bl, br, sl, sr);
}

static int __stdcall set3dpanlevel_hook(void *ch, float lvl)
{
    if ((cfg.hrtf_on || g_atmos_on) && g_pool_ready) {
        SpatialSlot *s = pool_find(ch);
        if (s) {
            s->pan_level = clampf(lvl, 0.0f, 1.0f);
            return o_set3DPanLevel(ch, 0.0f);
        }
    }
    int r = o_set3DPanLevel(ch, lvl);
    if (r == 0 && lvl < 1.0f && cfg.surround_front_fix && g_spkmode >= 3 && p_chSpeakerMix) {
        p_chSpeakerMix(ch, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    return r;
}

static int __stdcall init_hook(void *sys, int maxch, unsigned flags, void *extra)
{
    int r;
    int adv[64];
    HMODULE fm = GetModuleHandleW(L"fmodex.dll");
    SetI_t ssm = fm ? (SetI_t)GetProcAddress(fm, "?setSpeakerMode@System@FMOD@@QAG?AW4FMOD_RESULT@@W4FMOD_SPEAKERMODE@@@Z") : NULL;
    GetI_t gsm = fm ? (GetI_t)GetProcAddress(fm, "?getSpeakerMode@System@FMOD@@QAG?AW4FMOD_RESULT@@PAW4FMOD_SPEAKERMODE@@@Z") : NULL;

    if (cfg.min_channels > maxch) maxch = cfg.min_channels;
    logf_("FMOD System::init(maxchannels=%d, flags=0x%x)", maxch, flags);

    /* Bump real software voices (default is only 64!) and codec decoders to prevent voice cutouts */
    if (p_setSoftwareChannels) {
        r = p_setSoftwareChannels(sys, cfg.min_channels > 128 ? cfg.min_channels : 256);
        logf_("[ok] setSoftwareChannels(%d) -> %d", cfg.min_channels > 128 ? cfg.min_channels : 256, r);
    }
    if (p_getAdvanced && p_setAdvanced) {
        memset(adv, 0, sizeof adv);
        adv[0] = 96; /* sizeof(FMOD_ADVANCEDSETTINGS) in FMOD Ex 4.44 */
        if (p_getAdvanced(sys, adv) == 0) {
            if (adv[1] < 128) adv[1] = 128; /* maxMPEGcodecs */
            if (adv[2] < 128) adv[2] = 128; /* maxADPCMcodecs */
            if (adv[5] < 128) adv[5] = 128; /* maxVORBIScodecs */
            r = p_setAdvanced(sys, adv);
            logf_("[ok] setAdvancedSettings(codecs=128) -> %d", r);
        }
    }

    if (cfg.spatial_atmos && ssm) {
        r = ssm(sys, 6); /* FMOD_SPEAKERMODE_7POINT1 */
        logf_("[ok] SpatialAtmos=1: setSpeakerMode(7.1) -> %d", r);
    } else if (cfg.hrtf_on && ssm) {
        r = ssm(sys, 2); /* FMOD_SPEAKERMODE_STEREO */
        logf_("[ok] HRTF=1: setSpeakerMode(Stereo) -> %d", r);
    }

    r = o_init(sys, maxch, flags, extra);
    logf_("FMOD System::init result=%d", r);
    if (r == 0) {
        int rate = 0, d1 = 0, d2 = 0, d3 = 0, d4 = 0, d5 = 0, sm = -1;
        if (p_getSoftwareFormat && p_getSoftwareFormat(sys, &rate, &d1, &d2, &d3, &d4, &d5) == 0 && rate > 8000)
            g_rate = rate;
        if (gsm) gsm(sys, &sm);
        g_spkmode = sm;
        logf_("FMOD active: rate=%d Hz, speakermode=%d, out_ch=%d", g_rate, g_spkmode, d2);

        if (cfg.spatial_atmos) {
            if (atmos_start(g_rate, logf_)) {
                void *master = NULL, *bed_dsp = NULL, *conn = NULL;
                if (p_getMasterCG && p_getMasterCG(sys, &master) == 0 && master &&
                    p_createDSP && p_createDSP(sys, &g_atmos_bed_desc, &bed_dsp) == 0 && bed_dsp &&
                    p_cgAddDSP && p_cgAddDSP(master, bed_dsp, &conn) == 0) {
                    logf_("[ok] [SpatialAtmos] Master 7.1 bed tap connected");
                    g_atmos_on = 1;
                    pool_init(sys);
                } else {
                    logf_("[SpatialAtmos] Master tap unavailable; retaining native FMOD");
                    atmos_stop();
                }
            }
        } else if (cfg.hrtf_on) {
            pool_init(sys);
        }
    }
    return r;
}

/* ------------------------------------------- fmod_event.dll BioShock 2 hooks */
static FmodReverbProps g_last_reverb;
static int g_have_reverb;
static void *g_reverb_owner;

static int __stdcall ev_setreverb_hook(void *evsys, const FmodReverbProps *props)
{
    if (cfg.reverb_fix && props) {
        /* Only cache strictly valid millibel Room values [-9999 .. 0] */
        if (g_reverb_owner != evsys) {
            g_have_reverb = 0;
            g_reverb_owner = evsys;
        }
        if (props->Room > -9999 && props->Room <= 0 && props->DecayTime > 0.05f && props->DecayTime < 20.0f) {
            g_last_reverb = *props;
            g_have_reverb = 1;
            if (InterlockedIncrement(&g_rev_logs) <= 20)
                logf_("[ReverbFix] cached room reverb (Env=%d Room=%d Decay=%.2fs)", props->Environment, props->Room, props->DecayTime);
        } else if (props->Room == -10000 && g_have_reverb && props->Environment == g_last_reverb.Environment) {
            if (InterlockedIncrement(&g_rev_logs) <= 20)
                logf_("[ReverbFix] blocked reverb wipe; restoring Env=%d Room=%d", g_last_reverb.Environment, g_last_reverb.Room);
            return o_evSetReverb(evsys, &g_last_reverb);
        }
    }
    return o_evSetReverb(evsys, props);
}

static int __stdcall cat_setvol_hook(void *cat, float vol)
{
    if (cfg.weapon_boost != 1.0f && p_catGetInfo) {
        int idx = 0;
        char *name = NULL;
        if (p_catGetInfo(cat, &idx, &name) == 0 && name) {
            /* Match parent "Weapons" category only so ALL weapons (Drill, Rivet Gun, Shotgun,
               Machine Gun, Speargun, Launcher) get the same boost without double-boosting */
            int is_wpn = (_stricmp(name, "Weapons") == 0);
            if (InterlockedIncrement(&g_cat_logs) <= 60)
                logf_("[Category] \"%s\" vol=%.3f%s", name, vol, is_wpn ? " (WEAPON BOOST)" : "");
            if (is_wpn) {
                vol = clampf(vol * cfg.weapon_boost, 0.0f, 2.0f);
            }
        }
    }
    return o_catSetVol(cat, vol);
}

/* ------------------------------------------- x86 trampoline helper */
static void *hook_fn(HMODULE m, const char *name, const char *label, void *detour, const unsigned char *expect, int nbytes)
{
    unsigned char *p = (unsigned char *)GetProcAddress(m, name), *t;
    DWORD old;
    if (!p) { logf_("WARN: %s not found", label); return NULL; }
    if (memcmp(p, expect, (size_t)nbytes) != 0) {
        logf_("WARN: %s unexpected prologue %02x %02x %02x %02x %02x %02x", label, p[0], p[1], p[2], p[3], p[4], p[5]);
        return NULL;
    }
    t = (unsigned char *)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return NULL;
    memcpy(t, p, (size_t)nbytes);
    t[nbytes] = 0xE9;
    *(int *)(t + nbytes + 1) = (int)((p + nbytes) - (t + nbytes + 5));
    FlushInstructionCache(GetCurrentProcess(), t, 16);

    if (!VirtualProtect(p, (size_t)nbytes, PAGE_EXECUTE_READWRITE, &old)) { VirtualFree(t, 0, MEM_RELEASE); return NULL; }
    p[0] = 0xE9;
    *(int *)(p + 1) = (int)((const unsigned char *)detour - (p + 5));
    if (nbytes > 5) memset(p + 5, 0x90, (size_t)(nbytes - 5));
    VirtualProtect(p, (size_t)nbytes, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, (size_t)nbytes);
    logf_("[ok] hook %s", label);
    return t;
}

static void install_hooks(void)
{
    static const unsigned char PRO6[6] = { 0x55, 0x8B, 0xEC, 0x8B, 0x4D, 0x08 };
    static const unsigned char PRO5_CAT[5] = { 0x55, 0x8B, 0xEC, 0xD9, 0xE8 };
    HMODULE fm = GetModuleHandleW(L"fmodex.dll");
    HMODULE fe = GetModuleHandleW(L"fmod_event.dll");

    if (fm) {
        p_getSoftwareFormat = (SysFmt_t)GetProcAddress(fm, "?getSoftwareFormat@System@FMOD@@QAG?AW4FMOD_RESULT@@PAHPAW4FMOD_SOUND_FORMAT@@00PAW4FMOD_DSP_RESAMPLER@@0@Z");
        p_setSoftwareChannels = (SetI_t)GetProcAddress(fm, "?setSoftwareChannels@System@FMOD@@QAG?AW4FMOD_RESULT@@H@Z");
        p_getAdvanced = (ObjPtr_t)GetProcAddress(fm, "?getAdvancedSettings@System@FMOD@@QAG?AW4FMOD_RESULT@@PAUFMOD_ADVANCEDSETTINGS@@@Z");
        p_setAdvanced = (ObjPtr_t)GetProcAddress(fm, "?setAdvancedSettings@System@FMOD@@QAG?AW4FMOD_RESULT@@PAUFMOD_ADVANCEDSETTINGS@@@Z");
        p_createDSP = (ObjPtr2_t)GetProcAddress(fm, "?createDSP@System@FMOD@@QAG?AW4FMOD_RESULT@@PAUFMOD_DSP_DESCRIPTION@@PAPAVDSP@2@@Z");
        p_cgAddDSP = (ObjPtr2_t)GetProcAddress(fm, "?addDSP@ChannelGroup@FMOD@@QAG?AW4FMOD_RESULT@@PAVDSP@2@PAPAVDSPConnection@2@@Z");
        p_createCG = (ObjPtr2_t)GetProcAddress(fm, "?createChannelGroup@System@FMOD@@QAG?AW4FMOD_RESULT@@PBDPAPAVChannelGroup@2@@Z");
        p_cgAddGroup = (ObjPtr_t)GetProcAddress(fm, "?addGroup@ChannelGroup@FMOD@@QAG?AW4FMOD_RESULT@@PAV12@@Z");
        p_getMasterCG = (ObjPtr_t)GetProcAddress(fm, "?getMasterChannelGroup@System@FMOD@@QAG?AW4FMOD_RESULT@@PAPAVChannelGroup@2@@Z");
        p_getCurrentSound = (ObjPtr_t)GetProcAddress(fm, "?getCurrentSound@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PAPAVSound@2@@Z");
        p_chGetCG = (ObjPtr_t)GetProcAddress(fm, "?getChannelGroup@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PAPAVChannelGroup@2@@Z");
        p_cgGetParent = (ObjPtr_t)GetProcAddress(fm, "?getParentGroup@ChannelGroup@FMOD@@QAG?AW4FMOD_RESULT@@PAPAV12@@Z");
        p_cgGetVol = (CGGetVol_t)GetProcAddress(fm, "?getVolume@ChannelGroup@FMOD@@QAG?AW4FMOD_RESULT@@PAM@Z");
        p_chGetMode = (SndMode_t)GetProcAddress(fm, "?getMode@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PAI@Z");
        p_sndGetFormat = (SndFmt_t)GetProcAddress(fm, "?getFormat@Sound@FMOD@@QAG?AW4FMOD_RESULT@@PAW4FMOD_SOUND_TYPE@@PAW4FMOD_SOUND_FORMAT@@PAH2@Z");
        p_chSpeakerMix = (ChMix_t)GetProcAddress(fm, "?setSpeakerMix@Channel@FMOD@@QAG?AW4FMOD_RESULT@@MMMMMMMM@Z");
        p_chIsPlaying = (ChPlayQ_t)GetProcAddress(fm, "?isPlaying@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PA_N@Z");
        p_chGetPaused = (ChPlayQ_t)GetProcAddress(fm, "?getPaused@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PA_N@Z");

        o_init = (SysInit_t)hook_fn(fm, "?init@System@FMOD@@QAG?AW4FMOD_RESULT@@HIPAX@Z", "fmodex::System::init", (void *)init_hook, PRO6, 6);
        o_set3DPanLevel = (ChPl_t)hook_fn(fm, "?set3DPanLevel@Channel@FMOD@@QAG?AW4FMOD_RESULT@@M@Z", "fmodex::Channel::set3DPanLevel", (void *)set3dpanlevel_hook, PRO6, 6);
        if (cfg.surround_front_fix || cfg.hrtf_on || cfg.spatial_atmos) {
            o_set3DListener = (SysListen_t)hook_fn(fm, "?set3DListenerAttributes@System@FMOD@@QAG?AW4FMOD_RESULT@@HPBUFMOD_VECTOR@@000@Z", "fmodex::System::set3DListenerAttributes", (void *)listener_hook, PRO6, 6);
            o_set3DAttr = (Ch3DAttr_t)hook_fn(fm, "?set3DAttributes@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PBUFMOD_VECTOR@@0@Z", "fmodex::Channel::set3DAttributes", (void *)set3dattr_hook, PRO6, 6);
            o_playSound = (SysPlay_t)hook_fn(fm, "?playSound@System@FMOD@@QAG?AW4FMOD_RESULT@@W4FMOD_CHANNELINDEX@@PAVSound@2@_NPAPAVChannel@2@@Z", "fmodex::System::playSound", (void *)playsound_hook, PRO6, 6);
            o_setSpeakerMix = (ChMix_t)hook_fn(fm, "?setSpeakerMix@Channel@FMOD@@QAG?AW4FMOD_RESULT@@MMMMMMMM@Z", "fmodex::Channel::setSpeakerMix (2D rear-clamp)", (void *)setspeakermix_hook, PRO6, 6);
        }
        if (cfg.hrtf_on || cfg.spatial_atmos) {
            o_setChannelGroup = (ChSetCG_t)hook_fn(fm, "?setChannelGroup@Channel@FMOD@@QAG?AW4FMOD_RESULT@@PAVChannelGroup@2@@Z", "fmodex::Channel::setChannelGroup", (void *)setcg_hook, PRO6, 6);
            o_chSetMode = (ChSetMode_t)hook_fn(fm, "?setMode@Channel@FMOD@@QAG?AW4FMOD_RESULT@@I@Z", "fmodex::Channel::setMode (3D capture)", (void *)setmode_hook, PRO6, 6);
        }
    } else {
        logf_("ERROR: fmodex.dll not loaded");
    }

    if (fe) {
        if (cfg.reverb_fix) {
            o_evSetReverb = (EvSetRev_t)hook_fn(fe, "?setReverbProperties@EventSystem@FMOD@@QAG?AW4FMOD_RESULT@@PBUFMOD_REVERB_PROPERTIES@@@Z",
                                                "fmod_event::EventSystem::setReverbProperties (ReverbFix)", (void *)ev_setreverb_hook, PRO6, 6);
        }
        if (cfg.weapon_boost != 1.0f) {
            p_catGetInfo = (CatGetInfo_t)GetProcAddress(fe, "?getInfo@EventCategoryI@FMOD@@UAG?AW4FMOD_RESULT@@PAHPAPAD@Z");
            o_catSetVol = (CatSetVol_t)hook_fn(fe, "?setVolume@EventCategoryI@FMOD@@UAG?AW4FMOD_RESULT@@M@Z",
                                               "fmod_event::EventCategoryI::setVolume (WeaponBoost)", (void *)cat_setvol_hook, PRO5_CAT, 5);
        }
    } else {
        logf_("WARN: fmod_event.dll not loaded");
    }
}

/* ------------------------------------------- DirectSound proxy exports */
static HMODULE g_real_dsound;

static FARPROC real_proc(const char *name)
{
    if (!g_real_dsound) {
        wchar_t p[MAX_PATH];
        GetSystemDirectoryW(p, MAX_PATH);
        wcscat(p, L"\\dsound.dll");
        g_real_dsound = LoadLibraryW(p);
    }
    return g_real_dsound ? GetProcAddress(g_real_dsound, name) : NULL;
}

typedef HRESULT (WINAPI *P3_t)(void *, void *, void *);
typedef HRESULT (WINAPI *P2_t)(void *, void *);
#define FWD3(name) __declspec(dllexport) HRESULT WINAPI name(void *a, void *b, void *c) \
    { P3_t f = (P3_t)real_proc(#name); return f ? f(a, b, c) : E_FAIL; }
#define FWD2(name) __declspec(dllexport) HRESULT WINAPI name(void *a, void *b) \
    { P2_t f = (P2_t)real_proc(#name); return f ? f(a, b) : E_FAIL; }

FWD3(DirectSoundCreate)
FWD2(DirectSoundEnumerateA)
FWD2(DirectSoundEnumerateW)
FWD3(DirectSoundCaptureCreate)
FWD2(DirectSoundCaptureEnumerateA)
FWD2(DirectSoundCaptureEnumerateW)
FWD2(GetDeviceID)
FWD3(DirectSoundCreate8)
FWD3(DirectSoundCaptureCreate8)

HRESULT WINAPI DllGetClassObject(REFCLSID c, REFIID r, LPVOID *o)
{
    typedef HRESULT (WINAPI *F)(REFCLSID, REFIID, LPVOID *);
    F f = (F)real_proc("DllGetClassObject");
    return f ? f(c, r, o) : E_FAIL;
}

HRESULT WINAPI DllCanUnloadNow(void) { return S_FALSE; }

__declspec(dllexport) HRESULT WINAPI DirectSoundFullDuplexCreate(void *a, void *b, void *c, void *d, void *e, DWORD f_, void *g, void *h, void *i, void *j, void *k)
{
    typedef HRESULT (WINAPI *F)(void *, void *, void *, void *, void *, DWORD, void *, void *, void *, void *, void *);
    F f = (F)real_proc("DirectSoundFullDuplexCreate");
    return f ? f(a, b, c, d, e, f_, g, h, i, j, k) : E_FAIL;
}

__declspec(dllexport) const char *Bioshock2AudioFixVersion(void) { return B2AF_VERSION; }

static DWORD WINAPI hook_wait_thread(LPVOID unused)
{
    int i;
    (void)unused;
    for (i = 0; i < 600 && (!GetModuleHandleW(L"fmodex.dll") || !GetModuleHandleW(L"fmod_event.dll")); i++)
        Sleep(25);
    install_hooks();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID r)
{
    (void)r;
    if (reason == DLL_PROCESS_ATTACH) {
        wchar_t *s;
        DisableThreadLibraryCalls(h);
        InitializeCriticalSection(&g_pool_cs);
        GetModuleFileNameW(NULL, g_dir, MAX_PATH);
        s = wcsrchr(g_dir, L'\\');
        if (s) s[1] = 0; else g_dir[0] = 0;
        load_config();
        if (cfg.log_file) {
            open_log();
            logf_("BioShock 2 Remastered Audio Fix " B2AF_VERSION " (dsound.dll) loaded");
            logf_("config: SurroundFrontFix=%d SpatialAtmos=%d HRTF=%d ReverbFix=%d WeaponBoost=%.2f MinChannels=%d",
                  cfg.surround_front_fix, cfg.spatial_atmos, cfg.hrtf_on, cfg.reverb_fix, cfg.weapon_boost, cfg.min_channels);
        }
        if (GetModuleHandleW(L"fmodex.dll") && GetModuleHandleW(L"fmod_event.dll")) {
            install_hooks();
        } else {
            HANDLE th = CreateThread(NULL, 0, hook_wait_thread, NULL, 0, NULL);
            if (th) CloseHandle(th);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        atmos_stop();
    }
    return TRUE;
}
