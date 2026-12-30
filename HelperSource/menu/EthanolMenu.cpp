// Ethanol's menu, the part inside the game. It draws nothing: Ethanol.app shows the menu as a Mac panel over the game,
// and this plugin carries out what is picked there and passes the menu's keys and pad buttons on to it.
//
// Runs on ViceHook (MIT, Ethan Aldrich). How to teleport, spawn, heal and hold features safely is adapted from
// ViceHook's own ViceMenu (menu/menu.cpp, MIT): see ../licenses/VICEHOOK_LICENSE.
//
// The link: a socket on 127.0.0.1 only. Its port and a random word are in link.txt beside this plugin; a client has to
// send the word first. Both sides send one line of text per message.
#include <winsock2.h>
#include <ws2tcpip.h>
#include "sdk/natives.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace {
HMODULE g_module;

// ---- The link ----
std::mutex g_lock;
std::deque<std::string> g_in;
std::atomic<SOCKET> g_client{INVALID_SOCKET};
std::atomic<bool> g_linked{false}, g_hasInput{false};

void send(const std::string& line) {
    const SOCKET s = g_client;
    if (!g_linked || s == INVALID_SOCKET) return;
    const std::string l = line + "\n";
    if (::send(s, l.data(), static_cast<int>(l.size()), 0) != static_cast<int>(l.size())) g_linked = false;
}
void note(const std::string& t) { send("note " + t); }

DWORD WINAPI linkThread(LPVOID) {
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d)) return 0;
    const SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, reinterpret_cast<sockaddr*>(&a), sizeof(a)) || listen(l, 1)) { logLine("Ethanol menu: no socket"); return 0; }
    int n = sizeof(a);
    getsockname(l, reinterpret_cast<sockaddr*>(&a), &n);
    unsigned r[4];
    for (auto& x : r) rand_s(&x);
    char word[40];
    snprintf(word, sizeof(word), "%08x%08x%08x%08x", r[0], r[1], r[2], r[3]);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    if (wchar_t* e = wcsrchr(path, L'\\')) wcscpy(e + 1, L"link.txt");
    if (FILE* f = _wfopen(path, L"wb")) { fprintf(f, "%d %s\n", ntohs(a.sin_port), word); fclose(f); }
    for (;;) {
        const SOCKET c = accept(l, nullptr, nullptr);
        if (c == INVALID_SOCKET) { Sleep(500); continue; }
        BOOL now = TRUE;
        setsockopt(c, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<char*>(&now), sizeof(now));
        DWORD wait = 3000;  // the word has to come at once
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&wait), sizeof(wait));
        DWORD quick = 20;   // a client that doesn't read never holds up the game
        setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<char*>(&quick), sizeof(quick));
        std::string buf;
        char b[1024];
        bool known = false;
        for (;;) {
            const int got = recv(c, b, sizeof(b), 0);
            if (got <= 0) break;
            buf.append(b, got);
            if (buf.size() > 65536) break;
            size_t at;
            bool bad = false;
            while ((at = buf.find('\n')) != std::string::npos) {
                std::string line = buf.substr(0, at);
                buf.erase(0, at + 1);
                if (!known) {
                    if (line != word) { bad = true; break; }
                    known = true;
                    wait = 0;
                    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<char*>(&wait), sizeof(wait));
                    g_client = c;
                    g_linked = true;
                    line = "hello";
                }
                std::lock_guard<std::mutex> k(g_lock);
                g_in.push_back(line);
                g_hasInput = true;
            }
            if (bad) break;
        }
        if (known) {
            g_linked = false;
            g_client = INVALID_SOCKET;
            std::lock_guard<std::mutex> k(g_lock);
            g_in.push_back("bye");
            g_hasInput = true;
        }
        closesocket(c);
    }
}

// ---- What is switched on ----
struct Toggle { const char* id; bool on; };
enum { GOD, NOPOLICE, IGNORED, NORAGDOLL, STAMINA, FASTRUN, SUPERJUMP, INVISIBLE, NOCLIP, AMMO, ONESHOT, EXPLOSIVE, CARGOD, AUTOREPAIR, SEATBELT, FLY,
       AUTODRIVE, FREEZETIME, HOLDWEATHER, NOCOPS, ENTER, TOGGLES };
Toggle T[TOGGLES] = {{"god", false}, {"nopolice", false}, {"ignored", false}, {"noragdoll", false}, {"stamina", false}, {"fastrun", false},
    {"superjump", false}, {"invisible", false}, {"noclip", false}, {"ammo", false}, {"oneshot", false}, {"explosive", false}, {"cargod", false},
    {"autorepair", false}, {"seatbelt", false}, {"fly", false}, {"autodrive", false}, {"freezetime", false}, {"holdweather", false},
    {"nocops", false}, {"enter", true}};
float g_power = 1.f, g_traffic = 1.f, g_people = 1.f;
int g_savedWanted = 5;
// The level asked for, until the game has it. One call sets it, up or down, a moment later; called again before that it
// goes too high. Right after a clear the game can bring the old level back once.
int g_wanted = -1, g_wantedTries;
ULONGLONG g_wantedAt;
std::string g_weather;

Ped me() { return PLAYER::PLAYER_PED_ID(); }
Vehicle car() { return PED::GET_VEHICLE_PED_IS_USING(me(), FALSE); }
Entity mover() { const Vehicle v = car(); return v.valid() ? v : me(); }
Vector3 vec(float x, float y, float z) { Vector3 v; v.x = x; v.y = y; v.z = z; return v; }
Hash joaat(const char* s) {
    uint32_t h = 0;
    for (; *s; s++) { h += static_cast<unsigned char>(*s >= 'A' && *s <= 'Z' ? *s + 32 : *s); h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}
constexpr bool pretended(int) { return false; }
bool down(int vk) { return GetAsyncKeyState(vk) < 0 || pretended(vk); }

// ---- Getting about ----
void put(Entity e, Vector3 p) {
    ENTITY::SET_ENTITY_COORDS(e, p, FALSE, FALSE, FALSE, FALSE, -1.0f);
    const Vector3 at = ENTITY::GET_ENTITY_COORDS(e, FALSE);
    if ((at.x - p.x) * (at.x - p.x) + (at.y - p.y) * (at.y - p.y) < 25.f) return;
    ENTITY::FREEZE_ENTITY_POSITION(e, FALSE);
    ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, p, FALSE, FALSE, FALSE, 0.f);
}
// The natives write through these pointers with aligned stores.
bool ground(Vector3 at, float* z, bool* faulted) {
    alignas(16) float normal[4] = {};
    alignas(16) float found[4] = {std::numeric_limits<float>::quiet_NaN()};
    at.z = 1000.f;
    const bool ok = MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(at, reinterpret_cast<Any>(found), reinterpret_cast<Any>(normal)) != FALSE;
    *faulted = !ok && std::isnan(found[0]);
    if (ok) *z = found[0];
    return ok;
}
bool water(Vector3 at, float* h) {
    alignas(16) uint64_t b[2] = {};
    const BOOL ok = WATER::GET_WATER_HEIGHT_NO_WAVES(at, reinterpret_cast<Any>(b));
    std::memcpy(h, b, sizeof(float));
    return ok != FALSE;
}
// Held above the place until its ground has loaded, then set down and held until it bears.
struct { int phase = 0, faults = 0; Vector3 to; std::string name; ULONGLONG until = 0, loaded = 0; } G;
std::vector<Vector3> g_back;
float above(Vector3 d) { return std::max(150.f, d.z + 50.f); }
void go(Vector3 to, const std::string& name) {
    g_back.push_back(ENTITY::GET_ENTITY_COORDS(mover(), FALSE));
    if (g_back.size() > 20) g_back.erase(g_back.begin());
    G.phase = 1; G.faults = 0; G.to = to; G.name = name; G.until = GetTickCount64() + 8000; G.loaded = 0;
    put(mover(), vec(to.x, to.y, above(to)));
}
// A place someone stood on: straight there, held until the ground bears.
void to(Vector3 p, const std::string& name) {
    const Entity e = mover();
    put(e, p);
    ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
    G.phase = 2; G.until = GetTickCount64() + 8000; G.loaded = 0;
    note(name);
}
void tickGo() {
    if (!G.phase) return;
    const Entity e = mover();
    const ULONGLONG now = GetTickCount64();
    const bool ready = ENTITY::HAS_COLLISION_LOADED_AROUND_ENTITY(e) != FALSE;
    G.loaded = ready ? (G.loaded ? G.loaded : now) : 0;
    const bool settled = G.loaded && now - G.loaded >= 500;
    if (G.phase == 2) {
        STREAMING::REQUEST_COLLISION_AT_COORD(ENTITY::GET_ENTITY_COORDS(e, FALSE));
        if (settled || now > G.until) { ENTITY::FREEZE_ENTITY_POSITION(e, FALSE); G.phase = 0; }
        return;
    }
    const Vector3 d = G.to;
    STREAMING::REQUEST_COLLISION_AT_COORD(vec(d.x, d.y, above(d)));
    float z = 0, w = 0;
    bool faulted = false;
    if (settled && G.faults < 2 && ground(d, &z, &faulted)) {
        if (water(vec(d.x, d.y, 500.f), &w) && w > z + 0.5f) z = w;
        put(e, vec(d.x, d.y, z + 1.f));
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        G.phase = 2; G.until = now + 5000; G.loaded = 0;
        note("At " + G.name);
    } else if (now > G.until) {
        G.phase = 0;
        if (d.z > 1.f) put(e, vec(d.x, d.y, d.z + 1.f));
        else if (water(vec(d.x, d.y, above(d)), &w)) put(e, vec(d.x, d.y, w + 1.f));
        note("At " + G.name + ", its ground was slow to load");
    } else put(e, vec(d.x, d.y, above(d)));
    if (faulted) G.faults++;
}

// ---- Single actions ----
bool needCar(Vehicle& v) { v = car(); if (v.valid()) return true; note("Get in a vehicle first"); return false; }
void repair(Vehicle v) {
    VEHICLE::SET_VEHICLE_FIXED(v);
    VEHICLE::SET_VEHICLE_ENGINE_HEALTH(v, 1000.f);
    VEHICLE::SET_VEHICLE_BODY_HEALTH(v, 1000.f);
    VEHICLE::SET_VEHICLE_PETROL_TANK_HEALTH(v, 1000.f);
    VEHICLE::SET_VEHICLE_DIRT_LEVEL(v, 0.f);
}
void setWeather() { if (!g_weather.empty()) MISC::SET_WEATHER_TYPE(joaat(g_weather.c_str()), TRUE, TRUE, TRUE, 0.f, TRUE, FALSE); }

void act(const std::string& a) {
    Vehicle v;
    if (a == "heal") {
        const Ped p = me();
        ENTITY::SET_ENTITY_HEALTH(p, ENTITY::GET_ENTITY_MAX_HEALTH(p, FALSE), Entity{}, FALSE, FALSE);
        for (int i = 0; i < 6; i++) { const float m = PED::VI_GET_PED_VITAL_MAX(p, i); if (m > 0) PED::VI_SET_PED_VITAL(p, m, i); }
        note("Healed");
    } else if (a == "clearwanted") { g_wanted = -1; PLAYER::CLEAR_PLAYER_WANTED_LEVEL(me()); note("The police have lost you"); }
    else if (a == "cash") note(addStoryCash() ? "Added $250,000" : "The game refused the money");
    else if (a == "launch") { const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(me()); ENTITY::SET_ENTITY_VELOCITY(me(), vec(f.x * 4, f.y * 4, 25.f)); }
    else if (a == "repair") { if (needCar(v)) { repair(v); note("Repaired"); } }
    else if (a == "flip") { if (needCar(v)) ENTITY::SET_ENTITY_ROTATION(v, vec(0, 0, ENTITY::GET_ENTITY_ROTATION(v, 2).z), 2, TRUE); }
    else if (a == "boost") { if (needCar(v)) VEHICLE::SET_VEHICLE_FORWARD_SPEED(v, ENTITY::GET_ENTITY_SPEED(v) + 20.f, FALSE); }
    else if (a == "hop") { if (needCar(v)) { const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(v); const float s = ENTITY::GET_ENTITY_SPEED(v); ENTITY::SET_ENTITY_VELOCITY(v, vec(f.x * s, f.y * s, 9.f)); } }
    else if (a == "nearcar") {
        const Vehicle n = VEHICLE::GET_CLOSEST_VEHICLE(ENTITY::GET_ENTITY_COORDS(me(), FALSE), 50.f, 0, 70);
        if (n.valid()) PED::SET_PED_INTO_VEHICLE(me(), n, -1); else note("No vehicle within 50 m");
    } else if (a == "waypoint") { if (HUD::IS_WAYPOINT_ACTIVE()) go(MAP::_GET_WAYPOINT_COORDS(), "your waypoint"); else note("Set a waypoint on the map first"); }
    else if (a == "drivewaypoint") {
        if (!HUD::IS_WAYPOINT_ACTIVE()) note("Set a waypoint on the map first");
        else if (needCar(v)) { TASK::TASK_VEHICLE_DRIVE_TO_COORD(me(), v, MAP::_GET_WAYPOINT_COORDS(), 25.f, 0, 0, 0, 10.f, -1.f); note("Driving to your waypoint"); }
    } else if (a == "back") {
        if (g_back.empty()) note("You haven't teleported yet");
        else { const Vector3 p = g_back.back(); g_back.pop_back(); to(p, "Back where you were"); }
    } else if (a == "where") {
        const Vector3 p = ENTITY::GET_ENTITY_COORDS(mover(), FALSE);
        char b[96];
        snprintf(b, sizeof(b), "where %.2f %.2f %.2f", p.x, p.y, p.z);
        send(b);
    } else if (a == "cleararea") { MISC::CLEAR_AREA(ENTITY::GET_ENTITY_COORDS(me(), FALSE), 50.f, 0); note("Cleared 50 m around you"); }
    else if (a == "lightning") MISC::FORCE_LIGHTNING_FLASH();
    else if (a == "normalweather") { T[HOLDWEATHER].on = false; g_weather.clear(); MISC::CLEAR_WEATHER_TYPE_PERSIST(); note("The weather changes by itself again"); }
}

// What a switch leaves behind when it goes off, or needs at once when it goes on.
void switched(int i, bool on) {
    const Ped p = me();
    const Vehicle v = car();
    switch (i) {
    case GOD: if (!on) { ENTITY::SET_ENTITY_INVINCIBLE(p, FALSE); ENTITY::SET_ENTITY_CAN_BE_DAMAGED(p, TRUE); } break;
    case NOPOLICE:
        if (on) { const int m = PLAYER::GET_MAX_WANTED_LEVEL(); if (m > 0) g_savedWanted = m; PLAYER::SET_MAX_WANTED_LEVEL(0); }
        else { PLAYER::_SET_DISABLE_PLAYER_WANTED_LEVEL(p, FALSE); PLAYER::SET_MAX_WANTED_LEVEL(g_savedWanted); }
        break;
    case IGNORED: if (!on) { PLAYER::SET_POLICE_IGNORE_PLAYER(p, FALSE); PLAYER::SET_EVERYONE_IGNORE_PLAYER(p, FALSE); } break;
    case NORAGDOLL: if (!on) PED::SET_PED_CAN_RAGDOLL(p, TRUE); break;
    case FASTRUN: if (!on) PED::SET_PED_MOVE_RATE_OVERRIDE(p, 1.f); break;
    case INVISIBLE: if (!on) ENTITY::SET_ENTITY_VISIBLE(p, TRUE); break;
    case NOCLIP: if (!on) { const Entity e = mover(); ENTITY::FREEZE_ENTITY_POSITION(e, FALSE); ENTITY::SET_ENTITY_COLLISION(e, TRUE, TRUE, FALSE); } break;
    case AMMO: if (!on) WEAPON::SET_PED_INFINITE_AMMO_CLIP(p, FALSE); break;
    case CARGOD: if (!on && v.valid()) { ENTITY::SET_ENTITY_INVINCIBLE(v, FALSE); VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(v, TRUE); VEHICLE::SET_VEHICLE_TYRES_CAN_BURST(v, TRUE); } break;
    case SEATBELT: if (!on) PED::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(p, 0); break;
    case AUTODRIVE:
        if (!on) TASK::CLEAR_PED_TASKS(p, TRUE, FALSE);
        else if (!v.valid()) { T[AUTODRIVE].on = false; note("Get in a vehicle first"); }
        else { TASK::TASK_VEHICLE_DRIVE_WANDER(p, v, 20.f, 786603, FALSE); TASK::SET_DRIVE_TASK_CRUISE_SPEED(p, 20.f); }
        break;
    case FREEZETIME: CLOCK::PAUSE_CLOCK(on, FALSE); break;
    case HOLDWEATHER: if (!on) MISC::CLEAR_WEATHER_TYPE_PERSIST(); break;
    case NOCOPS: if (!on) PED::SET_CREATE_RANDOM_COPS(TRUE); break;
    }
}

Vehicle g_flying;
bool g_jumped;
ULONGLONG g_slow;
// Where the player looks from and the angles they look at.
Vector3 gaze() {
    return CAM::GET_GAMEPLAY_CAM_ROT(2);
}
Vector3 eye() {
    return CAM::GET_GAMEPLAY_CAM_COORD();
}
Vector3 camera() {
    const Vector3 r = gaze();
    const float a = r.x, b = r.z;  // this game counts angles in radians
    return vec(-std::sin(b) * std::cos(a), std::cos(b) * std::cos(a), std::sin(a));
}
bool g_open, g_typing;
#include "Dance.h"
#include "Fun.h"
#include "Sandbox.h"
void hold() {
    const Ped p = me();
    if (!p.valid()) { g_quiet = 0; return; }
    tickGo();
    settled();  // counts from here
    tickDance();
    tickFun();
    if (settled()) tickSandbox(); else g_quiet = 0;
    if (T[FASTRUN].on) PED::SET_PED_MOVE_RATE_OVERRIDE(p, 1.5f);
    if (T[NOCLIP].on) {
        const Entity e = mover();
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        ENTITY::SET_ENTITY_COLLISION(e, FALSE, FALSE, FALSE);
        const float s = (down(VK_SHIFT) ? 60.f : 15.f) * MISC::GET_FRAME_TIME();
        const float f = (down('W') ? 1.f : 0.f) - (down('S') ? 1.f : 0.f), u = (down(VK_SPACE) ? 1.f : 0.f) - (down(VK_CONTROL) ? 1.f : 0.f);
        if (f != 0 || u != 0) {
            const Vector3 at = ENTITY::GET_ENTITY_COORDS(e, FALSE), d = camera();
            put(e, vec(at.x + d.x * f * s, at.y + d.y * f * s, at.z + d.z * f * s + u * s));
        }
    }
    if (g_traffic != 1.f) {
        VEHICLE::SET_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(g_traffic);
        VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(g_traffic);
        VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME(g_traffic);
    }
    if (g_people != 1.f) {
        PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME(g_people);
        PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME(g_people);
    }
    if (T[NOPOLICE].on) { g_wanted = -1; PLAYER::CLEAR_PLAYER_WANTED_LEVEL(p); PLAYER::_SET_DISABLE_PLAYER_WANTED_LEVEL(p, TRUE); }
    if (T[SUPERJUMP].on) {
        const bool j = PED::IS_PED_JUMPING(p) != FALSE;
        if (j && !g_jumped) { const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(p); ENTITY::SET_ENTITY_VELOCITY(p, vec(f.x * 8, f.y * 8, 16.f)); }
        g_jumped = j;
    }
    if ((T[ONESHOT].on || T[EXPLOSIVE].on) && PED::IS_PED_SHOOTING(p)) {
        alignas(16) Entity t;
        if (PLAYER::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(PLAYER::GET_PLAYER_INDEX(), reinterpret_cast<Any>(&t)) && t.valid()) {
            if (T[ONESHOT].on && ENTITY::IS_ENTITY_A_PED(t)) ENTITY::SET_ENTITY_HEALTH(t, 0, p, FALSE, FALSE);
            if (T[EXPLOSIVE].on) FIRE::ADD_EXPLOSION(ENTITY::GET_ENTITY_COORDS(t, FALSE), 2, 1.f, TRUE, FALSE, 0.5f);
        }
    }
    const Vehicle v = car();
    if (g_power != 1.f && v.valid()) VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE(v, g_power);
    if (g_flying.valid() && (!T[FLY].on || v != g_flying)) {
        if (ENTITY::DOES_ENTITY_EXIST(g_flying)) VEHICLE::SET_VEHICLE_GRAVITY(g_flying, TRUE);
        g_flying = Vehicle{};
    }
    if (T[FLY].on && v.valid()) {
        g_flying = v;
        VEHICLE::SET_VEHICLE_GRAVITY(v, FALSE);
        const Vector3 d = camera();
        const float s = down('W') ? 40.f : down('S') ? -15.f : 0.f;
        ENTITY::SET_ENTITY_VELOCITY(v, vec(d.x * s, d.y * s, d.z * s));
    }
    // The game's own scripts set these back now and then.
    const ULONGLONG now = GetTickCount64();
    if (g_wanted > 0 && now >= g_wantedAt) {
        if (g_wantedTries && PLAYER::GET_PLAYER_WANTED_LEVEL(p) == g_wanted) g_wanted = -1;
        else if (g_wantedTries == 4) { g_wanted = -1; note("The police don't come here"); }
        else { PLAYER::VI_RAISE_PLAYER_WANTED_LEVEL(p, g_wanted); g_wantedTries++; }
        g_wantedAt = now + 1500;
    }
    if (now - g_slow < 500) return;
    g_slow = now;
    if (T[GOD].on) { ENTITY::SET_ENTITY_INVINCIBLE(p, TRUE); ENTITY::SET_ENTITY_CAN_BE_DAMAGED(p, FALSE); }
    if (T[NOPOLICE].on) PLAYER::SET_MAX_WANTED_LEVEL(0);
    if (T[IGNORED].on) { PLAYER::SET_POLICE_IGNORE_PLAYER(p, TRUE); PLAYER::SET_EVERYONE_IGNORE_PLAYER(p, TRUE); }
    if (T[NORAGDOLL].on) PED::SET_PED_CAN_RAGDOLL(p, FALSE);
    if (T[INVISIBLE].on) ENTITY::SET_ENTITY_VISIBLE(p, FALSE);
    if (T[STAMINA].on) PED::_RESTORE_PED_STAMINA(p, 100.f);
    if (T[AMMO].on) WEAPON::SET_PED_INFINITE_AMMO_CLIP(p, TRUE);
    if (T[SEATBELT].on) PED::SET_PED_CAN_BE_KNOCKED_OFF_VEHICLE(p, 1);
    if (v.valid() && T[CARGOD].on) { ENTITY::SET_ENTITY_INVINCIBLE(v, TRUE); VEHICLE::SET_VEHICLE_CAN_BE_VISIBLY_DAMAGED(v, FALSE); VEHICLE::SET_VEHICLE_TYRES_CAN_BURST(v, FALSE); }
    if (v.valid() && T[AUTOREPAIR].on) repair(v);
    if (T[HOLDWEATHER].on) setWeather();
    if (T[NOCOPS].on) PED::SET_CREATE_RANDOM_COPS(FALSE);
}

// ---- Keys and pad ----
struct Key { const char* name; int vk, pad; bool repeats, isDown; ULONGLONG next; };
Key K[] = {{"up", VK_UP, 0xCB, true, false, 0}, {"down", VK_DOWN, 0xCC, true, false, 0}, {"left", VK_LEFT, 0xCD, true, false, 0}, {"right", VK_RIGHT, 0xCE, true, false, 0},
           {"pick", VK_RETURN, 0xC3, false, false, 0}, {"back", VK_BACK, 0xC4, true, false, 0}, {"close", VK_ESCAPE, 0, false, false, 0},
           {"search", VK_TAB, 0, false, false, 0}, {"star", VK_F2, 0xC6, false, false, 0}};
std::vector<int> g_kept;  // keys whose press the menu took: kept from the game until let go
void setOpen(bool on) {
    if (g_open == on) return;
    g_open = on;
    g_typing = false;
    for (auto& k : K) k.isDown = false;
    send(on ? "open" : "closed");
}
void onKey(DWORD vk, WORD, BYTE, BOOL, BOOL alt, BOOL, BOOL isUp) {
    if (isUp) for (size_t i = g_kept.size(); i--;) if (g_kept[i] == static_cast<int>(vk)) g_kept.erase(g_kept.begin() + static_cast<long>(i));
    if (!g_linked || alt) return;
    const bool pad = vk >= 0xC3 && vk <= 0xDA;
    if (!isUp && ((vk == 'M' && !g_typing) || vk == VK_F4)) { if (!pad) g_kept.push_back(static_cast<int>(vk)); return setOpen(!g_open); }
    if (!isUp && vk == 0xCE) {  // d-pad right with the left shoulder, as in Funny Menu
        VhPad s;
        if (getPadState(&s) && (s.buttons & 0x0100)) return setOpen(!g_open);
    }
    if (!g_open) return;
    if (g_typing && !pad && !isUp && vk != VK_UP && vk != VK_DOWN && vk != VK_LEFT && vk != VK_RIGHT && vk != VK_RETURN && vk != VK_BACK && vk != VK_ESCAPE && vk != VK_TAB && vk != VK_F2) {
        BYTE st[256] = {};
        if (down(VK_SHIFT)) st[VK_SHIFT] = 0x80;
        wchar_t w[8] = {};
        const int n = ToUnicode(vk, MapVirtualKeyW(vk, 0), st, w, 7, 4);
        char u[32] = {};
        if (n > 0 && w[0] >= 32 && WideCharToMultiByte(CP_UTF8, 0, w, n, u, sizeof(u) - 1, nullptr, nullptr) > 0) send(std::string("char ") + u);
        return;
    }
    for (auto& k : K) if (static_cast<int>(vk) == k.vk || static_cast<int>(vk) == k.pad) {
        k.isDown = !isUp;
        if (isUp) continue;
        if (!pad) g_kept.push_back(k.vk);
        k.next = GetTickCount64() + 350;
        send(std::string("key ") + k.name);
    }
}
void keys() {
    for (int vk : g_kept) blockGameKey(vk);
    if (!g_open) return;
    blockGameInput(VH_BLOCK_PAD_NAV | (g_typing ? VH_BLOCK_KEYBOARD : 0));
    const ULONGLONG now = GetTickCount64();
    for (auto& k : K) if (k.isDown && k.repeats && now >= k.next) { k.next = now + 70; send(std::string("key ") + k.name); }
}

// ---- State for the panel ----
std::string g_sent;
ULONGLONG g_stateAt;
void state(bool force) {
    const ULONGLONG now = GetTickCount64();
    if (!force && (!g_open || now - g_stateAt < 500)) return;
    g_stateAt = now;
    std::string s = "state";
    for (auto& t : T) s += std::string(" ") + t.id + "=" + (t.on ? "1" : "0");
    for (auto& t : F) s += std::string(" ") + t.id + "=" + (t.on ? "1" : "0");
    char b[420];
    snprintf(b, sizeof(b), " slowmo=%g shape=%d ghost=%d look=%d dcrowd=%d dlead=%d dplay=%d dlength=%d dbackup=%d dvolume=%g dtapes=%d dbeat=%d dface=%d dcam=%d dancing=%d", g_slowmo, g_shape, g_ghost, g_look,
             g_crowd, g_lead, g_play, g_length, g_backup, g_volume, g_tapes, g_onBeat, g_faceMe, g_dancerCam, D.kind);
    s += b;
    const Ped p = me();
    snprintf(b, sizeof(b), " power=%g traffic=%g people=%g clock=%02d:%02d wanted=%d incar=%d ready=%d", g_power, g_traffic, g_people, CLOCK::GET_CLOCK_HOURS(),
             CLOCK::GET_CLOCK_MINUTES(), p.valid() ? PLAYER::GET_PLAYER_WANTED_LEVEL(p) : 0, p.valid() && car().valid(), p.valid());
    s += b;
    s += sandboxState();
    if (force || s != g_sent) send(g_sent = s);
}

void handle(const std::string& line) {
    char w[24] = {}, a[64] = {};
    int at = 0;
    sscanf(line.c_str(), "%23s %63s%n", w, a, &at);
    const std::string c = w, arg = a, rest = at && static_cast<size_t>(at) < line.size() ? line.substr(static_cast<size_t>(at) + 1) : "";
    if (c == "hello") { send("ethanol 1"); state(true); if (!g_hud.empty()) send("hud " + g_hud); return; }
    if (c == "bye") { g_open = g_typing = false; return; }
    if (c == "open") return setOpen(arg == "1");
    if (c == "typing") { g_typing = arg == "1"; return; }
    if (c == "cast") {  // who and what is made up on the spot: "cast p|c|a" and the models
        auto& l = arg == "p" ? g_cast : arg == "c" ? g_castCars : g_castAnimals;
        l.clear();
        for (const char* q = rest.c_str(); *q;) { char* e; const uint64_t k = strtoull(q, &e, 16); if (e == q) break; l.push_back(k); q = e; while (*q == ' ') q++; }
        return;
    }
    if (!me().valid() || (c != "set" && !settled())) return note("Wait until the game has loaded");
    if (c == "set") {
        for (int i = 0; i < TOGGLES; i++) if (arg == T[i].id) { const bool on = rest == "1"; if (T[i].on != on) { T[i].on = on; switched(i, on); } }
        const float v = static_cast<float>(atof(rest.c_str()));
        if (!danceSet(arg, v) && !funSet(arg, rest)) sandboxSet(arg, rest);
        if (arg == "power") { g_power = v; const Vehicle x = car(); if (v == 1.f && x.valid()) VEHICLE::SET_VEHICLE_CHEAT_POWER_INCREASE(x, 1.f); }
        if (arg == "traffic") g_traffic = v;
        if (arg == "people") g_people = v;
        if (arg == "wanted") {
            if (T[NOPOLICE].on) note("Turn off No police first");
            else if (v < 1) { g_wanted = -1; PLAYER::CLEAR_PLAYER_WANTED_LEVEL(me()); }
            else g_wanted = static_cast<int>(v), g_wantedTries = 0, g_wantedAt = 0;
        }
    } else if (c == "do") { if (arg == "cleararea") clearMade(60); if (arg == "calm") { calmSandbox(); calm(); } else if (!funAct(arg) && !sandboxAct(arg)) act(arg); }
    else if (c == "dance") danceLine(arg, rest);
    else if (sandboxLine(c, arg, rest)) {}
    else if (c == "weather") { g_weather = arg; setWeather(); note("Weather: " + rest); }
    else if (c == "time") CLOCK::SET_CLOCK_TIME(atoi(arg.c_str()), 0, 0, FALSE);
    else if (c == "weapon") note((giveWeapon(me(), static_cast<uint32_t>(strtoul(arg.c_str(), nullptr, 16))) ? "Gave " : "The game refused ") + rest);
    else if (c == "weapons") {
        int all = 0, gave = 0;
        for (const char* p = rest.c_str(); *p;) { char* e; const unsigned long k = strtoul(p, &e, 16); if (e == p) break; all++; gave += giveWeapon(me(), static_cast<uint32_t>(k)) != FALSE; p = e; while (*p == ' ') p++; }
        note("Gave " + std::to_string(gave) + " of " + std::to_string(all) + " weapons");
    } else if (c == "vehicle" || c == "ped") {
        const uint64_t key = strtoull(arg.c_str(), nullptr, 16);
        const Ped p = me();
        const Vector3 to = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(p, vec(0, 5, 0));
        const float h = ENTITY::GET_ENTITY_HEADING(p);
        Entity e{};
        const bool ok = c == "ped" ? spawnPed(key, to, h + 3.14159f, &e) : spawnVehicle(key, to, h, &e);
        if (ok) made(e);
        if (ok && c == "vehicle" && T[ENTER].on) PED::SET_PED_INTO_VEHICLE(p, e, -1);
        if (ok && c == "ped" && F[BECOME].on && turnInto(e)) return note("You are " + rest + ". Saving waits until you are yourself"), state(true);
        note((ok ? "Here is " : "The game refused ") + rest);
    } else if (c == "go") {
        Vector3 p;
        int n = 0;
        if (sscanf(line.c_str(), "go %f %f %f %n", &p.x, &p.y, &p.z, &n) == 3) go(p, line.substr(static_cast<size_t>(n)));
    } else if (c == "to") {
        Vector3 p;
        int n = 0;
        if (sscanf(line.c_str(), "to %f %f %f %n", &p.x, &p.y, &p.z, &n) == 3) {
            g_back.push_back(ENTITY::GET_ENTITY_COORDS(mover(), FALSE));
            if (g_back.size() > 20) g_back.erase(g_back.begin());
            to(p, "At " + line.substr(static_cast<size_t>(n)));
        }
    }
    state(true);
}

void scriptMain() {
    loadEmotes();
    srand(GetTickCount());
    logLine("Ethanol menu: ready");
    for (;;) {
        if (g_hasInput) {
            std::deque<std::string> q;
            { std::lock_guard<std::mutex> k(g_lock); q.swap(g_in); g_hasInput = false; }
            for (auto& l : q) handle(l);
        }
        keys();
        hold();
        if (g_linked) state(false);
        else if (g_open) g_open = g_typing = false;
        WAIT(0);
    }
}
}  // namespace

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        // Its socket thread can't be taken back: stay loaded when ViceHook reloads its plugins.
        HMODULE self;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&DllMain), &self);
        scriptRegister(module, scriptMain);
        scriptRegisterAdditionalThread(module, quietMain);
        keyboardHandlerRegister(onKey);
        CreateThread(nullptr, 0, linkThread, nullptr, 0, nullptr);
    } else if (reason == DLL_PROCESS_DETACH) {
        scriptUnregister(module);
        keyboardHandlerUnregister(onKey);
    }
    return TRUE;
}
