// Tricks: other sizes, things that stick, riding, walking on air and water, stopped time, winding back, and a full car.
// Every trick keeps a list of what it changed, and gives each of them back when it ends or gets out of reach.
bool trickThere(Entity e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }
uint64_t trickModel(Entity e) { return vh::invoke<uint64_t>(0x6DEF2C9A2589560Cull, e); }  // GET_ENTITY_MODEL: natives.h cuts the key to 32 bits
float trickWrap(float a) { return std::remainder(a, 6.2831853f); }
void trickPlace(Entity e, Vector3 p) { ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, p, FALSE, FALSE, FALSE, 0.f); }
const float TRICK_SOLES = 1.03f;  // a person's origin over the ground they stand on

struct TrickRide {
    Entity e;                     // who or what is ridden
    Ped who;                      // the player's body that sits there
    ULONGLONG at = 0, again = 0, slow = 0;
    float tall = 0, speed = 0, sway = 0;  // tall: from its origin down to the ground
    bool car = false, human = false, taken = false, runs = false, posed = false, glides = false, f = false;
} trickRide;
struct TrickStuck { Entity e, host; Vector3 p; bool clown, dances; };
std::vector<TrickStuck> trickStuck;   // what hangs on the player, their car or their mount
struct TrickStill { Entity e; Vector3 p, v, push; bool held, person; };
std::vector<TrickStill> trickStills;  // what stands still while time does
struct {
    Entity e, who;
    Vector3 lo, hi, at, last, v;
    ULONGLONG next = 0, up = 0;
    float turned = 0, low = TRICK_SOLES, level = 0;  // low: from the walker's origin down to the soles; level: how high they walk
    bool used = false, set = false, boat = false;
} trickFloor;                         // see tickFloor
bool trickWinds();
void trickResume();
bool trickHangs(Entity e) { for (auto& s : trickStuck) if (s.e == e) return true; return false; }
bool trickStands(Entity e) { for (auto& s : trickStills) if (s.e == e) return true; return false; }
// Not the story's, not hanging on something, and in sight: what the toy gun keeps ready is hidden.
bool trickMay(Entity e) {
    if (e == trickRide.e || e == trickFloor.e || trickHangs(e) || ENTITY::IS_ENTITY_ATTACHED(e)) return false;
    return ENTITY::IS_ENTITY_VISIBLE(e) && (!ofTheStory(e) || ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT(e));
}
// shove() forgets people after 0.9 s and would knock them over again too soon, and then the game locks up: those who lie
// there only get the speed. What stands still keeps the push for later.
std::deque<std::pair<Entity, ULONGLONG>> trickKnocked;
void trickShove(Entity e, Vector3 v, int ms = 3500) {
    for (auto& s : trickStills) if (s.e == e) { s.push = v; return; }
    if (!isPed(e)) return shove(e, v);
    const ULONGLONG now = GetTickCount64();
    while (!trickKnocked.empty() && now - trickKnocked.front().second > 1600) trickKnocked.pop_front();
    const bool lies = std::any_of(trickKnocked.begin(), trickKnocked.end(), [&](auto& x) { return x.first == e; });
    if (lies && std::none_of(g_shoves.begin(), g_shoves.end(), [&](auto& x) { return x.e == e; })) return ENTITY::SET_ENTITY_VELOCITY(e, v);
    shove(e, v, ms);
    trickKnocked.push_back({e, now});
}
// A vehicle that was held hangs still until it is made to drive. What it is told in the frame it is let go in can get
// lost, so it is told in the next one as well.
struct TrickStart { Entity e; Vector3 v; int left; };
std::vector<TrickStart> trickStarts;
void trickWake(Entity e, Vector3 v) { trickStarts.push_back({e, v, 2}); }
struct TrickLanding { Entity e; Vector3 p; ULONGLONG at; };
std::vector<TrickLanding> trickLandings;  // toys that were let go: see tickStarts
void tickStarts() {
    for (size_t i = trickStarts.size(); i--;) {
        TrickStart& s = trickStarts[i];
        const bool goes = trickThere(s.e) && !trickHangs(s.e) && !trickStands(s.e);
        if (goes) {
            if (ENTITY::IS_ENTITY_A_VEHICLE(s.e)) VEHICLE::SET_VEHICLE_FORWARD_SPEED(s.e, 1.f, FALSE); else PHYSICS::ACTIVATE_PHYSICS(s.e);
            ENTITY::SET_ENTITY_VELOCITY(s.e, s.v);
        }
        if (!goes || --s.left <= 0) trickStarts.erase(trickStarts.begin() + static_cast<long>(i));
    }
    const ULONGLONG now = GetTickCount64();
    for (size_t i = trickLandings.size(); i--;) if (now > trickLandings[i].at) {
        const TrickLanding l = trickLandings[i];
        trickLandings.erase(trickLandings.begin() + static_cast<long>(i));
        if (!trickThere(l.e) || trickHangs(l.e) || trickStands(l.e) || dist(at(l.e), l.p) > .05f) continue;
        Vector3 lo, hi;  // it didn't fall, so it can't: such a toy is set down
        const Ray under = ray(l.p, vec(l.p.x, l.p.y, l.p.z - 60), l.e);
        if (under.hit && box(trickModel(l.e), &lo, &hi) && l.p.z + lo.z > under.p.z + .05f) trickPlace(l.e, vec(l.p.x, l.p.y, under.p.z - lo.z));
    }
}
// The menu's own objects and those that move, within 60 m. Read at most three times a second: a street has hundreds.
const std::vector<Entity>& trickThings() {
    static Entity all[2048];
    static std::vector<Entity> list;
    static ULONGLONG when;
    const ULONGLONG now = GetTickCount64();
    if (now - when < 300) return list;
    when = now;
    list.clear();
    const Vector3 o = at(me());
    const int n = std::clamp(worldGetAll(VH_WORLD_OBJECTS, all, 2048), 0, 2048);
    for (int i = 0; i < n; i++) {
        const Entity e = all[i];
        if (dist(at(e), o) > 60 || ENTITY::IS_ENTITY_ATTACHED(e)) continue;  // attached: what people hold and wear
        if (ENTITY::GET_ENTITY_SPEED(e) > .5f || ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT(e) || std::find(g_made.begin(), g_made.end(), e) != g_made.end()) list.push_back(e);
    }
    return list;
}

// ---- Sizes ----
struct TrickBody { Ped p; float k = 1, hips = .95f, tall = .95f; bool human = true, three = false, shown = false; };
TrickBody trickMe;
std::vector<TrickBody> trickBodies;
void trickPlain(Ped p) {  // their own size again, and the shape Fun.h gave them
    shapeOf(p, trickThere(p) && (p == me() || std::find(g_shaped.begin(), g_shaped.end(), p) != g_shaped.end()) ? g_shape : 0);
}
// How high the hips are over the soles: 0.95 m for somebody on their feet, less for one who ducks, next to nothing for one
// who lies or swims, or a giant who falls over would hang in the air.
float trickTall(Ped p) { return std::clamp(ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(p, TRUE), .05f, .95f); }  // the same for an animal, which has no such bones
float trickHips(Ped p, float k) {
    if (PED::IS_PED_SWIMMING(p)) return 0;
    auto z = [&](int bone) { return PED::GET_PED_BONE_COORDS(p, bone, vec(0, 0, 0)).z; };
    const float r = (z(56200) - std::min(z(FEET[0]), z(FEET[1]))) / k + .08f;
    return r > .75f ? .95f : std::max(.1f, r);
}
void trickSize(TrickBody& b) {
    const bool emote = D.kind == 2 && onLoan(b.p);  // it moves the root bone itself: then the two that hang from it grow, to 2 at most, or the feet would be in the ground
    const float k = emote ? std::min(b.k, 2.f) : b.human ? b.k : std::min(b.k, 1 + .99f / std::max(.05f, b.hips)), lift = (k - 1) * b.hips, root = std::clamp(lift, -.99f, .99f), rest = emote ? root : std::min(.99f, (lift - root) / k), own = emote ? k : 1;
    if (!emote) pedBoneTransformSet(b.p, 0, 0, 0, root, k, k, k);
    if (emote || rest > .001f) b.three = true;
    if (b.three) for (int t : {56200, 11569}) pedBoneTransformSet(b.p, t, 0, 0, rest, own, own, own);
}
Value trickMine{"mysize", 1};
void tickMySize() {
    TrickBody& b = trickMe;
    const Ped p = me();
    const float want = std::clamp(trickMine.v, .2f, 4.f), s = dt();
    if (b.p.valid() && b.p != p) { trickPlain(b.p); if (trickThere(b.p)) PED::SET_PED_MOVE_RATE_OVERRIDE(b.p, 1.f); b = {}; }  // the player is somebody else now
    if (want == 1 && !b.p.valid()) return;
    if (!b.p.valid()) { b.p = p; b.human = PED::IS_PED_HUMAN(p) != FALSE; if (!b.human) b.tall = trickTall(p); }
    b.k += (want - b.k) * std::min(1.f, s * 7);
    if (std::abs(want - b.k) < .01f) b.k = want;
    if (want == 1 && b.k == 1) { trickPlain(p); b = {}; if (!T[FASTRUN].on) PED::SET_PED_MOVE_RATE_OVERRIDE(p, 1.f); return; }
    const bool foot = onFoot(p) && !trickRide.e.valid();
    b.hips += ((!foot ? 0 : b.human ? trickHips(p, b.k) : b.tall) - b.hips) * std::min(1.f, s * 8);  // on a seat they grow about their seat
    trickSize(b);
    if (b.k <= 1.1f || !foot) return;
    PED::SET_PED_MOVE_RATE_OVERRIDE(p, 1 + (b.k - 1) * .2f);  // longer legs, or the feet slide
    static ULONGLONG when;
    const ULONGLONG now = GetTickCount64();
    const float v = b.k < 2.4f || now - when < 120 ? 0 : ENTITY::GET_ENTITY_SPEED(p);
    if (v < 2.5f) return;
    when = now;  // a giant who runs kicks away who stands in the way, and in a sprint the cars too
    const Vector3 o = at(p), f = ENTITY::GET_ENTITY_FORWARD_VECTOR(p);
    for (auto& e : around(b.k * .6f + 1.6f, true, v > 4.5f, 8)) {
        const Vector3 q = at(e);
        const float x = q.x - o.x, y = q.y - o.y, l = std::max(.5f, std::sqrt(x * x + y * y));
        if (trickHangs(e) || (x * f.x + y * f.y) / l < .2f || (isPed(e) && l > b.k * .6f + .4f)) continue;
        trickShove(e, vec(f.x * 9 + x / l * 5, f.y * 9 + y / l * 5, 5));
        shake("JOLT_SHAKE", .35f);
    }
}
Switch trickAll{"allsizes", [](bool on) { if (!on) { for (auto& b : trickBodies) trickPlain(b.p); trickBodies.clear(); } }};
void tickSizes() {
    if (!trickAll.on) return;
    static ULONGLONG when;
    static size_t turn;
    const ULONGLONG now = GetTickCount64();
    if (now - when > 500) {
        when = now;
        const Vector3 o = at(me());
        const int lent = D.kind == 2 ? static_cast<int>(D.who.size()) * 16 : trickRide.e.valid() ? 16 : 0;  // to an emote or the rider
        const int most = F[ALLSHAPES].on && g_shape ? 10 : std::clamp(57 - lent, 0, 42);                    // 64 changed bones in the whole world
        int bones = 0;
        for (size_t i = trickBodies.size(); i--;) {
            const Ped p = trickBodies[i].p;
            if (bones < most && trickThere(p) && p != me() && onFoot(p) && dist(at(p), o) < 60) { bones += trickBodies[i].k > 2 ? 3 : 1; continue; }
            trickPlain(p);
            trickBodies.erase(trickBodies.begin() + static_cast<long>(i));
        }
        for (auto& e : near_(0, 45, o)) {
            if (bones >= most) break;
            if (std::find_if(trickBodies.begin(), trickBodies.end(), [&](auto& b) { return b.p == e; }) != trickBodies.end() || !someone(e) || !onFoot(e) || !ENTITY::DOES_ENTITY_HAVE_DRAWABLE(e)) continue;
            static const float SIZES[] = {.35f, .45f, .55f, .65f, 1.4f, 1.6f, 1.8f, 2, 2, 3.2f};  // up to 2 takes one bone, more takes three
            TrickBody b;
            b.p = e; b.k = SIZES[fmix64(e.a ^ (e.b << 7)) % 10];  // the same person always gets the same size
            b.human = PED::IS_PED_HUMAN(e) != FALSE;
            if (!b.human) b.hips = trickTall(e);
            bones += b.k > 2 ? 3 : 1;
            trickBodies.push_back(b);
        }
    }
    int n = 0;
    for (auto& b : trickBodies) if (!b.shown && n < 12 && trickThere(b.p)) { b.shown = true; trickSize(b); n++; }
    for (size_t i = std::min<size_t>(4, trickBodies.size()); i--;) {  // who fell over meanwhile, a few each frame
        TrickBody& b = trickBodies[turn++ % trickBodies.size()];
        if (!b.shown || !trickThere(b.p)) continue;
        if (b.human) b.hips = trickHips(b.p, b.k);
        trickSize(b);
    }
}

// ---- What hangs on something ----
int trickParty;  // the clip the passengers dance
void trickLoose(const TrickStuck& s, float power) {
    if (!trickThere(s.e)) return;
    if (ENTITY::IS_ENTITY_ATTACHED(s.e)) ENTITY::DETACH_ENTITY(s.e, TRUE, TRUE);
    ENTITY::SET_ENTITY_COLLISION(s.e, TRUE, TRUE, FALSE);
    if (s.dances) stopClip(s.e, CLIPS[trickParty]);
    if (s.clown) PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(s.e, FALSE);
    if (ENTITY::IS_ENTITY_AN_OBJECT(s.e)) trickLandings.push_back({s.e, at(s.e), GetTickCount64() + 500});
    if (power <= 0) { if (!isPed(s.e)) trickWake(s.e, vec(0, 0, -1)); return; }
    const Vector3 p = at(s.e), h = trickThere(s.host) ? at(s.host) : p;
    const float x = p.x - h.x + rnd(-.2f, .2f), y = p.y - h.y + rnd(-.2f, .2f), l = std::max(.3f, std::sqrt(x * x + y * y));
    trickShove(s.e, vec(x / l * power, y / l * power, power * rnd(.4f, .8f)));
}
void trickDrop(bool clowns, float power) {
    std::vector<TrickStuck> all;
    all.swap(trickStuck);
    for (auto& s : all) if (s.clown != clowns) trickStuck.push_back(s); else trickLoose(s, power);
}
void trickFree(Entity e) {
    if (!trickThere(e)) return;
    ENTITY::FREEZE_ENTITY_POSITION(e, FALSE);
    if (isPed(e)) PED::SET_PED_MOVE_RATE_OVERRIDE(e, 1.f);
}
// Nobody can be frozen and carried at once, or hang on two things.
void trickTake(Entity e) {
    for (size_t i = trickStuck.size(); i--;) if (trickStuck[i].e == e) { const TrickStuck s = trickStuck[i]; trickStuck.erase(trickStuck.begin() + static_cast<long>(i)); trickLoose(s, 0); }
    for (size_t i = trickStills.size(); i--;) if (trickStills[i].e == e) { const TrickStill s = trickStills[i]; trickStills.erase(trickStills.begin() + static_cast<long>(i)); trickFree(e); if (s.held && !s.person) trickWake(e, s.v); }
}
// Does e carry host already? Things that hang on each other in a ring would hang the game.
bool trickRing(Entity e, Entity host) {
    for (int i = 0; i < 8 && trickThere(host); i++) { if (host == e) return true; host = ENTITY::GET_ENTITY_ATTACHED_TO(host); }
    return false;
}
void trickHang(Entity e, Entity host, Vector3 p, Vector3 turned, bool clown) {
    trickTake(e);
    if (trickRing(e, host)) return;
    if (!isPed(e)) g_shoves.erase(std::remove_if(g_shoves.begin(), g_shoves.end(), [&](auto& x) { return x.e == e; }), g_shoves.end());
    ENTITY::ATTACH_ENTITY_TO_ENTITY(e, host, 0, p, turned, FALSE, FALSE, FALSE, FALSE, 2);
    trickStuck.push_back({e, host, p, clown, false});
}
Switch trickSticky{"sticky", [](bool on) { if (!on) trickDrop(false, 13); }};
void trickTouch() {
    const Ped p = me();
    const Entity host = trickRide.e.valid() ? trickRide.e : mover();
    const bool drives = ENTITY::IS_ENTITY_A_VEHICLE(host) != FALSE;
    int n = 0, fresh = 0;
    for (auto& s : trickStuck) n += !s.clown;
    const Vector3 LO = vec(-.35f, -.35f, -1), HI = vec(.35f, .35f, .8f);  // somebody on their feet
    Vector3 lo = LO, hi = HI, a, b;
    if (n >= 30 || (host != p && !box(trickModel(host), &lo, &hi))) return;
    const Vector3 o = at(host);
    const float turned = ENTITY::GET_ENTITY_HEADING(host), reach = std::min(5.f, ENTITY::GET_ENTITY_SPEED(host) * .1f);
    auto one = [&](Entity e, bool person, Vector3 l, Vector3 r) {  // l, r: the corners of its box
        Vector3 q = ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS(host, at(e));
        const float h = trickWrap(ENTITY::GET_ENTITY_HEADING(e) - turned), c = std::abs(std::cos(h)), s = std::abs(std::sin(h)), ex = (r.x - l.x) / 2, ey = (r.y - l.y) / 2;
        const float mx = ex * c + ey * s, my = ex * s + ey * c, wide = std::sqrt(q.x * q.x + q.y * q.y);
        if (wide > (drives ? hi.y + 7 + reach : 2.6f) || q.z < lo.z - 1.2f || q.z > hi.z + 1.5f) return;
        const bool body = q.x > lo.x - mx - .3f && q.x < hi.x + mx + .3f && q.y > lo.y - my - .3f && q.y < hi.y + my + .3f + reach;
        bool more = false;  // or it touches something that sticks already: the clump grows
        for (auto& x : trickStuck) more |= x.host == host && !x.clown && dist(x.p, q) < .5f + std::min(ex, ey) + (drives ? .9f : .1f);
        if (!body && !more) return;
        if (person) {
            if (drives && body) q = vec(std::clamp(q.x, lo.x - .1f, hi.x + .1f), std::clamp(q.y, lo.y - .1f, hi.y + .1f), lo.z + TRICK_SOLES + rnd(.1f, .7f));
            else { const float k = body ? .45f / std::max(.45f, wide) : .85f; q = vec(q.x * k, q.y * k, q.z + rnd(-.1f, .8f)); }
        } else if (body) q = vec(std::clamp(q.x, lo.x - mx + .2f, hi.x + mx - .2f), std::clamp(q.y, lo.y - my + .2f, hi.y + my - .2f), q.z + .15f);
        const float room = person ? .3f : std::min(1.4f, std::min(ex, ey) * 1.4f);
        for (int t = 0; t < 4; t++) for (auto& x : trickStuck) if (x.host == host && dist(x.p, q) < room) q.z += room;  // on top of who sticks there
        trickHang(e, host, q, vec(person ? rnd(-.45f, .45f) : 0, person ? rnd(-.45f, .45f) : 0, h), false);
        shake("JOLT_SHAKE", .2f);
        n++; fresh++;
    };
    auto room = [&] { return n < 30 && fresh < 6; };
    for (auto& e : near_(0, drives ? 13.f : 3.2f, o)) if (room() && someone(e) && onFoot(e) && !onLoan(e) && trickMay(e)) one(e, true, LO, HI);
    if (drives) for (auto& e : near_(1, 15, o)) if (room() && e != host && e != car() && trickMay(e) && box(trickModel(e), &a, &b)) one(e, false, a, b);
    for (auto& e : trickThings()) {
        if (!room() || !trickThere(e) || dist(at(e), o) > (drives ? 10.f : 3.f) || !trickMay(e) || ENTITY::GET_ENTITY_COLLISION_DISABLED(e) || !box(trickModel(e), &a, &b)) continue;  // no collision: only shown, not put down yet
        if (std::max({b.x - a.x, b.y - a.y, b.z - a.z}) < 3.4f) one(e, false, a, b);  // not the ramp or the road under the wheels
    }
}
void tickStuck() {
    if (trickStuck.empty() && !trickSticky.on) return;
    static ULONGLONG when;
    const ULONGLONG now = GetTickCount64();
    if (now - when < 100) return;
    when = now;
    const Ped p = me();
    const Vector3 o = at(p);
    const Clip& c = CLIPS[trickParty];
    bool asked = false, ready = false;
    for (size_t i = trickStuck.size(); i--;) {
        TrickStuck& s = trickStuck[i];
        const bool held = trickThere(s.e) && ENTITY::IS_ENTITY_ATTACHED(s.e);
        const bool stays = here(s.host) && (ENTITY::IS_ENTITY_A_VEHICLE(s.host) ? dist(at(s.host), o) < 90 : s.host == p || s.host == trickRide.e);
        if (!held || !stays) { const TrickStuck x = s; trickStuck.erase(trickStuck.begin() + static_cast<long>(i)); trickLoose(x, held ? 7.f : 0.f); continue; }
        if (!s.clown || s.dances || !here(s.e) || !PED::IS_PED_HUMAN(s.e)) continue;
        if (!asked) { asked = true; ready = STREAMING::HAS_ANIM_DICT_LOADED(static_cast<int>(c.dict)) != FALSE; if (!ready) STREAMING::REQUEST_ANIM_DICT(static_cast<int>(c.dict)); }
        if (ready) { s.dances = true; playClip(s.e, c, 0, 1, true, .2f); }
    }
    if (trickSticky.on && here(p) && !G.phase) trickTouch();
}
// Everybody around onto the roof, the bonnet, the boot and the sides; without a car a tower of them on the shoulders.
// They dance there. The same again lets them go.
Deed trickClowns{"clowncar", [] {
    const Entity m = mover();
    const Vehicle v = car();
    bool was = false;
    for (auto& s : trickStuck) was |= s.clown && s.host == m;
    trickDrop(true, was ? 7.f : 0.f);
    if (was) return;
    struct Spot { float x, y, z, turned; };  // parts of the car's box, left to right, back to front and up
    static const Spot SPOTS[] = {{.3f, .5f, 1, 0}, {.7f, .5f, 1, 0}, {-.12f, .5f, .2f, -1.57f}, {1.12f, .5f, .2f, 1.57f}, {.3f, .82f, .62f, 0}, {.7f, .82f, .62f, 0}, {.3f, .12f, .68f, 3.14f}, {.7f, .12f, .68f, 3.14f},
        {.5f, .4f, 1, 3.14f}, {-.12f, .36f, .2f, -1.57f}, {1.12f, .36f, .2f, 1.57f}, {-.12f, .64f, .2f, -1.57f}, {1.12f, .64f, .2f, 1.57f}, {.5f, .6f, 1, 0}, {.5f, .02f, .3f, 0}, {.5f, .92f, .55f, 0}};
    Vector3 lo, hi;
    if (v.valid() && !box(trickModel(v), &lo, &hi)) return note("Nobody wants to ride on this one");
    const size_t most = v.valid() ? 16 : 8;
    trickParty = rand() % 24;
    size_t i = 0;
    auto all = around(40, true, false, 60);
    // Nobody about: six come along.
    if (std::count_if(all.begin(), all.end(), [](Entity e) { return trickMay(e) && !onLoan(e); }) < 3)
        for (int n = 0; n < 6; n++) if (const Ped e = make(PEOPLE, oneOf(g_cast), at(m)); e.valid()) all.push_back(e);
    for (auto& e : all) {
        if (i >= most) break;
        if (!trickMay(e) || onLoan(e)) continue;
        const Spot& s = SPOTS[i];
        trickTake(e);
        PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
        TASK::CLEAR_PED_TASKS_IMMEDIATELY(e, TRUE, FALSE);
        if (v.valid()) trickHang(e, v, vec(lo.x + s.x * (hi.x - lo.x), lo.y + s.y * (hi.y - lo.y), lo.z + s.z * (hi.z - lo.z) + TRICK_SOLES), vec(0, 0, s.turned), true);
        else trickHang(e, m, vec(rnd(-.05f, .05f), rnd(-.05f, .05f), 1.48f * (trickMe.k + static_cast<float>(i))), vec(0, 0, rnd(-.5f, .5f)), true);  // from shoulder to shoulder
        i++;
    }
    if (!i) note("Nobody near enough");
}};

// ---- Riding ----
// A rider with one arm in the air, as turns on the emotes' still frame (made with emotes/rig.py), and where it sways to.
struct TrickSeat { int tag; float a[3], b[3]; };
const TrickSeat TRICK_SEAT[] = {{0, {4, 1, 0}, {-6, 1, 0}}, {14411, {-1, -3, -6}, {0, 1, 6}}, {14414, {-1, -2, -5}, {0, 2, 6}}, {14283, {8, -5, 28}, {3, -12, -15}}, {65478, {-24, 17, 46}, {-27, 11, 56}}, {6884, {44, -15, 77}, {44, -8, 85}},
    {46065, {107, 27, 123}, {95, -10, 125}}, {55120, {-1, 0, -58}, {-1, 0, -58}}, {45454, {14, -30, 18}, {14, -30, 18}}, {43312, {-2, 0, -63}, {-2, 0, -63}}, {33646, {1, 43, -8}, {1, 43, -8}},
    {37873, {23, 34, 28}, {23, 34, 28}}, {53675, {-2, 0, 30}, {-2, 0, 30}}, {34606, {35, -23, 7}, {35, -23, 7}}, {54187, {-2, 0, 0}, {-2, 0, 0}}, {22798, {3, 20, 8}, {3, 20, 8}}};
const size_t TRICK_SWAYS = 7;  // only the first ones move
// While riding, these keys are kept from the game, or the player would run on the spot and get into cars. down() doesn't
// see a key that is kept from the game either, so their presses are counted here.
const int TRICK_KEYS[] = {'W', 'A', 'S', 'D', 'F', VK_SPACE};
bool trickKeys[256];
void trickKey(DWORD vk, WORD, BYTE, BOOL, BOOL, BOOL, BOOL up) { if (vk < 256) trickKeys[vk] = !up; }
float trickHeld(int vk) { return !g_typing && (trickKeys[vk] || pretended(vk)) ? 1.f : 0.f; }
void trickGetOff(bool aside) {
    const TrickRide r = trickRide;
    if (!r.e.valid()) return;
    trickRide = TrickRide{};
    keyboardHandlerUnregister(trickKey);
    pedBoneRotationClear(r.who, 0);
    if (trickThere(r.who)) {
        if (ENTITY::IS_ENTITY_ATTACHED(r.who)) ENTITY::DETACH_ENTITY(r.who, TRUE, TRUE);
        ENTITY::SET_ENTITY_COLLISION(r.who, TRUE, TRUE, FALSE);
        if (r.posed && !onLoan(r.who)) stopClip(r.who, STILL);  // an emote stands on the same clip
        if (aside && trickThere(r.e)) {  // beside it, on the side where there is room
            Vector3 lo, hi;
            const float wide = r.car && box(trickModel(r.e), &lo, &hi) ? hi.x + .7f : 1.1f, soles = at(r.e).z - r.tall;
            auto spot = [&](float x) { return ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(r.e, vec(x, 0, .3f)); };
            const Vector3 to_ = spot(ray(spot(-wide / 2), spot(-wide - .3f), r.e).hit ? wide : -wide), g = onGround(to_);
            trickPlace(r.who, vec(to_.x, to_.y, (g.z < soles - 3 ? soles : g.z) + TRICK_SOLES));
        }
    }
    if (r.car || !here(r.e)) return;
    PED::SET_PED_MOVE_RATE_OVERRIDE(r.e, 1.f);
    PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(r.e, FALSE);
    TASK::CLEAR_PED_TASKS(r.e, TRUE, FALSE);
    if (here(me())) TASK::TASK_FLEE_PED(r.e, me(), 100, 15000);  // enough of that
}
Deed trickSit{"ride", [] {
    if (trickRide.e.valid()) return trickGetOff(true);
    const Ped p = me();
    if (car().valid()) return note("Get out of the vehicle first");
    auto fits = [](Entity e) { return here(e) && (isPed(e) ? someone(e) && onFoot(e) && trickMay(e) : ENTITY::IS_ENTITY_A_VEHICLE(e) != FALSE); };
    Entity e = look(45).e;
    if (here(e) && isPed(e) && !onFoot(e)) e = PED::GET_VEHICLE_PED_IS_USING(e, FALSE);
    if (!fits(e)) e = aimed(0, 30);
    if (!fits(e)) e = aimed(1, 30);
    if (!fits(e)) for (auto& x : around(7, true, true, 20)) if (fits(x)) { e = x; break; }  // or just the nearest
    if (!fits(e)) return note("Look at a person, an animal or a car");
    trickResume();
    trickTake(e);
    if (trickRing(p, e)) return note("That one hangs on you");
    stopDance();
    TrickRide r;
    r.e = e; r.who = p; r.at = GetTickCount64();
    r.car = !isPed(e); r.human = !r.car && PED::IS_PED_HUMAN(e);
    const Vector3 o = at(e);
    float z = o.z - .5f, k = 1, back = .45f;  // back: what the player sits on, over its origin; a person's shoulders
    floorAt(o, &z);
    r.tall = r.human ? TRICK_SOLES : std::clamp(o.z - z, .05f, 1.6f);
    for (auto& b : trickBodies) if (b.p == e) k = b.k;
    if (!r.human) {
        Vector3 lo, hi;
        back = box(trickModel(e), &lo, &hi) ? hi.z * (r.car ? 1.f : .7f) : .5f;
        if (r.car) {  // the roof itself, or the seats where there is none
            const Vector3 top = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, vec(0, 0, back + .5f));
            const Ray x = ray(top, o, p);
            if (x.hit && x.e == e) back += .5f - dist(top, x.p);
        } else if (PED::GET_PED_BONE_INDEX(e, 14411) > 0) {  // an animal's back is where its spine is, not at the ears
            const float s = PED::GET_PED_BONE_COORDS(e, 14411, vec(0, 0, 0)).z - o.z;
            if (std::abs(s) < 3) back = (s + r.tall) / k - r.tall + .12f;
        }
    }
    if (!r.car) PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
    else if (ENTITY::GET_ENTITY_SPEED(e) < .5f && !VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(e)) trickWake(e, vec(0, 0, -1));  // one that hangs in the air
    ENTITY::ATTACH_ENTITY_TO_ENTITY(p, e, 0, vec(0, r.human ? -.12f * k : 0, (back + r.tall) * k - r.tall + .13f + .11f * trickMe.k), vec(0, 0, 0), FALSE, FALSE, FALSE, FALSE, 2);
    for (int vk : TRICK_KEYS) trickKeys[vk] = down(vk);
    keyboardHandlerRegister(trickKey);
    r.f = trickHeld('F') > 0;
    trickRide = r;
    note("WASD and shift steer, F gets off");
}};
// A person or animal: turned by hand, so that it obeys at once, and running by itself. Animals are pushed along as well.
void trickSteer(bool any, bool fast, float want, float s, ULONGLONG now) {
    TrickRide& r = trickRide;
    float h = ENTITY::GET_ENTITY_HEADING(r.e);
    if (any) { h = trickWrap(h + std::clamp(trickWrap(want - h), -8 * s, 8 * s)); ENTITY::SET_ENTITY_HEADING(r.e, h); }
    if (any && (!r.runs || now > r.again)) {
        if (!r.runs) r.slow = now;
        r.runs = true; r.again = now + 9000;
        if (r.human) TASK::TASK_FOLLOW_TO_OFFSET_OF_ENTITY(r.e, r.who, vec(0, 8, 0), 3.f, -1, .5f, TRUE, FALSE, FALSE, FALSE, FALSE);  // to a spot that is always ahead: the player sits on it
        else TASK::TASK_FLEE_PED(r.e, r.who, 100, 15000);
    } else if (!any && r.runs) { r.runs = false; TASK::CLEAR_PED_TASKS(r.e, TRUE, FALSE); TASK::TASK_STAND_STILL(r.e, 600000); }
    PED::SET_PED_MOVE_RATE_OVERRIDE(r.e, any ? (fast ? 2.2f : 1.3f) : 1.f);
    const float top = !any ? 0 : r.human ? (fast ? 9.f : 5.f) : fast ? 15.f : 8.f;
    r.speed += std::clamp(top - r.speed, -30 * s, 14 * s);
    const Vector3 o = at(r.e), f = vec(-std::sin(h), std::cos(h), 0);
    // It should move by now. If it doesn't and nothing is in its way, it can't be talked to: then it is carried.
    if (!any || ENTITY::GET_ENTITY_SPEED(r.e) > .6f) r.slow = now;
    else if (!r.glides && now - r.slow > 1000) { r.slow = now; r.glides = !ray(o, vec(o.x + f.x * 1.5f, o.y + f.y * 1.5f, o.z), r.e).hit; }
    if ((r.human && !r.glides) || r.speed < .3f) return;
    float g = o.z - r.tall - 1.5f, w;
    floorAt(vec(o.x + f.x * .4f, o.y + f.y * .4f, o.z - r.tall), &g);
    if (water(vec(o.x, o.y, o.z + 5), &w) && w > g && w < o.z + 3) g = w - (r.tall > .6f ? .5f : .15f);  // animals swim
    if (trickFloor.used) g = std::max(g, trickFloor.at.z + trickFloor.hi.z);
    const float rise = std::clamp((g + r.tall - o.z) * 8, -14.f, 6.f), step = r.speed * s;
    if (!r.glides) return ENTITY::SET_ENTITY_VELOCITY(r.e, vec(f.x * r.speed, f.y * r.speed, rise));
    if (!ray(o, vec(o.x + f.x * (step + .7f), o.y + f.y * (step + .7f), o.z), r.e).hit) trickPlace(r.e, vec(o.x + f.x * step, o.y + f.y * step, o.z + rise * s));
}
void tickRide() {
    TrickRide& r = trickRide;
    if (!r.e.valid()) return;
    const Ped p = me();
    const ULONGLONG now = GetTickCount64();
    if (!here(r.e) || !here(p) || p != r.who || car().valid() || G.phase || T[NOCLIP].on || (H.phase && H.phase != 5) || (now - r.at > 500 && !ENTITY::IS_ENTITY_ATTACHED(p))) return trickGetOff(false);
    if (D.kind && onLoan(p)) return trickGetOff(true);  // rather dances
    for (int vk : TRICK_KEYS) blockGameKey(vk);
    DWORD game = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &game);
    if (game != GetCurrentProcessId()) std::memset(trickKeys, 0, sizeof(trickKeys));  // let go while another window was in front
    VhPad pad{};
    const bool padded = getPadState(&pad) != FALSE, f = trickHeld('F') > 0 || (padded && (pad.buttons & 0x8000)), off = f && !r.f;  // Y on the pad
    r.f = f;
    if (off) return trickGetOff(true);
    const float s = dt();
    if (!PED::IS_PED_HUMAN(p)) {}  // an animal has other bones
    else if (r.posed) {
        r.sway += s * (2.5f + std::min(9.f, std::abs(r.speed) * .7f));
        const float k = .5f - .5f * std::cos(r.sway);
        for (size_t i = 0; i < TRICK_SWAYS; i++) { const TrickSeat& b = TRICK_SEAT[i]; pedBoneRotationSet(p, b.tag, b.a[0] + (b.b[0] - b.a[0]) * k, b.a[1] + (b.b[1] - b.a[1]) * k, b.a[2] + (b.b[2] - b.a[2]) * k); }
    } else if (STREAMING::HAS_ANIM_DICT_LOADED(static_cast<int>(STILL.dict))) {
        r.posed = true;
        playClip(p, STILL, STILL_AT, 0, true, .2f);
        for (auto& b : TRICK_SEAT) pedBoneRotationSet(p, b.tag, b.a[0], b.a[1], b.a[2]);
    } else STREAMING::REQUEST_ANIM_DICT(static_cast<int>(STILL.dict));
    float along = trickHeld('W') - trickHeld('S'), side = trickHeld('D') - trickHeld('A');
    bool fast = down(VK_SHIFT) && !g_typing;
    if (padded) {
        if (std::abs(static_cast<int>(pad.thumbLX)) + std::abs(static_cast<int>(pad.thumbLY)) > 9000) { side = static_cast<float>(pad.thumbLX) / 32767; along = static_cast<float>(pad.thumbLY) / 32767; }
        fast |= (pad.buttons & 0x1000) != 0;
    }
    const bool any = std::abs(along) + std::abs(side) > .2f;
    if (any && !r.taken) { r.taken = true; if (r.car) VEHICLE::SET_VEHICLE_ENGINE_ON(r.e, TRUE, TRUE, FALSE); }
    if (!r.taken) { r.speed = ENTITY::GET_ENTITY_SPEED(r.e); return; }  // until the first key it goes where it likes
    const float want = gaze().z - std::atan2(side, along);  // ahead is where the player looks
    if (!r.car) return trickSteer(any, fast, want, s, now);
    const bool back = along < -.4f && std::abs(along) >= std::abs(side);
    const float real = ENTITY::GET_ENTITY_SPEED(r.e), top = !any ? 0 : back ? -9.f : fast ? 45.f : 22.f;
    r.speed = std::clamp(r.speed, -real - 3, real + 3);  // stopped by a wall, it starts again from there
    r.speed += std::clamp(top - r.speed, (any ? -30 : -12) * s, (fast ? 24 : 14) * s);
    if (!VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(r.e) && !ENTITY::IS_ENTITY_IN_WATER(r.e)) return;  // in the air it flies on
    VEHICLE::SET_VEHICLE_FORWARD_SPEED(r.e, r.speed, FALSE);
    const float turning = back ? side * .9f : any ? std::clamp(trickWrap(want - ENTITY::GET_ENTITY_HEADING(r.e)) * 3, -2.4f, 2.4f) * std::min(1.f, std::abs(r.speed) / 6) : 0;
    if (std::abs(turning) > .03f) ENTITY::SET_ENTITY_ANGULAR_VELOCITY(r.e, vec(0, 0, turning));
}

// ---- A floor on air and on water ----
// An invisible container under the feet or wheels, only while there is nothing else to stand on: in a street it would be a
// wall for everybody below. It goes along a step at a time for somebody on foot, every frame for a car.
void trickFloorOff();
Switch trickSea{"waterwalk", [](bool on) { if (!on) trickFloorOff(); }};
Switch trickAir{"airwalk", [](bool on) {
    trickFloor.set = false;
    // Caught in a fall, or let fall: neither hurts. 5 is safe for a moment, 3 until they have landed, but that would take a rider off.
    if (H.phase == 0 && (on ? ENTITY::IS_ENTITY_IN_AIR(mover()) != FALSE : trickFloor.used)) { safe(true); H.phase = on || trickRide.e.valid() ? 5 : 3; H.at = GetTickCount64(); }
    if (!on) trickFloorOff();
}};
void trickFloorOff() {
    if (trickSea.on || trickAir.on) return;
    if (trickThere(trickFloor.e)) remove(trickFloor.e);
    trickFloor.e = trickFloor.who = Entity{};
    trickFloor.used = trickFloor.set = false;
}
void trickPark(Vector3 o) {  // out of the way, but near: what is far away takes a moment to be solid again
    auto& f = trickFloor;
    if (!f.used && std::abs(f.at.x - o.x) + std::abs(f.at.y - o.y) < 40 && f.at.z < o.z - 20 && f.at.z > o.z - 120) return;
    f.used = false; f.at = vec(o.x, o.y, o.z - 50);
    trickPlace(f.e, f.at);
}
void tickFloor() {
    if (!trickAir.on && !trickSea.on) return;
    auto& f = trickFloor;
    const Entity w = trickRide.e.valid() ? trickRide.e : mover();
    const bool drives = ENTITY::IS_ENTITY_A_VEHICLE(w) != FALSE;
    const ULONGLONG now = GetTickCount64();
    const float s = std::max(.001f, dt());
    Vector3 o = at(w);
    if (!trickThere(f.e)) {
        if (now < f.next) return;
        f.used = false; f.at = vec(o.x, o.y, o.z - 50);
        f.e = make(TOYS, "container_01a"_prop, f.at);
        f.next = GetTickCount64() + (f.e.valid() ? 1000 : 5000);
        if (!f.e.valid()) note("The game refused the floor, one moment");
        else { ENTITY::SET_ENTITY_VISIBLE(f.e, FALSE); if (!box("container_01a"_prop, &f.lo, &f.hi)) f.hi = vec(1.32f, 6.1f, 2.82f); }
        return;
    }
    if (G.phase || T[NOCLIP].on || (T[FLY].on && drives) || !here(me()) || trickWinds() || H.phase == 1 || H.phase == 2 || H.phase == 4) { f.set = false; f.last = o; return trickPark(o); }
    if (w != f.who) {
        f.who = w; f.last = o; f.v = Vector3{};
        Vector3 lo, hi;
        const uint64_t k = trickModel(w);
        f.low = drives ? (box(k, &lo, &hi) ? std::clamp(-lo.z, .2f, 2.5f) : .6f) : trickRide.e.valid() ? trickRide.tall : TRICK_SOLES;
        f.boat = drives && (vh::invoke<BOOL>(0xA48BC4EA86630383ull, k) || VEHICLE::IS_THIS_MODEL_A_JETSKI(k));  // floats by itself; IS_THIS_MODEL_A_BOAT with the whole key
    }
    const Vector3 m = vec((o.x - f.last.x) / s, (o.y - f.last.y) / s, 0);
    f.last = o;
    if (m.x * m.x + m.y * m.y < 150.f * 150.f) f.v = vec(f.v.x + (m.x - f.v.x) * .4f, f.v.y + (m.y - f.v.y) * .4f, 0);
    const float speed = std::sqrt(f.v.x * f.v.x + f.v.y * f.v.y), see = speed > .5f ? std::max(1.2f, speed * .25f) : 0;  // how far ahead it matters
    const bool stands = drives ? VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(w) != FALSE : !ENTITY::IS_ENTITY_IN_AIR(w);
    float g = -1e6f, there = -1e6f, h = 0, level = -1e6f;
    auto under = [&](Vector3 p, float* z) {
        p.z -= 1.9f;  // from 0.6 m over the soles: not the bridge above
        if (!floorAt(p, z) || !f.used || std::abs(*z - f.at.z - f.hi.z) > .04f) return;
        const Ray x = ray(vec(p.x, p.y, *z - .03f), vec(p.x, p.y, *z - 3), f.e);  // that may have been this floor itself: the real ground is below it
        *z = x.hit ? x.p.z : -1e6f;
    };
    under(vec(o.x, o.y, o.z - f.low), &g);
    if (drives && stands && !f.used && std::abs(o.z - g - f.low) < .35f) f.low = o.z - g;  // measured on the road: better than the model's box
    const float soles = o.z - f.low;
    const Vector3 next = see > 0 ? vec(o.x + f.v.x / speed * see, o.y + f.v.y / speed * see, soles + see * .5f) : o;
    if (see > 0) under(next, &there); else there = g;
    const bool up = trickAir.on && (trickRide.e.valid() ? trickHeld(VK_SPACE) > 0 : down(VK_SPACE) && !g_typing), lower = trickAir.on && !up && down(VK_CONTROL) && !g_typing;
    if (!up) f.up = now;
    const bool rises = up && now - f.up > 220;  // a short press is still a jump
    // On a car's roof, a boat or a toy the floor would throw it over, also when they got there from the floor.
    const bool ours = f.used && soles < f.at.z + f.hi.z + (drives ? .7f : .3f);
    const Ray on = stands && !ours && !rises && g < soles - .35f ? ray(o, vec(o.x, o.y, soles - .5f), w) : Ray{};
    const bool borne = on.hit && on.e.valid() && on.e != f.e;
    if (trickAir.on) {
        const bool floats = !rises && (drives ? f.boat && ENTITY::IS_ENTITY_IN_WATER(w) : PED::IS_PED_SWIMMING(w));
        if (!f.set || floats || o.z < f.level - 3) { f.set = true; f.level = soles; }  // fresh, in the water, or taken somewhere lower
        if (floats) {}
        // Down a slope or some stairs they stay on the ground, and after a hop or a bump they come back to it.
        else if (!rises && (borne || ((stands || !f.used) && g > soles - (stands ? .35f : 1.2f) && there > g - .1f - see * .6f))) f.level = std::max(g, stands ? soles : std::min(f.level, soles));
        else {
            if ((stands && soles > f.level + (drives ? .6f : .25f)) || g > f.level) f.level = std::max(g, stands ? soles : g);  // up some stairs, up a hill
            if (rises) f.level += (drives ? 7 : 4.5f) * s;
            else if (lower) f.level = std::max(g, f.level - (drives ? 8 : 5) * s);
            level = f.level;
        }
    }
    const bool wet = trickSea.on && !f.boat && !borne && (water(vec(o.x, o.y, o.z + 4), &h) || water(vec(next.x, next.y, o.z + 4), &h));
    if (wet && o.z > h - 4 && soles < h + 4 && !(stands && !ours && soles > h + (drives ? .8f : .4f))) level = std::max(level, h + .12f);  // not on a pier
    if (level < -1e5f || std::min(g, there) > level - .2f) return trickPark(o);
    // Lifted while the player asks for it, when they are in the water, or when the floor comes a moment late.
    if ((rises && soles < level) || (lower && std::abs(soles - level) < 1.5f) || o.z < level + (drives ? f.low - .4f : 0) || (!f.used && soles < level)) {
        o.z = level + f.low + .02f;
        trickPlace(w, o);
        if (drives) ENTITY::SET_ENTITY_VELOCITY(w, f.v);
    }
    const float dx = o.x - f.at.x, dy = o.y - f.at.y, along = dy * std::cos(f.turned) - dx * std::sin(f.turned), side = dx * std::cos(f.turned) + dy * std::sin(f.turned), z = level - f.hi.z;
    if (f.used && !drives && std::abs(z - f.at.z) < .01f && std::abs(side) < .5f && along > -3.5f && along < 2.5f) return;
    f.turned = drives ? ENTITY::GET_ENTITY_HEADING(w) : speed > .5f ? std::atan2(-f.v.x, f.v.y) : f.turned;
    const float lead = drives ? std::clamp((f.v.y * std::cos(f.turned) - f.v.x * std::sin(f.turned)) * .1f, -3.f, 3.f) : speed > .5f ? 2.f : 0;
    f.at = vec(o.x - std::sin(f.turned) * lead, o.y + std::cos(f.turned) * lead, z);
    f.used = true;
    trickPlace(f.e, f.at);
    ENTITY::SET_ENTITY_ROTATION(f.e, vec(0, 0, f.turned), 2, TRUE);
}

// ---- Time ----
// One of them goes on, with the speed it had and every push it got in between.
void trickThaw(const TrickStill& s) {
    if (!trickThere(s.e) || !s.held) return;
    trickFree(s.e);
    Vector3 v = s.v;
    bool pushed = s.push.x != 0 || s.push.y != 0 || s.push.z != 0;
    for (auto& x : g_shoves) if (x.e == s.e) { v = x.v; pushed = true; }
    v = vec(v.x + s.push.x, v.y + s.push.y, v.z + s.push.z);
    const float l = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
    if (!s.person) {  // the menu's own cars that stood still are left alone, or stacked ones fall over; the rest drives, floats or comes down again
        const bool car_ = ENTITY::IS_ENTITY_A_VEHICLE(s.e) != FALSE;
        if (pushed || l > .05f || (car_ && (ENTITY::IS_ENTITY_IN_WATER(s.e) || VEHICLE::GET_PED_IN_VEHICLE_SEAT(s.e, -1).valid() || (!ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT(s.e) && !VEHICLE::IS_VEHICLE_ON_ALL_WHEELS(s.e))))) trickWake(s.e, v);
    } else if (here(s.e) && (pushed || l > 7)) trickShove(s.e, v, 4000);
    else if (pushed) ENTITY::SET_ENTITY_VELOCITY(s.e, v);
}
void trickUnseen(bool on) {  // or they shoot while they stand
    PLAYER::SET_POLICE_IGNORE_PLAYER(me(), on || T[IGNORED].on);
    PLAYER::SET_EVERYONE_IGNORE_PLAYER(me(), on || T[IGNORED].on);
}
Switch trickStop{"stoptime", [](bool on) {
    CLOCK::PAUSE_CLOCK(on || T[FREEZETIME].on, FALSE);
    trickUnseen(on);
    if (on) return;
    if (!g_look) timecycleVarClear(joaat("postfx_desaturation"));
    std::vector<TrickStill> all;
    all.swap(trickStills);
    for (auto& s : all) trickThaw(s);
}};
void tickStop() {
    if (!trickStop.on) return;
    static ULONGLONG when, things;
    const ULONGLONG now = GetTickCount64();
    const Ped p = me();
    if (!g_look) timecycleVarSet(joaat("postfx_desaturation"), .3f);  // a pale world, so that one sees it
    for (auto& x : g_shoves) if (trickStands(x.e)) { x.until = now + 900; x.since = 1; }  // kept until time goes on
    for (auto& s : trickStills) {
        if ((s.held && !s.person) || !trickThere(s.e)) continue;
        if (!s.held) {  // seen for the second frame: now its direction is known
            const Vector3 q = at(s.e), d = vec(q.x - s.p.x, q.y - s.p.y, q.z - s.p.z);
            const float l = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z), v = ENTITY::GET_ENTITY_SPEED(s.e);
            if (l > .005f) s.v = vec(d.x / l * v, d.y / l * v, d.z / l * v);
            s.held = true;
            ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(s.e);
            ENTITY::FREEZE_ENTITY_POSITION(s.e, TRUE);
        }
        if (s.person) PED::SET_PED_MOVE_RATE_OVERRIDE(s.e, .01f);  // or the legs walk on
    }
    if (now - when < 100) return;
    when = now;
    const Vector3 o = at(p);
    const Vehicle mine = car();
    for (size_t i = trickStills.size(); i--;) {
        TrickStill& s = trickStills[i];
        const bool there = trickThere(s.e);
        const Vector3 q = there ? at(s.e) : o;
        const float l = std::max(.5f, dist(q, o));
        const bool own = s.e == mine || s.e == p;  // got in, or became them: it doesn't shoot off under them
        if (!there || l > 220 || own) { TrickStill x = s; if (own) x.v = x.push = Vector3{}; trickStills.erase(trickStills.begin() + static_cast<long>(i)); trickThaw(x); continue; }
        if (!s.held || !(ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(s.e, p, TRUE, FALSE) || (mine.valid() && ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(s.e, mine, TRUE, FALSE)))) continue;
        ENTITY::CLEAR_ENTITY_LAST_DAMAGE_ENTITY(s.e);
        const float k = (mine.valid() ? 15.f : s.person ? 9.f : 7.f) / l;
        s.push = vec(std::clamp(s.push.x + (q.x - o.x) * k, -45.f, 45.f), std::clamp(s.push.y + (q.y - o.y) * k, -45.f, 45.f), std::min(18.f, s.push.z + 3));
        shake("JOLT_SHAKE", .3f);
    }
    int people = 0, cars = 0;
    auto add = [&](Entity e, bool person) { if (trickStills.size() < 170 && trickMay(e)) trickStills.push_back({e, at(e), Vector3{}, Vector3{}, false, person}); };
    for (auto& e : near_(0, 100, o)) if (trickStands(e)) people++; else if (people < 70 && someone(e) && onFoot(e)) people++, add(e, true);
    for (auto& e : near_(1, 160, o)) if (trickStands(e)) cars++; else if (cars < 70 && e != mine) cars++, add(e, false);
    if (now - things < 300) return;
    things = now;
    trickUnseen(true);  // the game's scripts set it back now and then
    for (auto& e : trickThings()) if (trickThere(e) && !trickStands(e) && ENTITY::GET_ENTITY_SPEED(e) > .5f) add(e, false);  // only what flies or rolls: the street's own things are fixed
}

// The last 15 seconds of the player or their car, on a clock that stops with the game.
struct TrickPast { double t; Vector3 p, r; int health; float body; };
struct { std::deque<TrickPast> past; Entity who; double clock = 0, to = 0; float rate = 1; bool on = false, said = false; } trickWind;
bool trickWinds() { return trickWind.on; }
void trickResume() {
    auto& w = trickWind;
    if (!w.on) return;
    w.on = false;
    if (!trickThere(w.who)) return;
    ENTITY::SET_ENTITY_COLLISION(w.who, TRUE, TRUE, FALSE);
    if (G.phase) return;  // teleported meanwhile: held until the ground there bears
    ENTITY::FREEZE_ENTITY_POSITION(w.who, FALSE);
    if (w.past.size() < 2) return;
    const TrickPast a = w.past[w.past.size() > 4 ? w.past.size() - 5 : 0], b = w.past.back();
    const float s = std::max(.01f, static_cast<float>(b.t - a.t));
    if (ENTITY::IS_ENTITY_A_VEHICLE(w.who)) {
        if (b.body > VEHICLE::GET_VEHICLE_BODY_HEALTH(w.who) + 5) repair(w.who);
    }
    const Vector3 v = vec((b.p.x - a.p.x) / s, (b.p.y - a.p.y) / s, (b.p.z - a.p.z) / s);
    if (ENTITY::IS_ENTITY_A_VEHICLE(w.who)) trickWake(w.who, v); else ENTITY::SET_ENTITY_VELOCITY(w.who, v);
    const Ped p = me();
    if (here(p) && b.health > ENTITY::GET_ENTITY_HEALTH(p)) ENTITY::SET_ENTITY_HEALTH(p, b.health, Entity{}, FALSE, FALSE);
    for (auto& x : w.past) x.t += w.clock - w.to;  // what came before that is still there to go back to
}
Switch trickBack{"rewind", [](bool on) { if (on) return note("Hold Z to go back"); trickResume(); trickWind.past.clear(); }};
void tickWind() {
    if (!trickBack.on) return;
    auto& w = trickWind;
    const Ped p = me();
    const Entity m = mover();
    const bool can = here(p) && !G.phase && !T[NOCLIP].on && !trickRide.e.valid() && !ENTITY::IS_ENTITY_ATTACHED(m);
    if (!can || m != w.who) { trickResume(); w.past.clear(); w.who = m; if (!can) return; }
    const bool key = down('Z') && !g_typing, drives = ENTITY::IS_ENTITY_A_VEHICLE(m) != FALSE;
    const float s = dt();
    w.clock += s;
    if (!w.on && key && w.past.size() > 4) {
        w.on = true; w.said = false; w.rate = 1; w.to = w.clock;
        ENTITY::FREEZE_ENTITY_POSITION(m, TRUE);
        ENTITY::SET_ENTITY_COLLISION(m, FALSE, FALSE, FALSE);  // through whoever stands there now
    } else if (w.on && !key) trickResume();
    if (!w.on) {
        if (!w.past.empty() && w.clock - w.past.back().t < .03) return;
        const Vector3 o = at(m);
        if (!w.past.empty() && dist(o, w.past.back().p) > 60) w.past.clear();  // was teleported
        w.past.push_back({w.clock, o, drives ? ENTITY::GET_ENTITY_ROTATION(m, 2) : vec(0, 0, ENTITY::GET_ENTITY_HEADING(m)), ENTITY::GET_ENTITY_HEALTH(p), drives ? VEHICLE::GET_VEHICLE_BODY_HEALTH(m) : 0.f});
        while (w.clock - w.past.front().t > 15) w.past.pop_front();
        return;
    }
    w.rate = std::min(3.5f, w.rate + s * 1.5f);
    w.to = std::max(w.past.front().t, w.to - s * w.rate);
    while (w.past.size() > 2 && w.past[w.past.size() - 2].t >= w.to) w.past.pop_back();
    const TrickPast &a = w.past[w.past.size() - 2], &b = w.past.back();
    const float k = static_cast<float>(std::clamp((w.to - a.t) / std::max(.001, b.t - a.t), 0., 1.));
    auto mix = [&](float x, float y) { return x + (y - x) * k; };
    auto swing = [&](float x, float y) { return x + trickWrap(y - x) * k; };
    trickPlace(m, vec(mix(a.p.x, b.p.x), mix(a.p.y, b.p.y), mix(a.p.z, b.p.z)));
    if (drives) ENTITY::SET_ENTITY_ROTATION(m, vec(swing(a.r.x, b.r.x), swing(a.r.y, b.r.y), swing(a.r.z, b.r.z)), 2, TRUE);
    else ENTITY::SET_ENTITY_HEADING(m, swing(a.r.z, b.r.z));
    if (w.to <= w.past.front().t && !w.said) { w.said = true; note("That's as far back as it goes"); }
}

// ---- Cars ----
Switch trickHorn{"hornpush"};
void tickHorn() {
    static ULONGLONG next;
    if (!trickHorn.on) return;
    const Vehicle v = car();
    const ULONGLONG now = GetTickCount64();
    VhPad pad{};
    if (!v.valid() || now < next || !((down('N') && !g_typing) || (getPadState(&pad) && (pad.buttons & 0x40)))) return;
    next = now + 200;
    const Vector3 o = at(v), f = ENTITY::GET_ENTITY_FORWARD_VECTOR(v);
    const float speed = ENTITY::GET_ENTITY_SPEED(v);
    bool any = false;
    for (auto& e : near_(1, 18 + speed, o)) {
        const Vector3 q = at(e);
        const float x = q.x - o.x, y = q.y - o.y, along = x * f.x + y * f.y, side = x * f.y - y * f.x;
        if (e == v || along < 1 || std::abs(side) > 3 + along * .1f || std::abs(q.z - o.z) > 8 || trickHangs(e)) continue;
        const float aside = (side > .4f || (side > -.4f && rand() % 2) ? 1.f : -1.f) * 15, on = 5 + speed * .5f;
        trickShove(e, vec(f.y * aside + f.x * on, -f.x * aside + f.y * on, 5.5f));
        ENTITY::SET_ENTITY_ANGULAR_VELOCITY(e, vec(f.x * aside * .15f, f.y * aside * .15f, 0));
        any = true;
    }
    if (any) shake("JOLT_SHAKE", .4f);
}
struct TrickFloat { Entity e; Vector3 p; ULONGLONG when; float high; };  // high: where it hovers
std::vector<TrickFloat> trickFloats;
void trickFall(Entity e, bool drop) {
    if (!trickThere(e)) return;
    ENTITY::SET_ENTITY_HAS_GRAVITY(e, TRUE);
    if (!drop) return;
    for (auto& s : trickStills) if (s.e == e) { s.v = vec(0, 0, -1.5f); return; }
    trickWake(e, vec(0, 0, -1.5f));
}
Switch trickLight{"floaty", [](bool on) { if (!on) { for (auto& f : trickFloats) trickFall(f.e, true); trickFloats.clear(); } }};
void tickFloaty() {
    if (!trickLight.on) return;
    static ULONGLONG when;
    const ULONGLONG now = GetTickCount64();
    if (now - when < 150) return;
    when = now;
    const Vector3 o = at(me());
    const Vehicle mine = car();
    for (size_t i = trickFloats.size(); i--;) {
        TrickFloat& f = trickFloats[i];
        const bool there = trickThere(f.e);
        const Vector3 q = there ? at(f.e) : o;
        const bool far_ = dist(q, o) > 80;
        if (!there || far_ || f.e == mine || f.e == trickRide.e || trickHangs(f.e)) { trickFall(f.e, far_ || f.e == mine); trickFloats.erase(trickFloats.begin() + static_cast<long>(i)); continue; }
        const float slower = .93f / std::max(.05f, static_cast<float>(now - f.when) / 1000);  // it drifts on where it was pushed, slower and slower
        const float x = std::clamp((q.x - f.p.x) * slower, -30.f, 30.f), y = std::clamp((q.y - f.p.y) * slower, -30.f, 30.f);
        f.p = q; f.when = now;
        if (!trickStands(f.e)) ENTITY::SET_ENTITY_VELOCITY(f.e, vec(x, y, std::clamp((f.high + .5f * std::sin(static_cast<float>(now % 100000) * .001f + f.high) - q.z) * .6f, -2.f, 2.2f)));
    }
    int fresh = 0;
    for (auto& e : around(50, false, true, 24)) {
        if (trickFloats.size() >= 24 || fresh >= 5) break;
        if (std::find_if(trickFloats.begin(), trickFloats.end(), [&](auto& f) { return f.e == e; }) != trickFloats.end() || trickStands(e) || !trickMay(e)) continue;
        fresh++;
        const Vector3 q = at(e), f = ENTITY::GET_ENTITY_FORWARD_VECTOR(e);
        const float v = ENTITY::GET_ENTITY_SPEED(e);
        VEHICLE::SET_VEHICLE_FORWARD_SPEED(e, std::max(1.f, v), FALSE);  // parked ones would stay where they are
        ENTITY::SET_ENTITY_HAS_GRAVITY(e, FALSE);
        ENTITY::SET_ENTITY_VELOCITY(e, vec(f.x * v, f.y * v, 2));
        ENTITY::SET_ENTITY_ANGULAR_VELOCITY(e, vec(rnd(-.35f, .35f), rnd(-.35f, .35f), rnd(-.3f, .3f)));
        trickFloats.push_back({e, q, now, q.z + rnd(2.5f, 8)});
    }
}

Tick trickTick{[] { tickRide(); tickMySize(); tickSizes(); tickStuck(); tickWind(); tickFloor(); tickStop(); tickHorn(); tickFloaty(); tickStarts(); }};
Calm trickCalm{[] { trickGetOff(true); trickDrop(true, 5); }};
