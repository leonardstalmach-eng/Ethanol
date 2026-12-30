// Dancing. Two kinds: the game's own dance clips, with the 24 moves, songs and beat matching of the player's older Funny
// Menu, and Ethanol's own emotes, which exist in no game file: one frozen frame of a clip, and on top of it a turn for
// every bone in every frame, read from emotes.bin (made by emotes/export.py).
// The music plays in Ethanol.app. While somebody dances it gets "music <song> <volume> <seconds since the start> <speed>"
// several times a second; it follows that, and falls silent when the lines stop, as when the game is paused.
struct Clip { uint32_t dict, clip; int ms; };
const Clip CLIPS[] = {{0xb2946a75, 0xd1dd0d11, 7233}, {0x13dbdfb6, 0xe2e47ff9, 4867}, {0xa20bfda5, 0x6b6b0e94, 6500}, {0xf2f88fbc, 0xcb81ca7e, 15167}, {0xf34bd4b3, 0x8fe7c6c4, 20000},
    {0xb2946a75, 0x5ad7a97d, 9200}, {0x68b1d2be, 0x2b34864e, 17733}, {0x305e94f9, 0x09a7588d, 10400}, {0x05a896ac, 0x16cf8334, 24633}, {0x40725f4d, 0x767f3fde, 5267}, {0x13dbdfb6, 0x25e3073a, 4667},
    {0xb2946a75, 0xfb769f36, 7567}, {0x05a896ac, 0x4d05efa0, 24633}, {0x05a896ac, 0x292127d7, 24633}, {0x05a896ac, 0x3a2d49ef, 24633}, {0x68b1d2be, 0x18a03e94, 8833}, {0xf2f88fbc, 0x18a03e94, 16333},
    {0x305e94f9, 0x25e3073a, 10767}, {0xa20bfda5, 0xf8584e4b, 4900}, {0xa20bfda5, 0x5144299f, 3267}, {0x13dbdfb6, 0xc1dcf40b, 5533}, {0x305e94f9, 0xe2e47ff9, 7900}, {0xe36a95b7, 0x767f3fde, 3300}, {0xa9395263, 0xcf00b5e3, 8933}};
struct Song { const char* file; float beat; };  // seconds a beat
const Song SONGS[] = {{"sunvisor", 60 / 112.f}, {"wolf-moon", 60 / 94.f}, {"space-pier", 60 / 127.f}, {"sugar-rush", 60 / 136.f}, {"high-tide", 60 / 100.f}, {"side-street", 60 / 118.f}, {"jet-fuel", 60 / 130.f},
    {"sundown", 60 / 108.f}, {"check-in", 60 / 122.f}, {"balcony", 60 / 106.f}, {"neon-shells", 60 / 140.f}, {"coastline", 60 / 120.f}, {"tape-01", 60 / 85.478f}, {"tape-02", 60 / 85.001f}, {"tape-03", 60 / 115.663f},
    {"tape-04", 60 / 105.194f}, {"tape-05", 60 / 126.671f}};
struct Move { const char* name; int clip, tape, song; };
const Move MOVES[] = {{"Vice Step", 5, 12, 1}, {"Floor Drop", 9, 13, 4}, {"Hands Up", 2, 14, 2}, {"Headliner", 0, 15, 9}, {"Spin Cycle", 3, 16, 8}, {"Tap Out", 4, -1, 0}, {"Full Tilt", 17, -1, 3}, {"Two Step", 11, -1, 11},
    {"Night Swim", 21, -1, 7}, {"Sky High", 19, -1, 10}, {"Slow Burn", 20, -1, 1}, {"Peak Hour", 10, -1, 6}, {"Loose Ends", 18, -1, 9}, {"Mirrorball", 7, -1, 0}, {"Main Stage", 1, -1, 5}, {"Touchdown", 22, -1, 2},
    {"Cafe Disco", 6, -1, 11}, {"First Light", 15, -1, 7}, {"Sway", 16, -1, 8}, {"The Stretch", 23, -1, 4}, {"Plus One", 14, -1, 6}, {"Island Time", 8, -1, 3}, {"Last Call", 12, -1, 5}, {"Encore", 13, -1, 10}};
const Clip STILL = {0xe36a95b7, 0x767f3fde, 0};  // the clip and the moment of it that the emotes are drawn on
const float STILL_AT = 0.4f;

struct Emote { std::string name, song; float bpm; int beats, frames, bones; std::vector<int> tags; std::vector<int16_t> data; };  // a frame: the root's place in mm, then w x y z per bone
std::vector<Emote> g_emotes;
void loadEmotes() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(g_module, path, MAX_PATH);
    if (wchar_t* e = wcsrchr(path, L'\\')) wcscpy(e + 1, L"emotes.bin");
    FILE* f = _wfopen(path, L"rb");
    if (!f) return logLine("Ethanol menu: no emotes.bin");
    char magic[4] = {};
    int n = 0;
    bool ok = fread(magic, 1, 4, f) == 4 && !std::memcmp(magic, "EMO1", 4) && fread(&n, 4, 1, f) == 1 && n > 0 && n < 100;
    for (int i = 0; ok && i < n; i++) {
        struct { char name[24], song[24]; float bpm; int32_t beats, frames, bones; } h;
        ok = fread(&h, sizeof(h), 1, f) == 1 && h.frames > 1 && h.frames < 5000 && h.bones > 0 && h.bones <= 32 && h.bpm > 0;
        if (!ok) break;
        h.name[23] = h.song[23] = 0;
        Emote e{h.name, h.song, h.bpm, h.beats, h.frames, h.bones, std::vector<int>(static_cast<size_t>(h.bones)), std::vector<int16_t>(static_cast<size_t>(h.frames * (3 + 4 * h.bones)))};
        ok = fread(e.tags.data(), 4, e.tags.size(), f) == e.tags.size() && fread(e.data.data(), 2, e.data.size(), f) == e.data.size();
        if (ok) g_emotes.push_back(e);
    }
    fclose(f);
}

// What the panel sets.
int g_crowd = 0, g_lead = 0, g_play = 0, g_length = 0, g_backup = 0;  // lead: 0 me, 1 the crowd without me, 2 the other lead too; play: 0 repeat, 1 once, 2 a new one every so often
float g_volume = 0.7f, g_timeScale = 1.f;
bool g_tapes = true, g_onBeat = true, g_faceMe = false, g_dancerCam = false;
std::vector<uint64_t> g_cast, g_castCars, g_castAnimals;  // models the panel sends along: who is made up on the spot

struct Dancer { Ped ped; bool mine, made, on; int slot; };  // mine: one of the leads; made: put here for the dance; slot: its place in the bone budget, -1 none
struct {
    int kind = 0, index = 0;  // 1 a move, 2 an emote
    std::vector<int> list;    // more moves to come, for a set
    double at = 0, whole = 0; // seconds into this move, and dancing altogether
    float rate = 1, loop = 1; // how fast the clip runs, and how long one round takes
    std::string song;
    float beat = .5f;
    ULONGLONG wait = 0, pulse = 0, cam = 0;
    float out = 0;            // an emote ending: 1 to 0
    Vector3 from;
    std::vector<Dancer> who;
    int camera = 0;
} D;
double seconds() { static LARGE_INTEGER f; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER t; QueryPerformanceCounter(&t); return static_cast<double>(t.QuadPart) / static_cast<double>(f.QuadPart); }
float dist(Vector3 a, Vector3 b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
Vector3 at(Entity e) { return ENTITY::GET_ENTITY_COORDS(e, FALSE); }
// Has the game been up, with the player in it, for three seconds?
bool settled() {
    static ULONGLONG since, looked;
    const ULONGLONG now = GetTickCount64();
    if (now - looked > 200) {
        const bool gap = now - looked > 5000;
        looked = now;
        const Ped p = me();
        const bool up = p.valid() && ENTITY::DOES_ENTITY_EXIST(p) && ENTITY::DOES_ENTITY_HAVE_PHYSICS(p) && !CAM::IS_SCREEN_FADED_OUT() && !CAM::IS_SCREEN_FADING_IN() && !DLC::GET_IS_LOADING_SCREEN_ACTIVE() && !STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS();
        if (!up) since = 0; else if (!since || gap) since = now;
    }
    return since && now - since > 3000;
}
bool here(Entity e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e) && !ENTITY::IS_ENTITY_DEAD(e); }

// Everybody or every vehicle within so many metres, nearest first. Read from the game at most four times a second.
std::vector<Entity> near_(int kind, float radius, Vector3 of) {
    static Entity all[2][1024];
    static int n[2];
    static ULONGLONG when[2];
    const ULONGLONG now = GetTickCount64();
    if (now - when[kind] > 250) { n[kind] = std::min(1024, std::max(0, worldGetAll(kind, all[kind], 1024))); when[kind] = now; }
    std::vector<std::pair<float, Entity>> s;
    for (int i = 0; i < n[kind]; i++) if (ENTITY::DOES_ENTITY_EXIST(all[kind][i])) { const float d = dist(at(all[kind][i]), of); if (d <= radius) s.push_back({d, all[kind][i]}); }
    std::sort(s.begin(), s.end(), [](auto& a, auto& b) { return a.first < b.first; });
    std::vector<Entity> r;
    for (auto& x : s) r.push_back(x.second);
    return r;
}
bool someone(Ped p) { return here(p) && p != me() && p != PLAYER::VI_GET_SECONDARY_PLAYER_PED(); }
bool onFoot(Ped p) { return !PED::GET_VEHICLE_PED_IS_USING(p, FALSE).valid(); }
std::deque<Entity> g_made;  // what the menu's lists put into the world: "Clear the area" takes it away again, the game itself would keep it
bool ofTheStory(Entity e) { return ENTITY::IS_ENTITY_A_MISSION_ENTITY(e) && std::find(g_made.begin(), g_made.end(), e) == g_made.end(); }
bool onLoan(Ped p) { for (auto& d : D.who) if (d.ped == p) return true; return false; }

void playClip(Ped p, const Clip& c, float phase, float rate, bool loop, float in) {
    alignas(16) uint8_t b[0x90] = {};
    const float whole = 1.f, out = 0.18f;
    const int32_t forever = -1;
    const uint64_t flags = loop ? 1 : 0;
    std::memcpy(b + 0x08, &c.dict, 4); std::memcpy(b + 0x0c, &c.clip, 4); std::memcpy(b + 0x10, &phase, 4); std::memcpy(b + 0x14, &rate, 4); std::memcpy(b + 0x18, &whole, 4);
    std::memcpy(b + 0x20, &in, 4); std::memcpy(b + 0x24, &out, 4); std::memcpy(b + 0x28, &forever, 4); std::memcpy(b + 0x38, &flags, 8); std::memcpy(b + 0x50, &phase, 4);
    TASK::PLAY_ENTITY_SCRIPTED_ANIM(p, reinterpret_cast<Any>(b));
}
const Clip& clipNow() { return D.kind == 2 ? STILL : CLIPS[MOVES[D.index].clip]; }
void stopClip(Ped p, const Clip& c) { ENTITY::STOP_ENTITY_ANIM(p, static_cast<int>(c.dict), static_cast<int>(c.clip), 0.18f); }

// One emote frame on one dancer: the added turns, W of them (0 none, 1 all).
void pose(const Emote& e, const Dancer& d, double t, float w) {
    const double f = std::fmod(t * e.bpm / 60. / e.beats, 1.) * e.frames;
    const int i = static_cast<int>(f) % e.frames, j = (i + 1) % e.frames, row = 3 + 4 * e.bones;
    const float k = static_cast<float>(f - std::floor(f));
    const int16_t *a = &e.data[static_cast<size_t>(i * row)], *b = &e.data[static_cast<size_t>(j * row)];
    const float s = w / 942.f;  // millimetres, and the bodies' own scale
    auto lie = [&](int n) { return std::clamp((static_cast<float>(a[n]) * (1 - k) + static_cast<float>(b[n]) * k) * s, -.99f, .99f); };
    pedBoneTransformSet(d.ped, 0, lie(0), lie(1), lie(2), 1, 1, 1);
    for (int n = 0; n < (d.slot ? std::min(15, e.bones) : e.bones); n++) {
        const int16_t *p = a + 3 + 4 * n, *q = b + 3 + 4 * n;
        float v[4], dot = 0;
        for (int c = 0; c < 4; c++) dot += static_cast<float>(p[c]) * static_cast<float>(q[c]);
        for (int c = 0; c < 4; c++) v[c] = static_cast<float>(p[c]) * (1 - k) + (dot < 0 ? -1.f : 1.f) * static_cast<float>(q[c]) * k;
        float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]) * (v[0] < 0 ? -1.f : 1.f);
        for (auto& c : v) c = c / l * w;
        v[0] += 1 - w;
        l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2] + v[3] * v[3]);
        const float qw = v[0] / l, x = v[1] / l, y = v[2] / l, z = v[3] / l;
        const float sy = std::clamp(2 * (x * z + qw * y), -1.f, 1.f), deg = 57.29578f;  // the turn as X, then Y, then Z
        pedBoneRotationSet(d.ped, e.tags[static_cast<size_t>(n)], std::atan2(2 * (qw * x - y * z), 1 - 2 * (x * x + y * y)) * deg, std::asin(sy) * deg, std::atan2(2 * (qw * z - x * y), 1 - 2 * (y * y + z * z)) * deg);
    }
}

void free_(Dancer& d) {
    if (!ENTITY::DOES_ENTITY_EXIST(d.ped)) return;
    stopClip(d.ped, clipNow());
    if (d.slot >= 0) { pedBoneRotationClear(d.ped, 0); pedBoneTransformClear(d.ped, 0); }
    if (d.mine) return;
    PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(d.ped, FALSE);
    TASK::TASK_WANDER_STANDARD(d.ped, 10.f, 10);
}
void dancerCam(bool on) {
    if (on == (D.camera != 0)) return;
    if (on) D.camera = CAM::CREATE_CAMERA_WITH_PARAMS(joaat("DEFAULT_SCRIPTED_CAMERA"), at(me()), vec(0, 0, 0), 45.f, TRUE, 2);
    else { CAM::RENDER_SCRIPT_CAMS(FALSE, TRUE, 600, TRUE, FALSE, 0); CAM::DESTROY_CAM(D.camera, FALSE); D.camera = 0; }
}
void stopDance() {
    if (!D.kind) return;
    for (auto& d : D.who) free_(d);
    D.who.clear();
    D.list.clear();
    D.kind = 0;
    dancerCam(false);
    send("music off");
}
void endDance() { if (D.kind == 2 && D.out == 0) D.out = 1; else if (D.kind != 2) stopDance(); }

// Who dances: the leads, the backup dancers beside them, and the nearest people around.
void gather() {
    const Ped p = me();
    const float h = ENTITY::GET_ENTITY_HEADING(p);
    const int most = D.kind == 2 ? 4 : 1 + g_crowd + g_backup + 1;  // the game turns 64 bones at most: four dancers for an emote
    auto add = [&](Ped x, bool mine, bool made) { if (static_cast<int>(D.who.size()) < most && here(x) && !onLoan(x)) D.who.push_back({x, mine, made, false, D.kind == 2 ? static_cast<int>(D.who.size()) : -1}); };
    if (g_lead != 1) add(p, true, false);
    if (g_lead == 2) add(PLAYER::VI_GET_SECONDARY_PLAYER_PED(), true, false);
    static std::vector<Ped> made;
    for (size_t i = made.size(); i--;) if (!here(made[i]) || dist(at(made[i]), at(p)) > 60) { if (ENTITY::DOES_ENTITY_EXIST(made[i])) { alignas(16) Entity e = made[i]; ENTITY::SET_PED_AS_NO_LONGER_NEEDED(reinterpret_cast<Any>(&e)); } made.erase(made.begin() + static_cast<long>(i)); }
    for (int i = 0; i < g_backup && !g_cast.empty(); i++) {
        const float side = static_cast<float>(i / 2 + 1) * (i % 2 ? 1.3f : -1.3f);
        const Vector3 spot = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(p, vec(side, -.9f * static_cast<float>(i / 2 + 1), 0));
        if (i >= static_cast<int>(made.size())) {
            Ped x{};
            if (!spawnPed(g_cast[static_cast<size_t>(rand()) % g_cast.size()], spot, h, &x)) continue;
            made.push_back(x);
        } else put(made[static_cast<size_t>(i)], spot);
        ENTITY::SET_ENTITY_HEADING(made[static_cast<size_t>(i)], h);
        add(made[static_cast<size_t>(i)], false, true);
    }
    if (g_crowd) {
        const float r = g_crowd <= 8 ? 14.f : g_crowd <= 24 ? 32.f : 52.f;
        int n = 0;
        for (auto& x : near_(0, r, at(p))) {
            if (n >= g_crowd) break;
            if (!someone(x) || !PED::IS_PED_HUMAN(x) || !onFoot(x) || onLoan(x) || ofTheStory(x) || PED::IS_PED_RAGDOLL(x) || PED::IS_PED_FLEEING(x) || PED::IS_PED_IN_MELEE_COMBAT(x)) continue;
            add(x, false, false);
            n++;
        }
    }
    D.from = at(p);
}
void begin(int kind, int index) {
    D.index = index; D.kind = kind; D.at = 0; D.out = 0; D.rate = 1;
    D.wait = GetTickCount64() + 5000;
    for (auto& d : D.who) d.on = false;
    if (kind == 2) {
        const Emote& e = g_emotes[static_cast<size_t>(index)];
        D.song = e.song; D.beat = 60 / e.bpm; D.loop = static_cast<float>(e.beats) * D.beat;
        return note(e.name);
    }
    const Move& m = MOVES[index];
    const Song& s = SONGS[g_tapes && m.tape >= 0 ? m.tape : m.song];
    D.song = s.file; D.beat = s.beat;
    D.loop = static_cast<float>(CLIPS[m.clip].ms) / 1000.f;
    if (g_onBeat) {  // so fast that one round is a whole, even number of beats
        const float n = std::max(1.f, std::round(D.loop / (2 * D.beat))) * 2 * D.beat, r = D.loop / n;
        if (r > .85f && r < 1.18f) { D.rate = r; D.loop = n; }
    }
    note(m.name);
}
void dance(int kind, int index) {
    if (kind == 1 ? index < 0 || index >= 24 : index < 0 || index >= static_cast<int>(g_emotes.size())) return;
    if (car().valid()) return note("Get out of the vehicle first");
    stopDance();
    D.kind = kind;
    gather();
    if (D.who.empty()) { D.kind = 0; return note("Nobody here to dance"); }
    D.whole = 0;
    begin(kind, index);
}
bool walking() {
    if (g_open) return false;
    if (down('W') || down('A') || down('S') || down('D') || down(VK_SPACE)) return true;
    VhPad s;
    return getPadState(&s) && (std::abs(static_cast<int>(s.thumbLX)) > 14000 || std::abs(static_cast<int>(s.thumbLY)) > 14000);
}
void tickDance() {
    static double last;
    const double t = seconds(), step = t - last;
    last = t;
    if (!D.kind) return;
    const Clip c = clipNow();
    if (!STREAMING::HAS_ANIM_DICT_LOADED(static_cast<int>(c.dict))) {
        STREAMING::REQUEST_ANIM_DICT(static_cast<int>(c.dict));
        if (GetTickCount64() > D.wait) { stopDance(); note("The game didn't load that move"); }
        return;
    }
    const Ped p = me();
    if (step < .5) { D.at += step * g_timeScale; D.whole += step * g_timeScale; }  // longer than that: the game stood still, and so did the dance
    if (g_lead != 1 && (walking() || !here(p) || car().valid() || PED::IS_PED_RAGDOLL(p))) return stopDance();
    if (g_lead == 1 && dist(at(p), D.from) > 70) return stopDance();
    int started = 0;
    for (size_t i = D.who.size(); i--;) {
        Dancer& d = D.who[i];
        if (!d.mine && (!here(d.ped) || (d.on && PED::IS_PED_RAGDOLL(d.ped)))) { free_(d); D.who.erase(D.who.begin() + static_cast<long>(i)); continue; }
        if (d.on || started >= 6) continue;  // a few each frame
        started++;
        d.on = true;
        if (!d.mine) {
            PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(d.ped, TRUE);
            if (D.whole < 1) {
                TASK::CLEAR_PED_TASKS_IMMEDIATELY(d.ped, TRUE, FALSE);
                const Vector3 a = at(p), b = at(d.ped);
                if (!d.made) ENTITY::SET_ENTITY_HEADING(d.ped, g_faceMe ? std::atan2(b.x - a.x, a.y - b.y) : ENTITY::GET_ENTITY_HEADING(p));
            }
        }
        if (D.kind == 2) playClip(d.ped, STILL, STILL_AT, 0, true, .25f);
        else playClip(d.ped, c, static_cast<float>(std::fmod(D.at / D.loop, 1.)), D.rate, true, .18f);
    }
    if (D.kind == 2) {
        if (D.out > 0 && (D.out -= static_cast<float>(step) * 4) <= 0) return stopDance();
        const float in = static_cast<float>(std::min(1., D.at / .3)), w = D.out > 0 ? D.out : in;
        for (auto& d : D.who) pose(g_emotes[static_cast<size_t>(D.index)], d, D.at, w * w * (3 - 2 * w));
    }
    dancerCam(g_dancerCam);
    if (D.camera) {
        const float a = static_cast<float>(D.whole) * .22f + ENTITY::GET_ENTITY_HEADING(p) - .9f, r = g_crowd > 8 ? 7.5f : 3.6f;
        const Vector3 o = D.from, e = vec(o.x - std::sin(a) * r, o.y + std::cos(a) * r, o.z + (g_crowd > 8 ? 2.2f : .5f));
        CAM::SET_CAM_COORD(D.camera, e, FALSE);
        CAM::SET_CAM_ROT(D.camera, vec(std::atan2(o.z - e.z, r), 0, a + 3.14159f), 2, FALSE);
        CAM::SET_CAM_ACTIVE(D.camera, TRUE);
        CAM::RENDER_SCRIPT_CAMS(TRUE, FALSE, 0, TRUE, FALSE, 0);
    }
    const ULONGLONG now = GetTickCount64();
    if (now - D.pulse >= 250) {
        D.pulse = now;
        char b[96];
        snprintf(b, sizeof(b), "music %s %.2f %.3f %.2f", D.song.c_str(), D.out > 0 ? 0.f : g_volume, D.at, g_timeScale);
        send(b);
    }
    // What comes after this round.
    const double rounds = D.at / D.loop;
    if (g_length && D.whole >= g_length && D.out == 0) return endDance();
    if (!D.list.empty() || g_play == 2) {
        if (D.at < 8 || rounds < 1 || std::fmod(rounds, 1.) > .1) return;
        int next;
        if (!D.list.empty()) { next = D.list.front(); D.list.erase(D.list.begin()); }
        else { const int n = D.kind == 1 ? 24 : static_cast<int>(g_emotes.size()); next = (D.index + 1 + rand() % std::max(1, n - 1)) % n; }
        begin(D.kind, next);
    } else if (g_play == 1 && rounds >= 1 && D.out == 0) endDance();
}
void danceLine(const std::string& what, const std::string& rest) {
    const int n = atoi(rest.c_str());
    if (what == "stop") { if (D.kind) endDance(); }
    else if (what == "move") dance(1, n);
    else if (what == "emote") dance(2, n);
    else if (what == "set") { dance(1, 0); if (D.kind) D.list = {1, 2, 3, 4}; }
    else if (what == "song" && n >= 0 && n < 17) { if (D.kind) { D.song = SONGS[n].file; D.beat = SONGS[n].beat; } else note("Pick a dance first"); }
}
bool danceSet(const std::string& k, float v) {
    const int i = static_cast<int>(v);
    if (k == "dcrowd") g_crowd = std::clamp(i, 0, 48);
    else if (k == "dlead") g_lead = i;
    else if (k == "dplay") g_play = i;
    else if (k == "dlength") g_length = i;
    else if (k == "dbackup") g_backup = std::clamp(i, 0, 4);
    else if (k == "dvolume") g_volume = v;
    else if (k == "dtapes") g_tapes = v > 0;
    else if (k == "dbeat") g_onBeat = v > 0;
    else if (k == "dface") g_faceMe = v > 0;
    else if (k == "dcam") g_dancerCam = v > 0;
    else return false;
    return true;
}
