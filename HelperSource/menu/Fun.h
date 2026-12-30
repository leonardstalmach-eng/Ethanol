// Fun: powers, people, traffic, the world and the picture. Everything here is kept small and capped: what it makes it
// takes away again, and nobody but the player's own choice is ever saved (see becoming someone else).
enum { BULLETTIME, ONEPUNCH, FIRETRAIL, TORNADO, GRAVGUN, LOWGRAV, DRUNK, ALLSHAPES, BECOME, FOLLOWERS, DISCO, RAINBOW, BOUNCE, NITRO, REPULSOR, QUAKE, FASTDAYS, THUNDER, RAINCARS, RAINPETS, FUNS };
Toggle F[FUNS] = {{"bullettime", false}, {"onepunch", false}, {"firetrail", false}, {"tornado", false}, {"gravgun", false}, {"lowgrav", false}, {"drunk", false}, {"allshapes", false}, {"become", false},
    {"followers", false}, {"disco", false}, {"rainbow", false}, {"bounce", false}, {"nitro", false}, {"repulsor", false}, {"quake", false}, {"fastdays", false}, {"thunder", false},
    {"raincars", false}, {"rainpets", false}};
float g_slowmo = 1;
int g_shape, g_ghost, g_look;
const int HEAD = 21030, NECK = 14283, HANDS[] = {34606, 22798}, FEET[] = {45454, 33646};

float rnd(float a, float b) { return a + (b - a) * static_cast<float>(rand()) / static_cast<float>(RAND_MAX); }
float dt() { return std::min(.1f, MISC::GET_FRAME_TIME()); }
bool isPed(Entity e) { return ENTITY::IS_ENTITY_A_PED(e) != FALSE; }
// Birds and other animals have no such fall, and neither has anybody who isn't fully there yet: the call faults inside the
// game, and afterwards nothing in the world moves any more.
// Asked for twice within 1.5 seconds the game locks up, whoever asks: the second one is left out.
void knock(Entity e, int ms) {
    static std::deque<std::pair<Entity, ULONGLONG>> lately;
    const ULONGLONG now = GetTickCount64();
    while (!lately.empty() && now - lately.front().second > 1500) lately.pop_front();
    for (auto& l : lately) if (l.first == e) return;
    if (settled() && here(e) && isPed(e) && PED::IS_PED_HUMAN(e) && ENTITY::DOES_ENTITY_HAVE_PHYSICS(e) && ENTITY::DOES_ENTITY_HAVE_DRAWABLE(e)) { lately.push_back({e, now}); TASK::TASK_KNOCKED_OUT(e, ms, FALSE); }
}
void shake(const char* n, float f) { CAM::SHAKE_GAMEPLAY_CAM(static_cast<int>(joaat(n)), f); }

// A shove. People go limp as well, or they would land on their feet.
void remove(Entity e);
void made(Entity e) { g_made.push_back(e); if (g_made.size() > 200) g_made.pop_front(); }
void clearMade(float r) {
    const Vector3 o = at(me());
    for (size_t i = g_made.size(); i--;) {
        const Entity e = g_made[i];
        const bool there = ENTITY::DOES_ENTITY_EXIST(e) != FALSE;
        if (there && (e == car() || e == me() || dist(at(e), o) > r)) continue;
        if (there) remove(e);
        g_made.erase(g_made.begin() + static_cast<long>(i));
    }
}
struct Shove { Entity e; Vector3 v; ULONGLONG until, down, since; };  // down: when the person was last knocked over; since: when the push began to work
std::vector<Shove> g_shoves;
void shove(Entity e, Vector3 v, int ms = 3500) {
    if (!here(e)) return;
    const ULONGLONG now = GetTickCount64();
    const bool falls = isPed(e) && PED::IS_PED_HUMAN(e);
    for (auto& s : g_shoves) if (s.e == e) {
        s.v = v; s.until = now + 900; s.since = 0;
        if (falls && now - s.down > 1500) { s.down = now; knock(e, ms); }  // asked for too often, the game locks up
        return;
    }
    if (g_shoves.size() >= 80) return;
    if (falls) knock(e, ms);
    g_shoves.push_back({e, v, now + 900, now, 0});
}
void tickShoves() {
    const ULONGLONG now = GetTickCount64();
    for (size_t i = g_shoves.size(); i--;) {
        Shove& s = g_shoves[i];
        const bool there = ENTITY::DOES_ENTITY_EXIST(s.e) != FALSE, person = there && isPed(s.e) && PED::IS_PED_HUMAN(s.e);
        if (there) { if (!s.since) { s.since = now; if (!person && ENTITY::IS_ENTITY_A_VEHICLE(s.e)) VEHICLE::SET_VEHICLE_FORWARD_SPEED(s.e, 1.f, FALSE); }  // a new or parked car hangs still until it is made to drive
                     if (now - s.since < (person ? 160u : 1u) || s.since == now) ENTITY::SET_ENTITY_VELOCITY(s.e, s.v); }
        if (!there || now > s.until) g_shoves.erase(g_shoves.begin() + static_cast<long>(i));
    }
}
// Everybody and every vehicle around, but not the player, the other lead or the player's own vehicle.
std::vector<Entity> around(float r, bool people, bool cars, size_t most = 60) {
    std::vector<Entity> a;
    const Vector3 o = at(me());
    const Vehicle mine = car();
    if (people) for (auto& e : near_(0, r, o)) if (someone(e) && onFoot(e) && a.size() < most) a.push_back(e);
    if (cars) for (auto& e : near_(1, r, o)) if (e != mine && a.size() < most) a.push_back(e);
    return a;
}
// What the middle of the picture points at.
Entity aimed(int kind, float range) {
    const Vector3 c = eye(), d = camera(), o = at(me());
    Entity best{};
    float most = .985f;
    for (auto& e : near_(kind, range, o)) {
        if (kind == 0 ? !someone(e) : e == car()) continue;
        const Vector3 p = at(e);
        const float l = dist(p, c), k = l > .5f ? ((p.x - c.x) * d.x + (p.y - c.y) * d.y + (p.z - c.z) * d.z) / l : 0;
        if (k > most) { most = k; best = e; }
    }
    return best;
}
bool aiming() { return PLAYER::IS_PLAYER_FREE_AIMING(PLAYER::GET_PLAYER_INDEX()) != FALSE || pretended(VK_RBUTTON); }
// The ground under a spot, looked for from just above it, so that a roof far up isn't taken for it.
bool floorAt(Vector3 p, float* z) {
    alignas(16) float normal[4] = {}, found[4] = {};
    p.z += 2.5f;
    if (!MISC::GET_GROUND_Z_AND_NORMAL_FOR_3D_COORD(p, reinterpret_cast<Any>(found), reinterpret_cast<Any>(normal))) return false;
    *z = found[0];
    return true;
}

// ---- Things that take a while ----
struct { int phase = 0; ULONGLONG at = 0; bool god = false; float drop = 0; } H;   // a landing: 1 going up, 2 coming down, 3 flying as a ragdoll, 4 falling from the sky
struct { ULONGLONG until = 0; Vector3 p; } BH;                     // the black hole
struct { ULONGLONG until = 0, next = 0; } MET;                    // the meteors
struct Later { Entity e; ULONGLONG at; int what; };             // 0 falls over, 1 blows up
std::vector<Later> g_later;
std::deque<Entity> g_rain;
std::vector<Ped> g_pals;
Ped g_self;                                                    // the player's own body while they are someone else
Entity g_held;
ULONGLONG g_heldRest;
void safe(bool on) { if (on) { H.god = true; ENTITY::SET_ENTITY_INVINCIBLE(me(), TRUE); } else if (H.god) { H.god = false; if (!T[GOD].on) ENTITY::SET_ENTITY_INVINCIBLE(me(), FALSE); } }

void remove(Entity e) {
    if (!ENTITY::DOES_ENTITY_EXIST(e) || e == car() || e == me()) return;
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(e, TRUE, TRUE);
    alignas(16) Entity x = e;
    ENTITY::DELETE_ENTITY(reinterpret_cast<Any>(&x));
}
void burst(Vector3 p, float r, float power) {
    for (auto& e : around(r, true, true)) {
        const Vector3 q = at(e);
        const float l = std::max(1.f, dist(q, p)), k = power * (1 - .6f * l / (r * 2));
        shove(e, vec((q.x - p.x) / l * k, (q.y - p.y) / l * k, k * .55f));
    }
}

bool turnInto(Ped p) {
    if (!here(p)) return false;
    stopDance();
    if (H.phase) { H.phase = 0; safe(false); }  // the old body would stay protected
    const Ped was = me();
    if (!g_self.valid()) { g_self = was; ENTITY::SET_ENTITY_AS_MISSION_ENTITY(was, TRUE, TRUE); }
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(p, TRUE, TRUE);
    return _UNNAMED::VI_CHANGE_PLAYER_PED(PLAYER::GET_PLAYER_INDEX(), p, FALSE, TRUE, FALSE) != FALSE;
}
void myself() {
    if (!g_self.valid()) return note("You are yourself");
    const Ped was = me();
    if (!ENTITY::DOES_ENTITY_EXIST(g_self)) { note("Your own body is gone: load your last save"); return; }
    if (_UNNAMED::VI_CHANGE_PLAYER_PED(PLAYER::GET_PLAYER_INDEX(), g_self, FALSE, TRUE, FALSE)) {
        g_self = Ped{};
        if (was.valid() && was != me()) { alignas(16) Entity e = was; ENTITY::SET_ENTITY_AS_NO_LONGER_NEEDED(reinterpret_cast<Any>(&e)); }
        note("You are yourself again");
    }
}

// ---- Shapes and pictures ----
void shapeOf(Ped p, int s) {
    pedBoneTransformClear(p, 0);
    auto one = [&](int tag, float k) { pedBoneTransformSet(p, tag, 0, 0, 0, k, k, k); };
    if (s == 1) one(HEAD, 2.2f);
    else if (s == 2) one(HEAD, .45f);
    else if (s == 3) { one(HANDS[0], 2.6f); one(HANDS[1], 2.6f); }
    else if (s == 4) { one(FEET[0], 2.3f); one(FEET[1], 2.3f); }
    else if (s == 5) { one(HEAD, 1.8f); one(HANDS[0], 2.f); one(HANDS[1], 2.f); one(FEET[0], 1.8f); one(FEET[1], 1.8f); }
    else if (s == 6) one(NECK, .1f);
}
std::vector<Ped> g_shaped;
void tickShapes() {
    static ULONGLONG when;
    const ULONGLONG now = GetTickCount64();
    if (now - when < 700 || D.kind == 2) return;
    when = now;
    if (g_shape) shapeOf(me(), g_shape);
    if (!F[ALLSHAPES].on || !g_shape) return;
    std::vector<Ped> n;
    const size_t most = g_shape == 5 ? 10 : g_shape == 3 || g_shape == 4 ? 25 : 50;   // 64 changed bones at most
    for (auto& p : near_(0, 45, at(me()))) if (someone(p) && PED::IS_PED_HUMAN(p) && n.size() < most) n.push_back(p);
    for (auto& p : g_shaped) if (std::find(n.begin(), n.end(), p) == n.end()) pedBoneTransformClear(p, 0);
    for (auto& p : n) if (std::find(g_shaped.begin(), g_shaped.end(), p) == g_shaped.end()) shapeOf(p, g_shape);
    g_shaped = n;
}
void setShape(int s) { for (auto& p : g_shaped) pedBoneTransformClear(p, 0); g_shaped.clear(); g_shape = s; shapeOf(me(), s); }

struct Knob { const char* name; float v; };
const std::vector<Knob> LOOKS[] = {{},
    {{"postfx_desaturation", .01f}},                                                                                                                                     // black and white
    {{"postfx_desaturation", .5f}, {"postfx_correct_col_r", 1.2f}, {"postfx_correct_col_g", 1.02f}, {"postfx_correct_col_b", .72f}, {"postfx_noise", .7f}},              // old film
    {{"postfx_desaturation", 1.9f}},                                                                                                                                     // comic
    {{"postfx_correct_col_r", 1.35f}, {"postfx_correct_col_g", .72f}, {"postfx_correct_col_b", 1.6f}, {"postfx_desaturation", 1.5f}, {"postfx_intensity_bloom", .24f}},  // neon
    {{"postfx_intensity_bloom", .42f}, {"postfx_desaturation", .8f}, {"postfx_correct_col_r", 1.08f}},                                                                   // dream
    {{"postfx_correct_col_r", .66f}, {"postfx_correct_col_g", .92f}, {"postfx_correct_col_b", 1.35f}, {"postfx_desaturation", .8f}},                                     // cold
    {{"postfx_correct_col_r", .3f}, {"postfx_correct_col_g", 1.9f}, {"postfx_correct_col_b", .35f}, {"postfx_desaturation", .01f}, {"postfx_exposure", 2.2f}, {"postfx_noise", .8f}},  // night vision
    {{"postfx_correct_col_r", 1.45f}, {"postfx_correct_col_g", .95f}, {"postfx_correct_col_b", .6f}, {"postfx_desaturation", 1.15f}}};                                   // sunset
void tickLook() { if (g_look > 0 && g_look < 9) for (auto& k : LOOKS[g_look]) timecycleVarSet(joaat(k.name), k.v); }  // the game puts its own values back now and then
void setLook(int n) {
    for (auto& l : LOOKS) for (auto& k : l) timecycleVarClear(joaat(k.name));
    g_look = n;
    tickLook();
}
uint32_t hue(float h) {
    h = std::fmod(h, 1.f) * 6;
    auto c = [&](float o) { const float k = std::fmod(o + h, 6.f), v = 1 - std::max(0.f, std::min({k, 4 - k, 1.f})); return static_cast<uint32_t>(v * 255); };
    return c(5) << 16 | c(3) << 8 | c(1);
}
void paint(Vehicle v, uint32_t rgb) { uint32_t p, c; float d; vehiclePaintNearest(v, 1, rgb, &p, &c, &d); vehiclePaintNearest(v, 2, rgb, &p, &c, &d); }

bool funAct(const std::string& a) {
    const Ped p = me();
    const Vector3 o = at(p), d = camera();
    const ULONGLONG now = GetTickCount64();
    Vehicle v;
    if (a == "blink") {
        const Entity e = mover();
        float z = 0;
        Vector3 t = vec(o.x + d.x * 14, o.y + d.y * 14, o.z + std::max(-2.f, d.z * 14));
        if (floorAt(t, &z) && t.z < z + 3) t.z = z + 1.f;
        ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, t, FALSE, FALSE, FALSE, 0.f);
    } else if (a == "push") {
        int n = 0;
        for (auto& e : around(18, true, true)) {
            const Vector3 q = at(e);
            const float l = std::max(.5f, dist(q, o));
            if (((q.x - o.x) * d.x + (q.y - o.y) * d.y) / l < .35f) continue;
            shove(e, vec(d.x * 20, d.y * 20, 7)), n++;
        }
        shake("JOLT_SHAKE", .6f);
        if (!n) note("Nothing in front of you");
    } else if (a == "blackhole") { BH.until = now + 6000; BH.p = vec(o.x + d.x * 16, o.y + d.y * 16, o.z + 5); shake("VIBRATE_SHAKE", .5f); }
    else if (a == "meteors") { MET.until = now + 12000; MET.next = 0; }
    else if (a == "hero") {
        if (car().valid()) return note("Get out of the vehicle first"), true;
        stopDance(); safe(true); H.phase = 1; H.at = now;
        knock(p, 3000);  // on their feet the game holds the player down
        g_shoves.push_back({p, vec(d.x * 9, d.y * 9, 24), now + 900, now, 0});
    } else if (a == "cannonball") {
        if (car().valid()) return note("Get out of the vehicle first"), true;
        stopDance(); safe(true); H.phase = 3; H.at = now;
        knock(p, 4000);
        g_shoves.push_back({p, vec(d.x * 32, d.y * 32, 14 + std::max(0.f, d.z) * 20), now + 900, now, 0});
    } else if (a == "fall") { stopDance(); knock(p, 2500); }
    else if (a == "skydive") {
        if (car().valid()) return note("Get out of the vehicle first"), true;
        stopDance(); safe(true); H.phase = 4; H.at = now; H.drop = o.z + 500;
        g_back.push_back(o);
        ENTITY::SET_ENTITY_COORDS_NO_OFFSET(p, vec(o.x, o.y, o.z + 500), FALSE, FALSE, FALSE, 0.f);
        TASK::TASK_SKY_DIVE(p, FALSE);
    } else if (a == "becomeaimed") {
        const Ped t = aimed(0, 60);
        if (!t.valid()) note("Look at someone first"); else note(turnInto(t) ? "You are them now. Saving waits until you are yourself" : "The game refused that");
    } else if (a == "myself") myself();
    else if (a == "flee") { for (auto& e : around(45, true, false)) TASK::TASK_FLEE_PED(e, p, 100, 15000); }
    else if (a == "cower") { for (auto& e : around(25, true, false, 30)) if (PED::IS_PED_HUMAN(e)) TASK::TASK_COWER(e, 8000, p, 0); }
    else if (a == "launchpeople") { for (auto& e : around(40, true, false)) shove(e, vec(rnd(-3, 3), rnd(-3, 3), rnd(14, 22)), 5000); }
    else if (a == "domino") { int i = 0; for (auto& e : around(50, true, false)) g_later.push_back({e, now + 140u * static_cast<unsigned>(++i), 0}); }
    else if (a == "riot") {
        auto w = around(50, true, false, 40);
        w.erase(std::remove_if(w.begin(), w.end(), [](Entity e) { return !PED::IS_PED_HUMAN(e); }), w.end());
        if (w.size() < 2) return note("Not enough people here"), true;
        for (size_t i = 0; i < w.size(); i++) {
            PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(w[i], TRUE);  // or they run from each other
            for (int x : {5, 46}) PED::SET_PED_COMBAT_ATTRIBUTES(w[i], x, TRUE);
            TASK::TASK_COMBAT_PED(w[i], w[(i ^ 1) < w.size() ? i ^ 1 : 0], 0, 16, 0, 0);
        }
    } else if (a == "launchtraffic") { for (auto& e : around(60, false, true)) { shove(e, vec(rnd(-4, 4), rnd(-4, 4), rnd(12, 20))); ENTITY::SET_ENTITY_ANGULAR_VELOCITY(e, vec(rnd(-3, 3), rnd(-3, 3), rnd(-2, 2))); } }
    else if (a == "blowup") { int i = 0; for (auto& e : around(60, false, true, 15)) g_later.push_back({e, now + 250u * static_cast<unsigned>(++i), 1}); }
    else if (a == "roll") { if (needCar(v)) { const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(v); const float s = std::max(6.f, ENTITY::GET_ENTITY_SPEED(v)); ENTITY::SET_ENTITY_VELOCITY(v, vec(f.x * s, f.y * s, 7.5f)); ENTITY::SET_ENTITY_ANGULAR_VELOCITY(v, vec(f.x * 4.4f, f.y * 4.4f, 0)); } }
    else if (a == "doors") { if (needCar(v)) { static bool open; open = !open; if (open) for (int i = 0; i < 6; i++) VEHICLE::SET_VEHICLE_DOOR_OPEN(v, i, FALSE, FALSE); else VEHICLE::SET_VEHICLE_DOORS_SHUT(v, FALSE); } }
    else return false;
    return true;
}

void funSwitched(int i, bool on) {
    const Ped p = me();
    switch (i) {
    case DRUNK: PED::_SET_PED_DRUNKNESS(p, on, on ? 1.f : 0.f); if (on) shake("DRUNK_SHAKE", 1.6f); else CAM::STOP_GAMEPLAY_CAM_SHAKING(TRUE); break;
    case QUAKE: if (on) shake("LARGE_EXPLOSION_SHAKE", .3f); else CAM::STOP_GAMEPLAY_CAM_SHAKING(TRUE); break;
    case THUNDER: {
        static std::string before;
        if (on) { before = g_weather; MISC::SET_WEATHER_TYPE(joaat("THUNDER"), TRUE, TRUE, TRUE, 0.f, TRUE, FALSE); }
        else if (before.empty()) MISC::CLEAR_WEATHER_TYPE_PERSIST(); else setWeather();
        break;
    }
    case ALLSHAPES: if (on && !g_shape) note("Pick a body shape too"); if (!on) { for (auto& x : g_shaped) pedBoneTransformClear(x, 0); g_shaped.clear(); } break;
    case FOLLOWERS:
        for (auto& x : g_pals) if (here(x)) { PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(x, FALSE); TASK::CLEAR_PED_TASKS(x, TRUE, FALSE); TASK::TASK_WANDER_STANDARD(x, 10.f, 10); }
        g_pals.clear();
        break;
    case RAINCARS: case RAINPETS: if (!on && !F[RAINCARS].on && !F[RAINPETS].on) { for (auto& e : g_rain) remove(e); g_rain.clear(); } break;
    }
}

void tickFun() {
    const Ped p = me();
    if (!p.valid()) return;
    const ULONGLONG now = GetTickCount64();
    const Vector3 o = at(p), d = camera();
    const float s = dt();
    static ULONGLONG t100, t300, t1000;
    const bool f100 = now - t100 >= 100, f300 = now - t300 >= 300, f1000 = now - t1000 >= 1000;
    if (f100) t100 = now;
    if (f300) t300 = now;
    if (f1000) t1000 = now;
    tickShoves();
    tickShapes();
    tickLook();
    // Slow motion
    static float scale = 1;
    const float want = F[BULLETTIME].on && aiming() ? std::min(.3f, g_slowmo) : g_slowmo;
    if (want != scale || (want != 1 && f1000)) { MISC::SET_TIME_SCALE(want); scale = want; }
    g_timeScale = scale;
    if (g_self.valid()) {
        holdGameSaves(3000);
        if (!here(p)) myself();   // died as someone else
    }
    if (g_ghost && f300) ENTITY::SET_ENTITY_ALPHA(p, g_ghost == 1 ? 130 : 50, FALSE);

    if (F[ONEPUNCH].on) for (auto& e : near_(0, 5, o)) if (someone(e) && ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(e, p, TRUE, FALSE)) {
        const Vector3 q = at(e);
        const float l = std::max(.5f, dist(q, o));
        shove(e, vec((q.x - o.x) / l * 26, (q.y - o.y) / l * 26, 11), 5000);
        ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(e);
        shake("JOLT_SHAKE", 1.f);
    }
    if (F[FIRETRAIL].on && f300 && ENTITY::GET_ENTITY_SPEED(mover()) > 2.5f) {
        const Vector3 b = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(mover(), vec(0, car().valid() ? -4.5f : -2.2f, 0));
        float z = b.z;
        floorAt(b, &z);
        static std::deque<Vector3> fires;
        fires.push_back(vec(b.x, b.y, z));
        FIRE::START_SCRIPT_FIRE(fires.back(), 1.f, 0, 0.f, 0);
        if (fires.size() > 24) { FIRE::STOP_FIRE_IN_RANGE(fires.front(), 1.2f); fires.pop_front(); }
    }
    if (F[TORNADO].on && f100) for (auto& e : around(40, true, true, 18)) {
        const Vector3 q = at(e);
        const float x = q.x - o.x, y = q.y - o.y, l = std::max(1.f, std::sqrt(x * x + y * y)), in = (l - 12) * .9f, h = q.z - o.z;
        shove(e, vec(-y / l * 17 - x / l * in, x / l * 17 - y / l * in, h > 22 ? -4.f : 7.f));
    }
    if (F[GRAVGUN].on) {
        if (aiming()) {
            if (!g_held.valid() && now > g_heldRest) { g_held = aimed(0, 45); if (!g_held.valid()) g_held = aimed(1, 45); }
            if (g_held.valid() && here(g_held)) {
                const bool c = !isPed(g_held);
                const Vector3 q = at(g_held), t = vec(o.x + d.x * (c ? 9 : 5), o.y + d.y * (c ? 9 : 5), o.z + 1.2f + d.z * 6);
                if (PED::IS_PED_SHOOTING(p) || down(VK_LBUTTON)) { shove(g_held, vec(d.x * 45, d.y * 45, d.z * 45 + 5), 5000); g_held = Entity{}; g_heldRest = now + 900; }
                else shove(g_held, vec((t.x - q.x) * 6, (t.y - q.y) * 6, (t.z - q.z) * 6 + .4f), 1500);
            } else g_held = Entity{};
        } else g_held = Entity{};
    }
    if (F[LOWGRAV].on) {
        struct Was { Entity e; Vector3 p; float vz; };
        static std::vector<Was> was;
        std::vector<Was> n;
        auto one = [&](Entity e) {
            const Vector3 q = at(e);
            float z = 1e9f;  // the speed upwards it was given last, while it flies
            for (auto& w : was) if (w.e == e && s > .001f) {
                const Vector3 v = vec((q.x - w.p.x) / s, (q.y - w.p.y) / s, (q.z - w.p.z) / s);
                if (ENTITY::IS_ENTITY_IN_AIR(e) && std::abs(v.z) < 60 && ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(e, TRUE) > 1.4f) {
                    // Counted on from the last frame: what is measured jumps about too much. Something hit or threw it: from there.
                    z = (std::abs(v.z - w.vz) < 4 ? w.vz : v.z) - 1.6f * s;
                    ENTITY::SET_ENTITY_VELOCITY(e, vec(v.x, v.y, z + 4.9f * s));  // the game takes half a frame of its own pull off again
                }
            }
            n.push_back({e, q, z});
        };
        one(mover());
        for (auto& e : around(40, false, true, 25)) one(e);
        was = n;
        if (PED::IS_PED_JUMPING(p) && f100 && !T[SUPERJUMP].on) { const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(p); ENTITY::SET_ENTITY_VELOCITY(p, vec(f.x * 5, f.y * 5, 7)); }
    }
    if (F[FOLLOWERS].on && f1000) {
        for (size_t i = g_pals.size(); i--;) if (!here(g_pals[i]) || dist(at(g_pals[i]), o) > 90) g_pals.erase(g_pals.begin() + static_cast<long>(i));
        for (auto& e : around(18, true, false)) {
            if (g_pals.size() >= 12) break;
            if (std::find(g_pals.begin(), g_pals.end(), e) != g_pals.end() || !PED::IS_PED_HUMAN(e) || ofTheStory(e)) continue;
            const float i = static_cast<float>(g_pals.size());
            PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
            TASK::TASK_FOLLOW_TO_OFFSET_OF_ENTITY(e, p, vec(std::fmod(i, 4.f) * 1.3f - 2.f, -1.8f - std::floor(i / 4) * 1.4f, 0), 3.f, -1, 2.5f, TRUE, FALSE, FALSE, FALSE, FALSE);
            g_pals.push_back(e);
        }
    }

    // Vehicles
    const Vehicle v = car();
    static float turn;
    turn += s * .35f;
    if (F[RAINBOW].on && f100 && v.valid()) paint(v, hue(turn));
    if (F[DISCO].on && f300) {
        static bool flip;
        flip = !flip;
        float k = turn;
        for (auto& e : around(70, false, true, 14)) { paint(e, hue(k += .17f)); VEHICLE::SET_VEHICLE_INDICATOR_LIGHTS(e, flip, !flip); VEHICLE::SET_VEHICLE_LIGHTS(e, flip ? 2 : 1); }
    }
    if (F[BOUNCE].on && v.valid() && VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(v) && ENTITY::GET_ENTITY_SPEED(v) < 9) {
        static ULONGLONG next;
        static bool side;
        if (now > next) { next = now + 620; side = !side; const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(v); const float sp = ENTITY::GET_ENTITY_SPEED(v) * (down('S') ? -1.f : 1.f);
            ENTITY::SET_ENTITY_VELOCITY(v, vec(f.x * sp, f.y * sp, 2.9f)); ENTITY::SET_ENTITY_ANGULAR_VELOCITY(v, side ? vec(f.y * .9f, -f.x * .9f, 0) : vec(f.x * .8f, f.y * .8f, 0)); }
    }
    if (F[NITRO].on && v.valid() && down(VK_SHIFT) && VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(v)) VEHICLE::SET_VEHICLE_FORWARD_SPEED(v, std::min(110.f, ENTITY::GET_ENTITY_SPEED(v) + 26 * s), FALSE);
    if (F[REPULSOR].on && f100) for (auto& e : around(16, false, true, 20)) {
        const Vector3 q = at(e);
        const float l = std::max(1.f, dist(q, o));
        shove(e, vec((q.x - o.x) / l * 20, (q.y - o.y) / l * 20, 6));
    }

    // The world
    if (F[QUAKE].on) {
        if (f1000) shake("LARGE_EXPLOSION_SHAKE", rnd(.15f, .45f));
        if (f300) for (auto& e : around(60, false, true, 25)) if (rand() % 4 == 0) shove(e, vec(rnd(-2, 2), rnd(-2, 2), rnd(1.5f, 3.5f)));
        if (f1000) for (auto& e : around(40, true, false, 25)) if (rand() % 5 == 0) knock(e, 1500);
    }
    if (F[FASTDAYS].on && f100) CLOCK::ADD_TO_CLOCK_TIME(0, 2, 0);
    if (F[THUNDER].on) {
        static ULONGLONG next;
        if (now > next) {
            next = now + static_cast<ULONGLONG>(rnd(900, 2600));
            const float a = rnd(0, 6.283f), r = rnd(18, 55);
            Vector3 q = vec(o.x + std::cos(a) * r, o.y + std::sin(a) * r, o.z);
            floorAt(vec(q.x, q.y, q.z + 30), &q.z);
            MISC::_FORCE_LIGHTNING_FLASH_AT_COORDS(q);
            FIRE::ADD_EXPLOSION(q, 2, .6f, TRUE, FALSE, .3f);
        }
    }
    if (F[RAINCARS].on || F[RAINPETS].on) {
        static ULONGLONG next;
        if (now > next) {
            next = now + 1100;
            const bool cars = F[RAINCARS].on && (!F[RAINPETS].on || rand() % 2);
            const auto& l = cars ? g_castCars : g_castAnimals;
            if (!l.empty()) {
                const float a = rnd(0, 6.283f), r = rnd(9, 30);
                const Vector3 q = vec(o.x + std::cos(a) * r, o.y + std::sin(a) * r, o.z + (cars ? 32.f : 14.f));
                const uint64_t k = l[static_cast<size_t>(rand()) % l.size()];
                Entity e{};
                if (cars ? spawnVehicle(k, q, a, &e) : spawnPed(k, q, a, &e)) { g_rain.push_back(e); shove(e, vec(rnd(-2, 2), rnd(-2, 2), -6)); }
                while (g_rain.size() > 12) { remove(g_rain.front()); g_rain.pop_front(); }
            }
        }
    }
    if (BH.until) {
        if (now > BH.until) { BH.until = 0; FIRE::ADD_EXPLOSION(BH.p, 2, .2f, TRUE, TRUE, 1.f); for (auto& e : around(45, true, true)) { const Vector3 q = at(e); const float l = std::max(1.f, dist(q, BH.p)); if (l < 25) shove(e, vec((q.x - BH.p.x) / l * 24, (q.y - BH.p.y) / l * 24, 12)); } }
        else if (f100) for (auto& e : around(45, true, true, 45)) { const Vector3 q = at(e); const float k = 2.2f; shove(e, vec(std::clamp((BH.p.x - q.x) * k, -20.f, 20.f), std::clamp((BH.p.y - q.y) * k, -20.f, 20.f), std::clamp((BH.p.z - q.z) * k, -12.f, 14.f))); }
    }
    if (MET.until) {
        if (now > MET.until) MET.until = 0;
        else if (now > MET.next) {
            MET.next = now + 450;
            const float a = rnd(0, 6.283f), r = rnd(14, 50);
            Vector3 q = vec(o.x + std::cos(a) * r, o.y + std::sin(a) * r, o.z);
            floorAt(vec(q.x, q.y, q.z + 30), &q.z);
            FIRE::ADD_EXPLOSION(q, 2, 1.f, TRUE, FALSE, .5f);
        }
    }
    for (size_t i = g_later.size(); i--;) if (now >= g_later[i].at) {
        const Later l = g_later[i];
        g_later.erase(g_later.begin() + static_cast<long>(i));
        if (!here(l.e)) continue;
        if (l.what) VEHICLE::EXPLODE_VEHICLE(l.e, TRUE, FALSE, Entity{}); else knock(l.e, 3500);
    }

    // The player in the air
    if (H.phase) {
        const float up = ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(p, TRUE);
        const ULONGLONG t = now - H.at;
        if (H.phase == 1 && t > 1500) { H.phase = 2; H.at = now; }
        else if (H.phase == 2) {
            if (up > 2.2f && t < 6000) ENTITY::SET_ENTITY_VELOCITY(p, vec(d.x * 12, d.y * 12, -38));
            else { H.phase = 5; H.at = now; TASK::CLEAR_PED_TASKS_IMMEDIATELY(p, TRUE, FALSE); FIRE::ADD_EXPLOSION(at(p), 2, 0.f, TRUE, FALSE, 1.4f); burst(o, 22, 24); }
        } else if (H.phase == 3) { if (t > 1500 && !PED::IS_PED_RAGDOLL(p) && up < 2) { H.phase = 5; H.at = now; } else if (t > 20000) H.phase = 5; }
        else if (H.phase == 4) {
            if (up < 160 && t > 1500) PED::FORCE_PED_TO_OPEN_PARACHUTE(p);
            if (up < 25 && up > 2) ENTITY::SET_ENTITY_VELOCITY(p, vec(d.x * 4, d.y * 4, -6));
            if ((t > 3000 && up < 1.6f) || t > 120000) { H.phase = 5; H.at = now; }
        } else if (H.phase == 5 && t > 1500) { H.phase = 0; safe(false); }
        if (H.phase && f300) ENTITY::SET_ENTITY_INVINCIBLE(p, TRUE);
    }
}
bool funSet(const std::string& k, const std::string& rest) {
    const float v = static_cast<float>(atof(rest.c_str()));
    for (int i = 0; i < FUNS; i++) if (k == F[i].id) { const bool on = rest == "1"; if (F[i].on != on) { F[i].on = on; funSwitched(i, on); } return true; }
    if (k == "slowmo") g_slowmo = std::clamp(v, .1f, 1.f);
    else if (k == "shape") setShape(static_cast<int>(v));
    else if (k == "ghost") { g_ghost = static_cast<int>(v); if (!g_ghost) ENTITY::RESET_ENTITY_ALPHA(me()); }
    else if (k == "look") setLook(static_cast<int>(v));
    else return false;
    return true;
}
// Everything in this file off, for the menu's "Everything back to normal".
void calm() {
    stopDance();
    for (int i = 0; i < FUNS; i++) if (F[i].on) { F[i].on = false; funSwitched(i, false); }
    g_slowmo = 1; BH.until = MET.until = 0; g_later.clear();
    setShape(0); setLook(0);
    if (g_ghost) { g_ghost = 0; ENTITY::RESET_ENTITY_ALPHA(me()); }
    CAM::STOP_GAMEPLAY_CAM_SHAKING(TRUE);
    if (g_self.valid()) myself();
    note("Everything is back to normal");
}
