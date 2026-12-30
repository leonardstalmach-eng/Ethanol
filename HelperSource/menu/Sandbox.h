// The sandbox: what Gun.h, Build.h, Tricks.h and Games.h share. Each of them signs up its own switches, values, actions
// and its work per frame here, so EthanolMenu.cpp only knows this file. The names are the ones Menu.swift sends.
struct Switch { const char* id; bool on = false; void (*flip)(bool); Switch(const char* i, void (*f)(bool) = nullptr); };
struct Value { const char* id; float v, rest; void (*set)(float); Value(const char* i, float r, void (*s)(float) = nullptr); };  // rest: the value that means normal
struct Deed { Deed(const char* id, void (*run)()); };
struct Tick { Tick(void (*run)()); };   // every frame, once the player is in the world
struct Calm { Calm(void (*run)()); };   // for "Everything back to normal", after the switches are off and the values at rest
struct Said { Said(const char* word, void (*run)(const std::string& arg, const std::string& rest)); };  // a line of its own from the menu
std::vector<Switch*> g_switches;
std::vector<Value*> g_values;
std::vector<std::pair<std::string, void (*)()>> g_deeds;
std::vector<void (*)()> g_ticks, g_calms;
std::vector<std::pair<std::string, void (*)(const std::string&, const std::string&)>> g_says;
Switch::Switch(const char* i, void (*f)(bool)) : id(i), flip(f) { g_switches.push_back(this); }
Value::Value(const char* i, float r, void (*s)(float)) : id(i), v(r), rest(r), set(s) { g_values.push_back(this); }
Deed::Deed(const char* id, void (*run)()) { g_deeds.push_back({id, run}); }
Tick::Tick(void (*run)()) { g_ticks.push_back(run); }
Calm::Calm(void (*run)()) { g_calms.push_back(run); }
Said::Said(const char* w, void (*run)(const std::string&, const std::string&)) { g_says.push_back({w, run}); }
void turn(Switch& s, bool on) { if (s.on != on) { s.on = on; if (s.flip) s.flip(on); } }
void give(Value& x, float v) { if (x.v != v) { x.v = v; if (x.set) x.set(v); } }

// One line that stays in the corner of the picture until it changes: a score, a speed. "" takes it away.
std::string g_hud;
void hud(const std::string& t) { if (t != g_hud) { g_hud = t; send("hud " + t); } }

// ---- Aiming and keys ----
struct { bool aim = false, held = false, hit = false; } Trig;  // aim: the player aims. held: fires as well. hit: began to in this frame
// Weapon in hand or not: the right mouse button and the left one, or the pad's triggers on foot.
void tickTrig() {
    VhPad s{};
    const bool pad = !car().valid() && getPadState(&s);
    Trig.aim = aiming() || down(VK_RBUTTON) || (pad && s.leftTrigger > 90);
    const bool now = Trig.aim && (down(VK_LBUTTON) || (pad && s.rightTrigger > 90));
    Trig.hit = now && !Trig.held;
    Trig.held = now;
}
// A key that began to go down in this frame. Free in this game: T, Y, Z, B, P and the digits. Ask once a frame at most.
bool tapped(int vk) {
    static bool was[256];
    const bool now = down(vk) && !g_typing, r = now && !was[vk & 255];
    was[vk & 255] = now;
    return r;
}

// ---- What is where ----
struct Ray { bool hit = false; Vector3 p, n; Entity e; };  // e: the person, vehicle or object that was hit, not valid for the ground and buildings
Ray ray(Vector3 a, Vector3 b, Entity skip) {
    Ray r;
    alignas(16) int hit[4] = {};
    alignas(16) float p[4] = {}, n[4] = {};
    alignas(16) Entity e;
    const int h = SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE(a, b, -1, skip, 7);
    if (SHAPETEST::GET_SHAPE_TEST_RESULT(h, reinterpret_cast<Any>(hit), reinterpret_cast<Any>(p), reinterpret_cast<Any>(n), reinterpret_cast<Any>(&e), FALSE) != 2 || !hit[0]) { r.p = b; return r; }
    r.hit = true; r.p = vec(p[0], p[1], p[2]); r.n = vec(n[0], n[1], n[2]);
    if (e.valid() && ENTITY::DOES_ENTITY_EXIST(e) && dist(at(e), r.p) < 40) r.e = e;
    return r;
}
// What the middle of the picture points at, beginning beside the player: nothing between the camera and them counts.
Ray look(float range) {
    const Vector3 c = eye(), d = camera(), o = at(me());
    const float k = std::max(0.f, (o.x - c.x) * d.x + (o.y - c.y) * d.y + (o.z - c.z) * d.z);
    return ray(vec(c.x + d.x * k, c.y + d.y * k, c.z + d.z * k), vec(c.x + d.x * (k + range), c.y + d.y * (k + range), c.z + d.z * (k + range)), mover());
}
Vector3 ahead(float along, float side = 0, float up = 0) { return ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(mover(), vec(side, along, up)); }
// The ground at a spot near the player's own height.
Vector3 onGround(Vector3 p) { float z = p.z; if (floorAt(p, &z)) p.z = z; return p; }

// ---- Making things ----
constexpr uint64_t rotl64(uint64_t x, int r) { return (x << r) | (x >> (64 - r)); }
constexpr uint64_t fmix64(uint64_t k) { k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull; k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull; return k ^ (k >> 33); }
// A model's key from its lower-case name, as the game keys them: the low half of MurmurHash3 x64_128.
constexpr uint64_t modelKey(const char* s) {
    size_t len = 0;
    while (s[len]) len++;
    auto word = [&](size_t o, size_t n) { uint64_t k = 0; for (size_t i = 0; i < n; i++) k |= static_cast<uint64_t>(static_cast<unsigned char>(s[o + i])) << (8 * i); return k; };
    const uint64_t c1 = 0x87C37B91114253D5ull, c2 = 0x4CF5AD432745937Full;
    uint64_t h1 = 0, h2 = 0;
    size_t i = 0;
    for (; i + 16 <= len; i += 16) {
        h1 ^= rotl64(word(i, 8) * c1, 31) * c2; h1 = (rotl64(h1, 27) + h2) * 5 + 0x52DCE729;
        h2 ^= rotl64(word(i + 8, 8) * c2, 33) * c1; h2 = (rotl64(h2, 31) + h1) * 5 + 0x38495AB5;
    }
    const size_t left = len - i;
    if (left > 8) h2 ^= rotl64(word(i + 8, left - 8) * c2, 33) * c1;
    if (left) h1 ^= rotl64(word(i, std::min<size_t>(8, left)) * c1, 31) * c2;
    h1 ^= len; h2 ^= len; h1 += h2; h2 += h1; h1 = fmix64(h1); h2 = fmix64(h2);
    return h1 + h2;
}
constexpr uint64_t operator""_prop(const char* s, size_t n) { char b[96] = "prop_am_"; for (size_t i = 0; i < n && i < 87; i++) b[8 + i] = s[i]; return modelKey(b); }
static_assert("gurney_01a"_prop == 0x69A90EE1885248A2ull && modelKey("banshee") == 0x4892BE1F9E76DE37ull);

// Things that belong together, at most so many: a new one takes the place of the oldest.
struct Pile {
    size_t most;
    std::deque<Entity> e;
    explicit Pile(size_t m) : most(m) {}
    void add(Entity x) { e.push_back(x); while (e.size() > most) { remove(e.front()); e.pop_front(); } }
    void clear() { for (auto& x : e) remove(x); e.clear(); }
    bool has(Entity x) const { return std::find(e.begin(), e.end(), x) != e.end(); }
};
// Making something takes 0.05 to 0.5 seconds in which this script does nothing else. Not valid when the game refused.
enum Kind { PEOPLE, CARS, TOYS };
Entity make(Kind k, uint64_t key, Vector3 p, float heading = 0) {
    Entity e{};
    const bool ok = k == PEOPLE ? spawnPed(key, p, heading, &e) : k == CARS ? spawnVehicle(key, p, heading, &e) : spawnObject(key, p, &e);
    if (!ok) return Entity{};
    if (k == TOYS && heading != 0) ENTITY::SET_ENTITY_ROTATION(e, vec(0, 0, heading), 2, TRUE);
    return e;
}
uint64_t oneOf(const std::vector<uint64_t>& l) { return l.empty() ? 0 : l[static_cast<size_t>(rand()) % l.size()]; }
// The corners of a model's box, from its own origin. The model has to be in the world already (make one first).
bool box(uint64_t key, Vector3* lo, Vector3* hi) {
    alignas(16) float a[4] = {}, b[4] = {};
    nativeInit(0x2FAB58182347222Aull);  // GET_MODEL_DIMENSIONS: natives.h cuts the key to 32 bits
    nativePush64(key); nativePush64(reinterpret_cast<uint64_t>(a)); nativePush64(reinterpret_cast<uint64_t>(b));
    nativeCall();
    *lo = vec(a[0], a[1], a[2]); *hi = vec(b[0], b[1], b[2]);
    return b[2] > a[2];
}

#include "Gun.h"
#include "Build.h"
#include "Tricks.h"
#include "Games.h"

// The player's own gun and clicks stay out of it while the toy gun or build mode is on. The game wants to be told in every
// frame, and making something holds up the main script for a few: so a script of its own does it.
int g_quiet;  // 1 no shots, 2 no clicks either
void quietMain() {
    for (;;) {
        if (g_quiet && me().valid()) {
            PLAYER::DISABLE_PLAYER_FIRING(static_cast<Any>(PLAYER::GET_PLAYER_INDEX()), TRUE);
            if (g_quiet & 2) blockGameInput(VH_BLOCK_MOUSE);
        }
        WAIT(0);
    }
}
void tickSandbox() {
    const bool building = buildMode.on && buildPick.key;
    g_quiet = building && !g_open ? 3 : building || gunMode ? 1 : 0;
    tickTrig();
    for (auto t : g_ticks) t();
}
bool sandboxSet(const std::string& k, const std::string& rest) {
    for (auto s : g_switches) if (k == s->id) { turn(*s, rest == "1"); return true; }
    for (auto x : g_values) if (k == x->id) { give(*x, static_cast<float>(atof(rest.c_str()))); return true; }
    return false;
}
bool sandboxAct(const std::string& a) { for (auto& d : g_deeds) if (a == d.first) { d.second(); return true; } return false; }
bool sandboxLine(const std::string& w, const std::string& arg, const std::string& rest) { for (auto& s : g_says) if (w == s.first) { s.second(arg, rest); return true; } return false; }
std::string sandboxState() {
    std::string s;
    char b[64];
    for (auto x : g_switches) s += std::string(" ") + x->id + "=" + (x->on ? "1" : "0");
    for (auto x : g_values) { snprintf(b, sizeof(b), " %s=%g", x->id, x->v); s += b; }
    return s;
}
void calmSandbox() {
    for (auto x : g_switches) turn(*x, false);
    for (auto x : g_values) give(*x, x->rest);
    for (auto c : g_calms) c();
    hud("");
}
