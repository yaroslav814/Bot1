// bot_aim_multiplayer.cpp
// Metamod plugin for Counter-Strike 1.6 (Windows x86).
// Port of the supplied AMX Mod X / Pawn source.
// Build against matching HLSDK + Metamod SDK headers/libraries.

#define NOMINMAX
#include <cmath>
#include <cstring>
#include <cstdio>
#include <algorithm>
#include <extdll.h>
#include <meta_api.h>
#include <in_buttons.h>
#undef min
#undef max

#ifndef SVC_TEMPENTITY
#define SVC_TEMPENTITY 23
#endif
#define CS_OFFSET_TEAM 114  // m_iTeam, CS 1.6 Windows

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

plugin_info_t Plugin_info = {
    META_INTERFACE_VERSION,
    "Bot Trainer",
    "3.0-cpp",
    "2026-12-13",
    "local",
    "OpenAI",
    "BotTrainer",
    PT_STARTUP,
    PT_ANYTIME
};

enginefuncs_t g_engfuncs;
globalvars_t* gpGlobals = nullptr;
mutil_funcs_t* gpMetaUtilFuncs = nullptr;
meta_globals_t* gpMetaGlobals = nullptr;
static META_FUNCTIONS g_MetaFunctions{};

#define MAX_CLIENTS 32
#define TASK_BIND 5800
#define MAX_DRAW 17
#define DRAW_INTERVAL 0.025f
#define FRAMES_ALIVE 4
#define BEAM_BUDGET 120
#define MIN_LINES 2

static bool g_aim[MAX_CLIENTS + 1]{};
static bool g_wh[MAX_CLIENTS + 1]{};
static float g_next[MAX_CLIENTS + 1]{};
static float g_next_text[MAX_CLIENTS + 1]{};
static int g_beam = 0;

static const float JOINTS[11][3] = {
    {0,0,22}, {0,0,34}, {0,0,-2}, {-12,0,10}, {-6,13,12},
    {12,0,10}, {6,13,12}, {-6,3,-19}, {-8,0,-35}, {6,3,-19}, {8,0,-35}
};
static const int BONES[10][2] = {
    {0,1}, {0,2}, {0,3}, {0,5}, {2,7}, {2,9}, {7,8}, {9,10}, {3,4}, {5,6}
};

static inline bool ValidIndex(int id) {
    return id >= 1 && id <= MAX_CLIENTS;
}

static bool IsConnected(edict_t* e) {
    return e && !e->free && (e->v.flags & FL_CLIENT) != 0;
}
static bool IsAlive(edict_t* e) {
    return IsConnected(e) && e->v.deadflag == DEAD_NO && e->v.health > 0.0f;
}
static bool IsBot(edict_t* e) {
    if (!IsConnected(e)) return false;
    // GoldSrc marks fake clients with FL_FAKECLIENT.
    return (e->v.flags & FL_FAKECLIENT) != 0;
}
static int EntIndex(edict_t* e) {
    return e ? g_engfuncs.pfnIndexOfEdict(e) : 0;
}
static edict_t* PlayerByIndex(int id) {
    if (!gpGlobals || id < 1 || id > gpGlobals->maxClients) return nullptr;
    return g_engfuncs.pfnPEntityOfEntIndex(id);
}
static int TeamOf(edict_t* e) {
    if (!e || !e->pvPrivateData) return 0;
    // CS keeps the team (1=T, 2=CT) in private data; pev->team is not reliable.
    return static_cast<int*>(e->pvPrivateData)[CS_OFFSET_TEAM];
}
static void VecCopy(const float* src, float* dst) {
    dst[0] = src[0]; dst[1] = src[1]; dst[2] = src[2];
}
static float VecDistance(const float* a, const float* b) {
    const float x=a[0]-b[0], y=a[1]-b[1], z=a[2]-b[2];
    return std::sqrt(x*x+y*y+z*z);
}
static void GetEyes(edict_t* e, float out[3]) {
    out[0] = e->v.origin.x + e->v.view_ofs.x;
    out[1] = e->v.origin.y + e->v.view_ofs.y;
    out[2] = e->v.origin.z + e->v.view_ofs.z;
}
static float WallFraction(edict_t* viewer, const float start[3], const float end[3]) {
    TraceResult tr{};
    Vector vStart(start[0], start[1], start[2]);
    Vector vEnd(end[0], end[1], end[2]);
    g_engfuncs.pfnTraceLine(vStart, vEnd, 1 /* ignore_monsters */, viewer, &tr);
    return tr.flFraction;
}
static void ShowStatus(edict_t* player, const char* name, bool on) {
    if (!player) return;
    char message[96];
    std::snprintf(message, sizeof(message), "%s %s", name, on ? "ON" : "OFF");
    g_engfuncs.pfnClientPrintf(player, print_center, message);
}
static void SendBind(edict_t* player, const char* key, const char* command) {
    if (!player) return;
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "bind %s %s", key, command);
    g_engfuncs.pfnClientCommand(player, "%s\n", buffer);
}
static void DrawBeam(edict_t* viewer, const float a[3], const float b[3],
                     int width, int r, int g, int bl) {
    if (!viewer || !g_beam) return;
    g_engfuncs.pfnMessageBegin(MSG_ONE_UNRELIABLE, SVC_TEMPENTITY, nullptr, viewer);
    g_engfuncs.pfnWriteByte(TE_BEAMPOINTS);
    g_engfuncs.pfnWriteCoord(a[0]); g_engfuncs.pfnWriteCoord(a[1]); g_engfuncs.pfnWriteCoord(a[2]);
    g_engfuncs.pfnWriteCoord(b[0]); g_engfuncs.pfnWriteCoord(b[1]); g_engfuncs.pfnWriteCoord(b[2]);
    g_engfuncs.pfnWriteShort(g_beam);
    g_engfuncs.pfnWriteByte(0);   // start frame
    g_engfuncs.pfnWriteByte(0);   // frame rate
    g_engfuncs.pfnWriteByte(1);   // life
    g_engfuncs.pfnWriteByte(width);
    g_engfuncs.pfnWriteByte(0);   // noise
    g_engfuncs.pfnWriteByte(r); g_engfuncs.pfnWriteByte(g); g_engfuncs.pfnWriteByte(bl);
    g_engfuncs.pfnWriteByte(200); // brightness
    g_engfuncs.pfnWriteByte(0);   // speed
    g_engfuncs.pfnMessageEnd();
}
static void DrawSkeleton(edict_t* viewer, edict_t* target, const float eyes[3],
                         float dist, int lines) {
    float origin[3] = {target->v.origin.x, target->v.origin.y, target->v.origin.z};
    const float yaw = target->v.angles.y * static_cast<float>(M_PI / 180.0);
    const float sn = std::sin(yaw), cs = std::cos(yaw);
    const float height = (target->v.flags & FL_DUCKING) ? 0.5f : 1.0f;
    float pts[11][3]{};

    for (int i=0; i<11; ++i) {
        pts[i][0] = origin[0] + JOINTS[i][0]*sn + JOINTS[i][1]*cs;
        pts[i][1] = origin[1] - JOINTS[i][0]*cs + JOINTS[i][1]*sn;
        pts[i][2] = origin[2] + JOINTS[i][2]*height;
    }

    float fraction = WallFraction(viewer, eyes, origin);
    const int check[3] = {1,8,10};
    for (int k=0; k<3; ++k) {
        const float f = WallFraction(viewer, eyes, pts[check[k]]);
        if (f < fraction) fraction = f;
    }
    const bool visible = fraction >= 1.0f;
    float d = visible ? dist - 25.0f : dist*fraction - 8.0f;
    if (d < 6.0f) d = 6.0f;
    const float scale = d / dist;
    for (int i=0; i<11; ++i)
        for (int a=0; a<3; ++a)
            pts[i][a] = eyes[a] + (pts[i][a]-eyes[a])*scale;

    int red=0, green=0, blue=0;
    if (visible) green=255;
    else if (dist < 394.0f) red=255;
    else if (dist < 985.0f) { red=255; green=220; }
    else { green=120; blue=255; }

    int width = static_cast<int>(d*0.02f);
    width = std::max(1, std::min(15, width));
    for (int i=0; i<lines && i<10; ++i) {
        const int a=BONES[i][0], b=BONES[i][1];
        DrawBeam(viewer, pts[a], pts[b], i==0 ? width*3 : width, red, green, blue);
    }
}

static void Hook_ClientCommand(edict_t* player) {
    SET_META_RESULT(MRES_IGNORED);
    if (!IsConnected(player)) return;
    const int id = EntIndex(player);
    if (!ValidIndex(id)) return;
    const char* cmd = g_engfuncs.pfnCmd_Argv(0);
    if (!cmd) return;
    if (std::strcmp(cmd, "bot_aim_toggle") == 0) {
        g_aim[id] = !g_aim[id];
        ShowStatus(player, "Aimbot", g_aim[id]);
        RETURN_META(MRES_SUPERCEDE);
    }
    if (std::strcmp(cmd, "bot_wh_toggle") == 0) {
        g_wh[id] = !g_wh[id];
        ShowStatus(player, "Wallhack", g_wh[id]);
        RETURN_META(MRES_SUPERCEDE);
    }
}

static void Hook_PlayerPreThink(edict_t* player) {
    const int id=EntIndex(player);
    if (!ValidIndex(id) || !g_aim[id] || !IsAlive(player) || IsBot(player)) return;
    if (!(player->v.button & IN_ATTACK)) return;

    float eyes[3]; GetEyes(player, eyes);
    float best=999999.0f, aim[3]{};
    bool found=false;
    for (int i=1; i<=gpGlobals->maxClients; ++i) {
        edict_t* target=PlayerByIndex(i);
        if (!IsAlive(target) || TeamOf(target)==TeamOf(player)) continue;
        float head[3]; GetEyes(target, head);
        if (WallFraction(player, eyes, head) < 1.0f) continue;
        const float dist=VecDistance(eyes, head);
        if (dist < best) {
            best=dist; found=true;
            aim[0]=head[0]-eyes[0]; aim[1]=head[1]-eyes[1]; aim[2]=head[2]-eyes[2];
        }
    }
    if (!found) return;

    Vector vAim(aim[0], aim[1], aim[2]);
    Vector angles;
    g_engfuncs.pfnVecToAngles(vAim, angles);
    if (angles.x > 180.0f) angles.x -= 360.0f;
    angles.x = -angles.x;
    angles.z = 0.0f;
    angles.x -= player->v.punchangle.x;
    angles.y -= player->v.punchangle.y;
    player->v.angles = angles;
    player->v.v_angle = angles;
    player->v.fixangle = 1;
}

static void Hook_PlayerPostThink(edict_t* player) {
    const int id=EntIndex(player);
    if (!ValidIndex(id) || !g_wh[id] || !IsAlive(player) || IsBot(player)) return;
    const float now=gpGlobals->time;
    if (now < g_next[id] && g_next[id]-now < 1.0f) return;
    g_next[id]=now+DRAW_INTERVAL;

    float eyes[3]; GetEyes(player, eyes);
    struct Candidate { edict_t* ent; float dist; } candidates[MAX_CLIENTS];
    int count=0;
    for (int i=1; i<=gpGlobals->maxClients; ++i) {
        edict_t* target=PlayerByIndex(i);
        if (!IsAlive(target) || TeamOf(target)==TeamOf(player)) continue;
        float origin[3]={target->v.origin.x,target->v.origin.y,target->v.origin.z};
        candidates[count++]={target,VecDistance(eyes,origin)};
    }
    std::sort(candidates, candidates+count, [](const Candidate& a,const Candidate& b){return a.dist<b.dist;});
    const int drawn=std::min(count, MAX_DRAW);
    int lines=drawn>0 ? BEAM_BUDGET/(drawn*FRAMES_ALIVE) : 10;
    lines=std::max(MIN_LINES,std::min(10,lines));
    float nearest=-1.0f;
    for (int k=0;k<drawn;++k) {
        if (k==0) nearest=candidates[k].dist;
        if (candidates[k].dist>40.0f)
            DrawSkeleton(player,candidates[k].ent,eyes,candidates[k].dist,lines);
    }
    if (nearest>0.0f && (now>=g_next_text[id] || g_next_text[id]-now>1.0f)) {
        g_next_text[id]=now+0.5f;
        char msg[96];
        std::snprintf(msg,sizeof(msg),"Nearest enemy: %d m",static_cast<int>(nearest/39.37f+0.5f));
        g_engfuncs.pfnClientPrintf(player,print_center,msg);
    }
}

static int Hook_Spawn(edict_t* ent) {
    // worldspawn spawns once per map, so the sprite is precached on every map
    if (ent && !ent->free && ent->v.classname &&
        std::strcmp(g_engfuncs.pfnSzFromIndex(ent->v.classname), "worldspawn") == 0) {
        g_beam = g_engfuncs.pfnPrecacheModel("sprites/laserbeam.spr");
    }
    RETURN_META_VALUE(MRES_IGNORED, 0);
}
static void Hook_ClientPutInServer(edict_t* player) {
    const int id=EntIndex(player);
    if (!ValidIndex(id)) RETURN_META(MRES_IGNORED);
    g_aim[id]=false; g_wh[id]=false; g_next[id]=0.0f; g_next_text[id]=0.0f;
    // A delayed bind is intentionally omitted here: this Metamod-only port
    // has no AMX task scheduler. Bind commands can be entered in the client console.
    RETURN_META(MRES_IGNORED);
}

static void Hook_PlayerPreThink_Wrapper(edict_t* e) {
    Hook_PlayerPreThink(e);
    RETURN_META(MRES_IGNORED);
}
static void Hook_PlayerPostThink_Wrapper(edict_t* e) {
    Hook_PlayerPostThink(e);
    RETURN_META(MRES_IGNORED);
}

static int GetEntityAPI2(DLL_FUNCTIONS* table, int* version) {
    if (!table || !version) return FALSE;
    if (*version != INTERFACE_VERSION) { *version=INTERFACE_VERSION; return FALSE; }
    std::memset(table,0,sizeof(*table));
    table->pfnSpawn=Hook_Spawn;
    table->pfnClientPutInServer=Hook_ClientPutInServer;
    table->pfnClientCommand=Hook_ClientCommand;
    table->pfnPlayerPreThink=Hook_PlayerPreThink_Wrapper;
    table->pfnPlayerPostThink=Hook_PlayerPostThink_Wrapper;
    return TRUE;
}

C_DLLEXPORT int Meta_Query(char* interfaceVersion, plugin_info_t** pluginInfo, mutil_funcs_t* utilFuncs) {
    if (!interfaceVersion || !pluginInfo || !utilFuncs) return FALSE;
    if (std::strcmp(interfaceVersion, META_INTERFACE_VERSION) != 0) return FALSE;
    *pluginInfo=&Plugin_info;
    gpMetaUtilFuncs=utilFuncs;
    return TRUE;
}
C_DLLEXPORT int Meta_Attach(PLUG_LOADTIME now, META_FUNCTIONS* metaFunctions,
                            meta_globals_t* metaGlobals, gamedll_funcs_t* gameDllFuncs) {
    if (!metaFunctions || !metaGlobals || !gameDllFuncs) return FALSE;
    gpMetaGlobals=metaGlobals;
    std::memset(&g_MetaFunctions,0,sizeof(g_MetaFunctions));
    g_MetaFunctions.pfnGetEntityAPI2=GetEntityAPI2;
    *metaFunctions=g_MetaFunctions;
    return TRUE;
}
C_DLLEXPORT int Meta_Detach(PLUG_LOADTIME now, PL_UNLOAD_REASON reason) {
    return TRUE;
}
C_DLLEXPORT void WINAPI GiveFnptrsToDll(enginefuncs_t* engineFunctions, globalvars_t* globals) {
    if (engineFunctions) g_engfuncs=*engineFunctions;
    gpGlobals=globals;
}
