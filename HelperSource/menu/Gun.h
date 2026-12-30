// The toy gun. While `gun` isn't 0 the player aims and fires as always, only that no bullet comes out: something happens at
// what they look at. What flies out of it is made beforehand and waits hidden behind and far above them, so it leaves with
// the click. All of it is undone when the gun is put away.
enum { GUN_CARS = 1, GUN_ANIMALS, GUN_PEOPLE, GUN_TOYS, GUN_BALLS, GUN_BOOM, GUN_PAINT, GUN_ICE, GUN_BALLOONS, GUN_GIANTS, GUN_SHRINK, GUN_GLUE, GUN_COPIES, GUN_SWAP, GUN_GO, GUN_GRAPPLE, GUN_DANCE, GUN_GONE, GUN_SURPRISE };
// pace: held down it goes on every so many ms, 0 not at all. want: what it works on, 1 people and animals, 2 vehicles, 4 things.
struct GunMode { const char *name, *hint, *miss; int pace, want; };
const GunMode GUNS[] = {{"", "", "", 0, 0},
    {"Car", "Aim and fire cars", "", 700, 0},
    {"Animal", "Aim and fire animals", "", 500, 0},
    {"Person", "Aim and fire people", "", 500, 0},
    {"Toy", "Aim and fire toys", "", 350, 0},
    {"Bowling ball", "Hold to keep the balls coming", "", 130, 0},
    {"Explosion", "Hold for more explosions", "", 250, 0},
    {"Paint", "Shoot a vehicle to paint it", "Paint only sticks to vehicles", 110, 2},
    {"Ice", "Shoot to freeze, shoot again to thaw", "Nothing to freeze there", 110, 7},
    {"Balloons", "It floats away until you shoot it again", "Nothing to lift there", 110, 7},
    {"Giant", "People and animals grow with every hit", "Only people and animals grow", 350, 3},
    {"Shrink", "People and animals shrink with every hit", "Only people and animals shrink", 350, 3},
    {"Glue", "Hit one thing, then what it sticks to", "Nothing to glue there", 0, 7},
    {"Copy", "Shoot anything to get another one", "Nothing to copy there", 0, 7},
    {"Swap", "Shoot something to trade places with it", "Nothing to trade places with there", 0, 7},
    {"Teleport", "Shoot where you want to be", "Too far, aim at something closer", 0, 0},
    {"Grapple", "Shoot where you want to fly", "Too far, aim at something closer", 0, 0},
    {"Dance", "Shoot people, they start to dance", "Only people dance", 110, 3},
    {"Gone", "Whatever you shoot is gone", "Nothing to remove there", 110, 7},
    {"", "Every shot does something else", "", 0, 0}};
constexpr uint64_t GUN_TOYBOX[] = {"beachball_01a"_prop, "swissball_01a"_prop, "inflatable_flamingo_01a"_prop, "inflatable_alligator_01a"_prop, "inflatable_pelican_01a"_prop, "inflatable_turtle_01a"_prop,
    "inflatable_weiner_01a"_prop, "inflatable_beer_and_ice_01a"_prop, "excon_santa_01a"_prop, "excon_snowman_01a"_prop, "excon_skeleton_01a"_prop, "excon_sofa_swing_01a"_prop, "toy_teddy_01a"_prop, "gnome_01a"_prop,
    "garden_ornament_flamingo_01a"_prop, "toilet_portable_01a"_prop, "tv_01a"_prop, "guitar_electric_01a"_prop, "mannequin_01a"_prop, "trafficdrum_01a"_prop, "roadcone_01a"_prop, "barrel_exp_01a"_prop, "haybale_01a"_prop,
    "rub_tyre_01a"_prop, "shark_jaw_01a"_prop, "alligator_stuffed_01a"_prop, "cutout_gator_mar03_01a"_prop, "wheelchair_broken_01a"_prop, "statue_head_01a"_prop};  // all of them can be thrown

struct GunThing { Entity e; int mode; Vector3 lo, hi; };  // waits to be fired
struct GunShot { Entity e; Vector3 v; ULONGLONG at, until; int hold; bool folk, limp; int pushed; };  // just fired: its speed is held for a moment
struct GunBlow { Entity ball, who; Vector3 v; ULONGLONG until; };  // somebody it is going to hit
struct GunLater { Entity e; ULONGLONG at; };
struct GunStart { Entity e; float speed; };
struct GunIce { Entity e; float speed; bool posed; };
struct GunLift { Entity e, balloon; Vector3 from; float top; ULONGLONG since, limp; bool stiff; };  // stiff: can only be moved by hand
struct GunSize { Entity e; float k, shown, middle; bool lifted; };
struct GunGlue { Entity e, to; };  // to: not valid when it sticks to the ground or a wall
struct GunDancer { Entity e; ULONGLONG since; bool on, fresh; };
std::deque<GunThing> gunReady;
std::vector<GunShot> gunShots;
std::vector<GunBlow> gunBlows;
std::vector<GunLater> gunRunners;  // people and animals that were fired, on their feet again by then
std::deque<GunLater> gunKnocked;
std::vector<GunStart> gunStarts;
std::vector<GunIce> gunIced;
std::vector<GunLift> gunLifts;
std::vector<GunSize> gunSizes;
std::vector<GunGlue> gunGlued;
std::vector<GunDancer> gunDancers;
Pile gunCars(10), gunFolk(12), gunToys(24), gunBalls(16);  // with what waits at most 13, 15 and, balloons included, 52
int gunMode, gunRefused;
ULONGLONG gunClicked, gunFired, gunOwed, gunRest;  // owed: when a shot was asked for that found nothing ready
bool gunMadeOne;                       // in this frame
Entity gunLast, gunFirst, gunTwin;     // last: hit while the button is down. first: waits for what it is glued to. twin: is to be copied
struct { Ped p; ULONGLONG last = 0, limit = 0; } gunSoft;  // the player can't be hurt until they are down
struct { Entity e; Vector3 to; bool limp = false; float best = 0; ULONGLONG better = 0, until = 0; } gunRope;
struct { int move = 0, before = 0, song = 0; float rate = 1, loop = 1; double at = 0, last = 0; ULONGLONG pulse = 0; bool loud = false; } gunParty;

// ---- Small helpers ----
bool gunThere(Entity e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }   // wrecks and bodies as well
bool gunIsCar(Entity e) { return ENTITY::IS_ENTITY_A_VEHICLE(e) != FALSE; }
bool gunIsMe(Entity e) { return e == me() || e == car(); }
uint64_t gunModel(Entity e) { return vh::invoke<uint64_t>(0x6DEF2C9A2589560Cull, e); }  // GET_ENTITY_MODEL: natives.h cuts it to 32 bits
void gunPut(Entity e, Vector3 p) { ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, p, FALSE, FALSE, FALSE, 0.f); }
template <class L> void gunDrop(L& l, size_t i) { l.erase(l.begin() + static_cast<long>(i)); }
template <class L> size_t gunFind(const L& l, Entity e) { size_t i = 0; while (i < l.size() && l[i].e != e) i++; return i; }
template <class L> bool gunHas(const L& l, Entity e) { return gunFind(l, e) < l.size(); }
bool gunMine(Entity e) { return gunCars.has(e) || gunFolk.has(e) || gunToys.has(e) || gunBalls.has(e); }
// The other lead, the player's own body while they are somebody else, whoever or whatever the story put there, and a vehicle with one of them in it.
bool gunDear(Entity e) {
    if (gunIsCar(e)) for (int seat = -1, n = std::min(3, VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(e)); seat < n; seat++) { const Ped p = VEHICLE::GET_PED_IN_VEHICLE_SEAT(e, seat); if (gunThere(p) && gunDear(p)) return true; }
    return e == PLAYER::VI_GET_SECONDARY_PLAYER_PED() || e == g_self || (ofTheStory(e) && !gunMine(e) && !ENTITY::DOES_ENTITY_BELONG_TO_THIS_SCRIPT(e));
}
// The button is down, aimed or not. While something is made nobody tells the game not to shoot, so that waits until it is up, or a real shot goes off.
bool gunPressed() { return Trig.held || down(VK_LBUTTON); }
// Knocked over by the gun within the last 1.5 s. Asked for again before that, the game locks up.
bool gunLies(Ped p) {
    const ULONGLONG now = GetTickCount64();
    while (!gunKnocked.empty() && now - gunKnocked.front().at > 1600) gunKnocked.pop_front();
    return gunHas(gunKnocked, p) || gunHas(g_shoves, p);
}
bool gunKnock(Ped p, int ms) {
    if (gunLies(p)) return false;
    knock(p, ms);
    gunKnocked.push_back({p, GetTickCount64()});
    return true;
}
// shove() forgets people after 0.9 s and would knock them over again too soon.
void gunShove(Entity e, Vector3 v) {
    if (!isPed(e)) return shove(e, v);
    if (gunLies(e) && !gunHas(g_shoves, e)) return ENTITY::SET_ENTITY_VELOCITY(e, v);
    shove(e, v);
    gunKnocked.push_back({e, GetTickCount64()});
}
// The corners of its box from its origin. A person's origin is 1 m above their soles; animals are measured where they stand.
void gunBox(Entity e, Vector3* lo, Vector3* hi) {
    const bool ped = isPed(e);
    if (ped && PED::IS_PED_HUMAN(e)) { *lo = vec(-.35f, -.3f, -1.f); *hi = vec(.35f, .3f, .9f); return; }
    if (!box(gunModel(e), lo, hi) || hi->x - lo->x < .02f || hi->x - lo->x > 90 || hi->z - lo->z > 60) { *lo = vec(-.4f, -.5f, -.5f); *hi = vec(.4f, .5f, .5f); }
    float z;
    const Vector3 p = at(e);
    if (ped && floorAt(p, &z) && p.z - z > .05f && p.z - z < 1.6f) lo->z = z - p.z;
}
// Loose again it hangs still, or stands there without a plan, until it gets a push. Vehicles get another one in the next frame.
void gunWake(Entity e, float speed = 1) {
    if (gunIsCar(e)) { VEHICLE::SET_VEHICLE_FORWARD_SPEED(e, std::max(1.f, speed), FALSE); gunStarts.push_back({e, std::max(1.f, speed)}); }
    else if (!isPed(e)) PHYSICS::ACTIVATE_PHYSICS(e);
    else if (here(e) && !gunDear(e)) { PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, FALSE); if (e != me() && PED::IS_PED_HUMAN(e) && onFoot(e)) TASK::TASK_WANDER_STANDARD(e, 10.f, 10); }
}
// Set down on what is under it, for the end: nobody falls out of the sky then.
void gunLand(Entity e) {
    if (!gunThere(e) || (isPed(e) && !onFoot(e))) return;
    Vector3 lo, hi;
    gunBox(e, &lo, &hi);
    const Vector3 p = at(e);
    const Ray under = ray(vec(p.x, p.y, p.z + (lo.z + hi.z) / 2), vec(p.x, p.y, p.z - 300), e);
    if (!under.hit) return;
    float z = under.p.z, w;
    if (water(vec(p.x, p.y, 500), &w) && w > z && w < p.z) z = w;
    if (p.z + lo.z - z > 1) gunPut(e, vec(p.x, p.y, z - lo.z + .05f));
    if (gunIsCar(e)) gunWake(e);
}

// ---- The player in the air ----
void gunHard() {
    if (gunThere(gunSoft.p) && !(gunSoft.p == me() && (T[GOD].on || H.god))) ENTITY::SET_ENTITY_INVINCIBLE(gunSoft.p, FALSE);
    gunSoft.p = Ped{};
}
void gunSoften() {
    const ULONGLONG now = GetTickCount64();
    if (gunSoft.p.valid() && gunSoft.p != me()) gunHard();
    gunSoft.p = me(); gunSoft.last = now; gunSoft.limit = now + 12000;
    ENTITY::SET_ENTITY_INVINCIBLE(gunSoft.p, TRUE);
}
void gunSoftTick(ULONGLONG now) {
    if (!gunSoft.p.valid()) return;
    if (gunSoft.p != me() || now > gunSoft.limit) return gunHard();
    if (gunRope.e.valid() || ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(mover(), TRUE) > 1.8f) gunSoft.last = now;
    if (now > gunSoft.last + 900) return gunHard();
    ENTITY::SET_ENTITY_INVINCIBLE(gunSoft.p, TRUE);
}
// Where the player, or the vehicle they are in, fits at the spot they hit: on it, on the edge just above it, or on the ground
// before it. high: may also hang in front of a wall, to drop from there.
bool gunSpot(const Ray& r, bool high, Vector3* to) {
    if (!r.hit) return false;
    const Entity m = mover();
    Vector3 lo, hi, p = r.p;
    gunBox(m, &lo, &hi);
    if (r.n.z < .6f) {
        const float l = std::hypot(r.n.x, r.n.y), x = l > .1f ? r.n.x / l : 0, y = l > .1f ? r.n.y / l : 0, off = std::max(.35f, hi.y) + .2f;
        const Vector3 out = vec(p.x + x * .4f, p.y + y * .4f, p.z + 4), in = vec(p.x - x * .7f, p.y - y * .7f, p.z + 4);
        Ray top;
        if (l > .1f && m == me() && !(r.e.valid() && isPed(r.e)) && !ray(out, in, m).hit) top = ray(in, vec(in.x, in.y, p.z - .5f), m);
        if (top.hit && top.n.z > .6f) p = top.p;
        else {
            p = vec(p.x + x * off, p.y + y * off, p.z + (l > .1f ? .3f : -2.f));  // under a ceiling
            const Ray under = ray(p, vec(p.x, p.y, p.z - (high ? 4.f : 250.f)), m);
            if (under.hit) p = under.p;
        }
    }
    float w;
    if (water(vec(p.x, p.y, 500), &w) && w > p.z + .5f && at(m).z > w - 1) p.z = w;  // the view goes through water down to its bed
    *to = vec(p.x, p.y, p.z - lo.z + .05f);
    return true;
}
void gunLetGo() {
    if (gunRope.limp && here(gunRope.e) && gunRope.e == me() && !car().valid()) TASK::CLEAR_PED_TASKS_IMMEDIATELY(me(), TRUE, FALSE);
    gunRope.e = Entity{};
}
void gunLiftOff() {  // before the player is moved: out of a dance, a hero landing or a teleport that still holds them
    stopDance();
    if (H.phase) { H.phase = 0; safe(false); }
    if (G.phase) { G.phase = 0; ENTITY::FREEZE_ENTITY_POSITION(mover(), FALSE); }
    gunSoften();
}
void gunPull(Vector3 to, ULONGLONG now) {
    const Entity m = mover();
    const float l = dist(at(m), to);
    const bool flying = gunRope.e.valid() && gunRope.e == m && gunRope.limp;
    gunLiftOff();
    gunRope.limp = m != me() || (!T[NORAGDOLL].on && PED::IS_PED_HUMAN(m) && (gunKnock(m, 4500) || flying));  // on their feet the game holds the player down
    if (m != me()) gunWake(m);
    gunRope.e = m; gunRope.to = to; gunRope.best = l; gunRope.better = now + 300; gunRope.until = now + static_cast<ULONGLONG>((1500 + l * 40) / std::max(.1f, g_timeScale));
}
void gunRopeTick(ULONGLONG now) {
    const Entity m = gunRope.e;
    if (!m.valid()) return;
    if (G.phase || H.phase) { gunRope.e = Entity{}; return; }  // the menu took them somewhere else meanwhile
    if (!gunThere(m) || m != mover() || !here(me())) return gunLetGo();
    const Vector3 p = at(m), to = gunRope.to;
    const float l = dist(p, to), s = dt(), speed = std::clamp(l * 4, 14.f, 45.f);
    if (l < gunRope.best - .5f) { gunRope.best = l; gunRope.better = std::max(gunRope.better, now); }
    if (l < std::max(1.6f, speed * s) || now > gunRope.better + 450 || now > gunRope.until) {  // there, or caught on something
        gunLetGo();
        if (m != me()) ENTITY::SET_ENTITY_ROTATION(m, vec(0, 0, ENTITY::GET_ENTITY_HEADING(m)), 2, TRUE);
        gunPut(m, to);
        ENTITY::SET_ENTITY_VELOCITY(m, vec(0, 0, 0));
        if (m != me()) gunWake(m);
        return shake("JOLT_SHAKE", .3f);
    }
    const Vector3 a = vec(to.x - p.x, to.y - p.y, to.z + std::min(5.f, l * .2f) - p.z);  // comes in from above
    const float k = speed / std::max(.1f, std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z));
    if (gunRope.limp) ENTITY::SET_ENTITY_VELOCITY(m, vec(a.x * k, a.y * k, a.z * k));
    else gunPut(m, vec(p.x + a.x * k * s, p.y + a.y * k * s, p.z + a.z * k * s));
}

// ---- What stays with somebody or something ----
void gunThaw(size_t i) {
    const GunIce x = gunIced[i];
    gunDrop(gunIced, i);
    if (!gunThere(x.e)) return;
    ENTITY::FREEZE_ENTITY_POSITION(x.e, FALSE);
    ENTITY::RESET_ENTITY_ALPHA(x.e);
    if (x.posed && here(x.e)) stopClip(x.e, STILL);
    gunWake(x.e, gunIsMe(x.e) ? 1 : x.speed);
}
void gunPop(size_t i) {
    const GunLift l = gunLifts[i];
    gunDrop(gunLifts, i);
    if (gunThere(l.balloon)) remove(l.balloon);
    if (!gunThere(l.e)) return;
    if (!isPed(l.e)) ENTITY::SET_ENTITY_HAS_GRAVITY(l.e, TRUE);
    if (l.stiff) gunPut(l.e, l.from);
}
void gunUnstick(size_t i) {
    const GunGlue g = gunGlued[i];
    gunDrop(gunGlued, i);
    if (!gunThere(g.e)) return;
    if (!g.to.valid()) ENTITY::FREEZE_ENTITY_POSITION(g.e, FALSE);
    else if (ENTITY::IS_ENTITY_ATTACHED(g.e)) ENTITY::DETACH_ENTITY(g.e, TRUE, TRUE);
    gunWake(g.e);
}
void gunSitOut(size_t i) {
    const GunDancer d = gunDancers[i];
    gunDrop(gunDancers, i);
    if (!here(d.e)) return;
    if (d.on) stopClip(d.e, CLIPS[MOVES[gunParty.move].clip]); else if (!d.fresh) stopClip(d.e, CLIPS[MOVES[gunParty.before].clip]);
    gunWake(d.e);
}
// Out of whatever this gun did to it before, except its size.
void gunFree(Entity e) {
    if (gunHas(gunIced, e)) gunThaw(gunFind(gunIced, e));
    if (gunHas(gunLifts, e)) gunPop(gunFind(gunLifts, e));
    if (gunHas(gunGlued, e)) gunUnstick(gunFind(gunGlued, e));
    if (gunHas(gunDancers, e)) gunSitOut(gunFind(gunDancers, e));
}
void gunLiftTick(ULONGLONG now) {
    const float s = dt();
    for (size_t i = gunLifts.size(); i--;) {
        GunLift& l = gunLifts[i];
        if (!l.since) l.since = now;
        const bool there = gunThere(l.e);
        const Vector3 p = there ? at(l.e) : l.from;
        if (!there || gunIsMe(l.e) || now - l.since > 22000 || p.z - l.from.z > 45) { gunPop(i); continue; }  // high up they burst
        if (!gunThere(l.balloon)) for (size_t k = gunReady.size(); k--;) if (gunReady[k].mode == GUN_BALLOONS) {
            l.balloon = gunReady[k].e;
            gunDrop(gunReady, k);
            if (gunThere(l.balloon)) ENTITY::SET_ENTITY_VISIBLE(l.balloon, TRUE);
            break;
        }
        const float t = static_cast<float>(now - l.since) * .001f, w = t + p.x * .1f;
        const Vector3 v = vec(.8f + std::sin(w * .9f) * .6f, .5f + std::cos(w * .7f) * .6f, std::min(3.2f, 1.6f + t));
        const bool ped = isPed(l.e);
        if (ped && now - l.limp > 4500 && here(l.e) && PED::IS_PED_HUMAN(l.e) && gunKnock(l.e, 6000)) l.limp = now;
        if (!ped && !l.stiff && now - l.since > 600 && p.z - l.from.z < .3f && !gunIsCar(l.e)) l.stiff = true;
        if (l.stiff) gunPut(l.e, vec(p.x + v.x * s, p.y + v.y * s, p.z + v.z * s)); else ENTITY::SET_ENTITY_VELOCITY(l.e, v);
        if (gunThere(l.balloon)) gunPut(l.balloon, vec(p.x, p.y, p.z + l.top));
    }
}
// Grows about the middle, so it is lifted as well to keep the feet on the ground: by the root up to 1 m, the rest by hips and spine.
bool gunScale(GunSize& s) {
    const float k = s.shown, need = (k - 1) * s.middle, z = std::clamp(need, -.99f, .99f), rest = (need - z) / k;
    const bool ok = pedBoneTransformSet(s.e, 0, 0, 0, z, k, k, k) != FALSE, more = rest > .001f;
    if (more || s.lifted) for (int tag : {56200, 11569}) { if (more) pedBoneTransformSet(s.e, tag, 0, 0, rest, 1, 1, 1); else pedBoneTransformClear(s.e, tag); }
    s.lifted = more;
    return ok;
}
// Clearing takes the shape from the Fun page away as well: that one is put back.
void gunPlain(Ped p) { shapeOf(p, std::find(g_shaped.begin(), g_shaped.end(), p) != g_shaped.end() ? g_shape : 0); }
void gunSizeTick() {
    for (size_t i = gunSizes.size(); i--;) {
        GunSize& s = gunSizes[i];
        if (s.shown == s.k) continue;
        s.shown += (s.k - s.shown) * std::min(1.f, dt() * 9);
        if (std::abs(s.k - s.shown) < .01f) s.shown = s.k;
        const bool ok = gunScale(s);
        if (!ok && gunThere(s.e)) note("Too many bodies are changed already");
        if (!ok || s.shown == 1) { gunPlain(s.e); gunDrop(gunSizes, i); }
    }
}
// Everybody the gun made dance does the same move on the same beat. Another hit on one of them: another move for all.
void gunNewMove(int further) {
    if (std::any_of(gunDancers.begin(), gunDancers.end(), [](auto& d) { return d.on; })) gunParty.before = gunParty.move;
    gunParty.move = (gunParty.move + further) % 24;
    const float beat = SONGS[gunParty.song].beat, whole = static_cast<float>(CLIPS[MOVES[gunParty.move].clip].ms) / 1000.f, n = std::max(1.f, std::round(whole / (2 * beat))) * 2 * beat, r = whole / n;
    const bool fits = r > .85f && r < 1.18f;
    gunParty.rate = fits ? r : 1; gunParty.loop = fits ? n : whole;
    for (auto& d : gunDancers) d.on = false, d.since = GetTickCount64();
}
bool gunDict(uint32_t dict) {
    if (STREAMING::HAS_ANIM_DICT_LOADED(static_cast<int>(dict))) return true;
    STREAMING::REQUEST_ANIM_DICT(static_cast<int>(dict));
    return false;
}
void gunPartyTick(ULONGLONG now) {
    const double t = seconds(), step = t - gunParty.last;
    gunParty.last = t;
    if (gunMode == GUN_ICE || gunMode == GUN_SURPRISE) gunDict(STILL.dict);  // so that the first hit works at once
    if (gunDancers.empty()) {
        if (gunMode == GUN_DANCE || gunMode == GUN_SURPRISE) gunDict(CLIPS[MOVES[gunParty.move].clip].dict);
        if (gunParty.loud) { gunParty.loud = false; gunParty.move = rand() % 24; if (!D.kind) send("music off"); }
        return;
    }
    if (step < .5) gunParty.at += step * g_timeScale;
    const Clip& c = CLIPS[MOVES[gunParty.move].clip];
    const bool loaded = gunDict(c.dict);
    const Vector3 o = at(me());
    for (size_t i = gunDancers.size(); i--;) {
        GunDancer& d = gunDancers[i];
        if (!here(d.e) || d.e == me() || dist(at(d.e), o) > 90 || (!d.on && now > d.since + 9000)) { gunSitOut(i); continue; }
        // Whoever is knocked out stays down for good in this game: out of the party, or the music would play on for them.
        if (d.on && now > d.since + 1500 && PED::GET_PED_BONE_COORDS(d.e, HEAD, vec(0, 0, 0)).z - at(d.e).z + ENTITY::GET_ENTITY_HEIGHT_ABOVE_GROUND(d.e, TRUE) < .4f) { gunSitOut(i); continue; }
        if (d.on || !loaded || !onFoot(d.e)) continue;
        if (d.fresh) {
            const Vector3 p = at(d.e);
            TASK::CLEAR_PED_TASKS_IMMEDIATELY(d.e, TRUE, FALSE);
            ENTITY::SET_ENTITY_HEADING(d.e, std::atan2(p.x - o.x, o.y - p.y));  // towards the player
        }
        d.on = true; d.fresh = false;
        playClip(d.e, c, static_cast<float>(std::fmod(gunParty.at / gunParty.loop, 1.)), gunParty.rate, true, .18f);
    }
    if (now - gunParty.pulse < 250 || D.kind) return;
    gunParty.pulse = now;
    gunParty.loud = true;
    char b[96];
    snprintf(b, sizeof(b), "music %s %.2f %.3f %.2f", SONGS[gunParty.song].file, g_volume, gunParty.at, g_timeScale);
    send(b);
}

// ---- What waits to be fired ----
Vector3 gunAttic() {
    const Vector3 o = at(me()), d = camera();
    const float l = std::max(.01f, std::hypot(d.x, d.y));
    return vec(o.x - d.x / l * 30, o.y - d.y / l * 30, o.z + 70);
}
void gunHide(Entity e) {
    ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
    ENTITY::SET_ENTITY_COLLISION(e, FALSE, FALSE, FALSE);
    ENTITY::SET_ENTITY_VISIBLE(e, FALSE);
    gunPut(e, gunAttic());
}
// The oldest makes room for it. Never the car the player sits in: that one goes on the menu's own list.
void gunAdd(Pile& p, Entity e) { if (p.e.size() >= p.most && p.e.front() == car()) { made(car()); p.e.pop_front(); } p.add(e); }
void gunClear(Pile& p) { for (auto& x : p.e) if (x == car()) made(x); p.clear(); }
void gunUnload() { for (auto& t : gunReady) remove(t.e); gunReady.clear(); gunOwed = 0; gunTwin = Entity{}; }
void gunLoad(ULONGLONG now) {
    if (gunMadeOne || gunRope.e.valid()) return;
    for (auto& s : gunShots) if (s.folk || s.pushed < 2) return;  // making one takes a while, and these need a push in every frame
    int bare = 0, m = 0;
    bool old = false;  // the oldest ball again
    for (auto& l : gunLifts) if (!gunThere(l.balloon)) bare++;
    for (auto& t : gunReady) if (t.mode == GUN_BALLOONS) bare--;
    if (bare > 0) m = GUN_BALLOONS;
    else {
        m = gunMode == GUN_SURPRISE ? 1 + rand() % 5 : gunMode <= GUN_BALLS || gunMode == GUN_BALLOONS ? gunMode : 0;
        old = m == GUN_BALLS && gunReady.size() + gunBalls.e.size() >= gunBalls.most;
        if (!m || gunReady.size() >= (gunMode == GUN_SURPRISE ? 2 : m != GUN_BALLS ? 3 : old ? 4 : gunBalls.most)) return;  // all the balls beforehand: none is made while they fly
    }
    Entity e{};
    if (old) {
        e = gunBalls.e.front();
        gunBalls.e.pop_front();
        if (!gunThere(e)) return;
        for (size_t i = gunGlued.size(); i--;) if (gunGlued[i].to == e) gunUnstick(i);
        gunFree(e);
    } else {
        if (now < gunRest) return;
        const bool waits = gunMode > GUN_BALLS || !gunReady.empty();  // nothing hangs on it, and the next click may come any moment
        if (gunPressed() ? waits || now - gunClicked < 250 : waits && bare <= 0 && now - gunFired < 800) return;
        uint64_t key = m == GUN_CARS ? oneOf(g_castCars) : m == GUN_ANIMALS ? oneOf(g_castAnimals) : m == GUN_PEOPLE ? oneOf(g_cast) : m == GUN_BALLS ? "bowling_ball_01a"_prop
            : m == GUN_BALLOONS ? "balloon_cluster_01a"_prop : GUN_TOYBOX[static_cast<size_t>(rand()) % std::size(GUN_TOYBOX)];
        if (!key) key = m == GUN_CARS ? modelKey("banshee") : m == GUN_ANIMALS ? 0x2BAC3FDB15AB81A9ull : 0x34AC974D6DDD663Eull;  // an alligator, a woman
        e = make(m == GUN_CARS ? CARS : m == GUN_ANIMALS || m == GUN_PEOPLE ? PEOPLE : TOYS, key, gunAttic());
        gunMadeOne = true;
        if (!gunThere(e)) {
            gunRest = GetTickCount64() + (++gunRefused < 3 ? 2000 : 30000);
            if (gunRefused == 3) note("The game makes nothing more right now");
            return;
        }
        gunRefused = 0;
        if (gunReady.size() > 2) gunRest = GetTickCount64() + 150;  // the other balls one after the other
    }
    GunThing t{e, m, {}, {}};
    gunHide(e);
    if (isPed(e)) PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
    gunBox(e, &t.lo, &t.hi);
    gunReady.push_back(t);
}

// ---- Aiming and firing ----
// What is meant: what the view hits, else what it passes closely, for with empty hands there is no cross to aim with.
Entity gunMeant(const Ray& r, int want, bool* beside) {
    *beside = false;
    Entity e = r.e;
    if (gunThere(e) && ENTITY::IS_ENTITY_AN_OBJECT(e) && ENTITY::IS_ENTITY_ATTACHED_TO_ANY_PED(e) && !gunHas(gunGlued, e)) e = ENTITY::GET_ENTITY_ATTACHED_TO(e);  // what they hold
    if (gunThere(e) && isPed(e) && !onFoot(e)) e = PED::GET_VEHICLE_PED_IS_USING(e, FALSE);
    if (gunThere(e) && !gunIsMe(e) && (want & (isPed(e) ? 1 : gunIsCar(e) ? 2 : 4))) return e;
    const Vector3 c = eye(), d = camera(), o = at(me());
    const float from = std::max(1.f, (o.x - c.x) * d.x + (o.y - c.y) * d.y + (o.z - c.z) * d.z), to = dist(c, r.p) + 1.5f;
    float best = 1e9f;
    e = Entity{};
    auto passes = [&](Vector3 p, float room, float* score) {
        const float along = (p.x - c.x) * d.x + (p.y - c.y) * d.y + (p.z - c.z) * d.z, l = dist(p, c), off = std::sqrt(std::max(0.f, l * l - along * along));
        *score = along + off * 8;
        return along >= from && along <= to && off <= room + along * .012f && *score <= best;
    };
    float score;
    for (int kind = 0; kind < 2; kind++) if (want & (kind + 1)) for (auto& x : near_(kind, 110, o)) {
        if (!passes(at(x), kind ? 1.8f : .8f, &score) || gunIsMe(x) || gunHas(gunReady, x) || (!kind && !onFoot(x))) continue;
        best = score;
        e = x;
    }
    for (auto& l : gunLifts) if (gunThere(l.balloon) && gunThere(l.e) && (want & (isPed(l.e) ? 1 : gunIsCar(l.e) ? 2 : 4))) {  // the balloons stand for what hangs on them
        const Vector3 p = at(l.balloon);
        if (passes(vec(p.x, p.y, p.z - .3f), .9f, &score)) { best = score; e = l.e; }
    }
    *beside = e.valid();
    return e;
}
// Returns what it was, 0 when nothing is ready.
int gunThrow(const Ray& r, ULONGLONG now) {
    size_t i = 0;
    while (i < gunReady.size() && (gunReady[i].mode > GUN_BALLS || !gunThere(gunReady[i].e))) i++;
    if (i == gunReady.size()) return 0;
    const GunThing t = gunReady[i];
    gunDrop(gunReady, i);
    const int m = t.mode;
    const Entity own = mover();
    const bool folk = m == GUN_ANIMALS || m == GUN_PEOPLE, driving = own != me();
    const Vector3 c = eye(), d = camera(), o = at(own);
    const float k = std::max(0.f, (o.x - c.x) * d.x + (o.y - c.y) * d.y + (o.z - c.z) * d.z), half = m == GUN_CARS ? std::max(t.hi.y, -t.lo.y) : std::max({t.hi.x, t.hi.y, -t.lo.x, -t.lo.y});
    const float reach = ((driving ? 3.f : .45f) + half + .25f) / std::max(.35f, std::hypot(d.x, d.y));
    const Vector3 a = vec(c.x + d.x * k, c.y + d.y * k, c.z + d.z * k);
    Vector3 p = vec(a.x + d.x * reach, a.y + d.y * reach, a.z + d.z * reach);
    const Ray wall = ray(a, vec(p.x + d.x * half, p.y + d.y * half, p.z + d.z * half), own);
    if (wall.hit && !wall.e.valid() && wall.n.z < .6f) {  // no room there: closer, and something big over the player's head
        const float back = reach + half - dist(a, wall.p);
        p = vec(p.x - d.x * back, p.y - d.y * back, p.z - d.z * back);
        if (half > 1) p.z = std::max(p.z, o.z + 1.4f + (t.hi.z - t.lo.z) / 2);
    }
    p.z = std::clamp(p.z - (t.lo.z + t.hi.z) / 2, o.z - 1, o.z + 3 + reach);
    const Ray under = ray(vec(p.x, p.y, o.z + 1.2f), vec(p.x, p.y, o.z - 3), own);
    if (under.hit) p.z = std::max(p.z, under.p.z - t.lo.z + .08f);
    gunPut(t.e, p);
    ENTITY::SET_ENTITY_ROTATION(t.e, vec(m == GUN_CARS ? std::asin(std::clamp(d.z, 0.f, .9f)) : 0, 0, std::atan2(-d.x, d.y)), 2, TRUE);
    ENTITY::SET_ENTITY_VISIBLE(t.e, TRUE);
    ENTITY::SET_ENTITY_COLLISION(t.e, TRUE, TRUE, FALSE);
    ENTITY::FREEZE_ENTITY_POSITION(t.e, FALSE);
    if (folk) { PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(t.e, FALSE); gunRunners.push_back({t.e, now + 7000}); }
    else gunWake(t.e);
    const float speeds[] = {0, 36, 24, 26, 28, 52}, speed = speeds[m], mine = driving ? ENTITY::GET_ENTITY_SPEED(own) : 0;
    const Vector3 f = ENTITY::GET_ENTITY_FORWARD_VECTOR(own), v = vec(d.x * speed + f.x * mine, d.y * speed + f.y * mine, d.z * speed + f.z * mine + (m == GUN_BALLS ? .8f : 3.f));
    ENTITY::SET_ENTITY_VELOCITY(t.e, v);
    if (m == GUN_TOYS) ENTITY::SET_ENTITY_ANGULAR_VELOCITY(t.e, vec(rnd(-5, 5), rnd(-5, 5), rnd(-5, 5)));
    const int hold = std::min(folk ? 260 : 90, std::max(60, static_cast<int>(dist(p, r.p) / speed * 700)));  // not on into a wall
    gunShots.push_back({t.e, v, now, now + static_cast<ULONGLONG>(folk ? 900 : hold), hold, folk, false, 0});
    gunAdd(m == GUN_CARS ? gunCars : folk ? gunFolk : m == GUN_BALLS ? gunBalls : gunToys, t.e);
    bool beside;
    const Entity who = m == GUN_CARS ? Entity{} : gunMeant(r, 1, &beside);  // people on their feet stand like rocks: they are tipped over when it gets there
    if (someone(who)) gunBlows.push_back({t.e, who, vec(d.x * 11, d.y * 11, 4), now + 1600});
    if (m != GUN_BALLS) shake("JOLT_SHAKE", m == GUN_CARS ? .5f : .2f);
    return m;
}
void gunFlyTick(ULONGLONG now) {
    for (size_t i = gunShots.size(); i--;) {
        GunShot& s = gunShots[i];
        if (!gunThere(s.e) || gunIsMe(s.e) || (now > s.until && s.pushed > 1)) { gunDrop(gunShots, i); continue; }
        if (s.folk && !s.limp && now > s.at && ENTITY::DOES_ENTITY_HAVE_PHYSICS(s.e) && ENTITY::DOES_ENTITY_HAVE_DRAWABLE(s.e)) {  // a frame after it is back in the world
            if (PED::IS_PED_HUMAN(s.e)) gunKnock(s.e, 3500);
            s.limp = true;
            s.until = now + static_cast<ULONGLONG>(s.hold);
        }
        ENTITY::SET_ENTITY_VELOCITY(s.e, s.v);
        s.pushed++;
    }
    for (size_t i = gunBlows.size(); i--;) {
        const GunBlow b = gunBlows[i];
        const bool gone = now > b.until || !gunThere(b.ball) || !here(b.who), hits = !gone && dist(at(b.ball), at(b.who)) < 1.7f;
        if (gone || hits) gunDrop(gunBlows, i);
        if (!hits) continue;
        gunShove(b.who, b.v);
    }
}

// ---- What a shot does ----
void gunUnpick() { if (gunThere(gunFirst)) ENTITY::RESET_ENTITY_ALPHA(gunFirst); gunFirst = Entity{}; }
void gunStick(Entity e, const Ray& r, Entity to, bool beside) {
    for (Entity x = to; x.valid() && gunHas(gunGlued, x);) {  // things stuck to each other in a ring would hang the game: what hangs on e comes off
        const size_t i = gunFind(gunGlued, x);
        x = gunGlued[i].to;
        if (x == e) { gunUnstick(i); break; }
    }
    gunFree(e);
    if (isPed(e) && here(e)) { if (PED::IS_PED_HUMAN(e)) TASK::CLEAR_PED_TASKS_IMMEDIATELY(e, TRUE, FALSE); PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE); }
    Vector3 lo, hi, p = r.p, n = r.n;
    gunBox(e, &lo, &hi);
    const Vector3 c = vec((lo.x + hi.x) / 2, (lo.y + hi.y) / 2, (lo.z + hi.z) / 2), h = vec((hi.x - lo.x) / 2, (hi.y - lo.y) / 2, (hi.z - lo.z) / 2);
    if (to.valid()) {
        if (beside) { Vector3 a, b; gunBox(to, &a, &b); p = at(to); p.z += b.z; n = vec(0, 0, 1); }
        const Vector3 l = ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS(to, p), q = ENTITY::GET_OFFSET_FROM_ENTITY_GIVEN_WORLD_COORDS(to, vec(p.x + n.x, p.y + n.y, p.z + n.z)), k = vec(q.x - l.x, q.y - l.y, q.z - l.z);
        const float out = std::abs(k.x) * h.x + std::abs(k.y) * h.y + std::abs(k.z) * h.z - .04f;  // so that it just touches
        ENTITY::ATTACH_ENTITY_TO_ENTITY(e, to, 0, vec(l.x + k.x * out - c.x, l.y + k.y * out - c.y, l.z + k.z * out - c.z), vec(0, 0, 0), FALSE, FALSE, TRUE, FALSE, 2);
    } else {
        const float out = std::hypot(n.x, n.y) * std::max(h.x, h.y) + std::abs(n.z) * h.z - .04f;
        ENTITY::SET_ENTITY_ROTATION(e, vec(0, 0, ENTITY::GET_ENTITY_HEADING(e)), 2, TRUE);
        gunPut(e, vec(p.x + n.x * out, p.y + n.y * out, p.z + n.z * out - c.z));
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
    }
    gunGlued.push_back({e, to});
    if (gunGlued.size() > 24) gunUnstick(0);
}
void gunCopy(Entity e) {
    const bool ped = isPed(e), wheels = gunIsCar(e);
    Vector3 lo, hi;
    gunBox(e, &lo, &hi);
    const Vector3 q = at(e);
    const float w = hi.x - lo.x + .5f, l = hi.y - lo.y + .5f, mid = (lo.z + hi.z) / 2;
    Vector3 to = vec(q.x, q.y, q.z + hi.z - lo.z + .2f);  // on top when there is no room beside it
    for (auto& s : {vec(w, 0, 0), vec(-w, 0, 0), vec(0, l, 0), vec(0, -l, 0)}) {
        const Vector3 p = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(e, s);
        if (ray(vec(q.x, q.y, q.z + mid), vec(q.x + (p.x - q.x) * 1.4f, q.y + (p.y - q.y) * 1.4f, p.z + mid), e).hit) continue;
        const Ray under = ray(vec(p.x, p.y, p.z + mid), vec(p.x, p.y, p.z + lo.z - 2), e);
        to = vec(p.x, p.y, under.hit ? under.p.z - lo.z + .05f : p.z);
        break;
    }
    const Entity n = make(ped ? PEOPLE : wheels ? CARS : TOYS, gunModel(e), to, ENTITY::GET_ENTITY_HEADING(e));
    gunMadeOne = true;
    if (!gunThere(n)) return note("The game can't copy that");
    Pile& pile = ped ? gunFolk : wheels ? gunCars : gunToys;
    if (!pile.e.empty() && pile.e.front() == e) { pile.e.pop_front(); pile.e.push_back(e); }  // or the first one would make room for its copy
    gunAdd(pile, n);
    gunWake(n);
    const size_t i = gunFind(gunSizes, e);  // a giant's copy is a giant
    if (i < gunSizes.size() && gunSizes[i].k != 1 && gunSizes.size() < 12) { GunSize s = gunSizes[i]; s.e = n; s.shown = 1; s.lifted = false; gunSizes.push_back(s); }
}
// False when there was nothing it works on. click: not just held down.
bool gunDo(int m, const Ray& r, bool click, ULONGLONG now) {
    bool beside = false;
    if (gunFirst.valid() && (!gunThere(gunFirst) || gunIsMe(gunFirst))) gunUnpick();
    const Entity e = GUNS[m].want ? gunMeant(r, GUNS[m].want, &beside) : Entity{}, own = mover();
    if (GUNS[m].want && !(m == GUN_GLUE && gunFirst.valid())) {
        const bool again = e == gunLast;
        gunLast = e;
        if (!e.valid() || (!click && again && m != GUN_GIANTS && m != GUN_SHRINK)) return false;
    }
    Vector3 to;
    switch (m) {
    case GUN_BOOM: {
        const Vector3 o = at(own), d = camera(), p = r.hit ? r.p : vec(o.x + d.x * 60, o.y + d.y * 60, o.z + d.z * 60);
        const bool close = dist(p, o) < 8;  // then only the noise, and a push for the others
        FIRE::ADD_EXPLOSION(p, 2, close ? 0.f : 1.f, TRUE, FALSE, .5f);
        if (close) for (auto& x : around(12, true, true, 12)) { const Vector3 q = at(x); const float l = std::max(1.f, dist(q, p)); if (l < 6) gunShove(x, vec((q.x - p.x) / l * 14, (q.y - p.y) / l * 14, 8)); }
        return true;
    }
    case GUN_PAINT: {
        static float tint = .6f;
        tint = std::fmod(tint + .618f, 1.f);  // always far from the last colour
        paint(e, hue(tint));
        return true;
    }
    case GUN_ICE: {
        if (gunHas(gunIced, e)) { if (click) gunThaw(gunFind(gunIced, e)); return true; }
        gunFree(e);
        if (isPed(e) && here(e) && !gunDear(e)) PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, TRUE);
        gunIced.push_back({e, ENTITY::GET_ENTITY_SPEED(e), false});
        ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        ENTITY::SET_ENTITY_ALPHA(e, 150, FALSE);
        if (gunIced.size() > 40) gunThaw(0);
        return true;
    }
    case GUN_BALLOONS: {
        if (gunHas(gunLifts, e)) { if (click) gunPop(gunFind(gunLifts, e)); return true; }
        if (gunDear(e)) { if (click) note("The story needs that one down here"); return true; }
        gunFree(e);
        Vector3 lo, hi;
        gunBox(e, &lo, &hi);
        if (!isPed(e)) { gunWake(e); ENTITY::SET_ENTITY_HAS_GRAVITY(e, FALSE); }
        gunLifts.push_back({e, Entity{}, at(e), hi.z + 1.1f, 0, 0, false});  // the balloons' own middle is 1.2 m above their lower end
        if (gunLifts.size() > 8) gunPop(0);
        return true;
    }
    case GUN_GIANTS: case GUN_SHRINK: {
        const Ped p = isPed(e) ? e : VEHICLE::GET_PED_IN_VEHICLE_SEAT(e, -1);  // a car: its driver, who then sticks out of the roof
        if (!gunThere(p) || p == me()) return false;
        const bool human = PED::IS_PED_HUMAN(p) != FALSE;
        if (!gunHas(gunSizes, p)) {
            if (gunSizes.size() >= 12) { gunPlain(gunSizes[0].e); gunDrop(gunSizes, 0); }
            Vector3 lo, hi;
            gunBox(p, &lo, &hi);
            gunSizes.push_back({p, 1, 1, human ? .95f : std::clamp(-lo.z, .1f, 1.5f), false});
        }
        GunSize& s = gunSizes[gunFind(gunSizes, p)];
        const float was = s.k;
        s.k = std::clamp(s.k * (m == GUN_GIANTS ? 1.5f : 1 / 1.5f), .2f, human ? 4.f : std::min(4.f, 1 + .99f / s.middle));  // an animal can't be lifted by a person's hips
        if (std::abs(s.k - 1) < .06f) s.k = 1;
        if (s.k == was) s.shown = s.k * .88f;  // no further: it only wobbles
        return true;
    }
    case GUN_GLUE: {
        if (!gunFirst.valid()) {
            if (gunDear(e)) return note("The story needs that one"), true;
            gunFirst = e;
            ENTITY::SET_ENTITY_ALPHA(e, 150, FALSE);
            return note("Now hit what it sticks to"), true;
        }
        if (!e.valid() && !r.hit) return note("Too far, aim at something closer"), true;
        const Entity x = gunFirst;
        gunUnpick();
        if (e == x) { gunFree(x); note("Loose again"); } else gunStick(x, r, e, beside);
        return true;
    }
    case GUN_COPIES: gunTwin = e; return true;  // made when the button is up
    case GUN_SWAP: {
        if (gunHas(gunGlued, e)) gunUnstick(gunFind(gunGlued, e));
        const Vector3 a = at(own), b = at(e);
        Vector3 la, ha, lb, hb;
        gunBox(own, &la, &ha);
        gunBox(e, &lb, &hb);
        const float ta = ENTITY::GET_ENTITY_HEADING(own), tb = ENTITY::GET_ENTITY_HEADING(e), sa = ENTITY::GET_ENTITY_SPEED(own), sb = ENTITY::GET_ENTITY_SPEED(e);
        gunLetGo();
        gunLiftOff();
        gunPut(own, vec(b.x, b.y, b.z + lb.z - la.z + .05f));
        gunPut(e, vec(a.x, a.y, a.z + la.z - lb.z + .05f));
        ENTITY::SET_ENTITY_HEADING(own, tb);
        ENTITY::SET_ENTITY_HEADING(e, ta);
        if (own != me()) gunWake(own, sa);
        if (gunIsCar(e) && !gunHas(gunIced, e)) gunWake(e, sb);
        return true;
    }
    case GUN_GO: {
        if (!gunSpot(r, false, &to)) return false;
        const float s = ENTITY::GET_ENTITY_SPEED(own);
        const Vector3 d = camera();
        gunLetGo();
        gunLiftOff();
        gunPut(own, to);
        if (own == me()) ENTITY::SET_ENTITY_HEADING(own, std::atan2(-d.x, d.y)); else gunWake(own, s);
        return true;
    }
    case GUN_GRAPPLE: if (!gunSpot(r, true, &to)) return false; gunPull(to, now); return true;
    case GUN_DANCE: {
        const Ped p = isPed(e) ? e : VEHICLE::GET_PED_IN_VEHICLE_SEAT(e, -1);  // a driver gets out for it
        if (!someone(p) || !PED::IS_PED_HUMAN(p)) return false;
        if (onLoan(p)) return true;
        if (gunDear(p)) { if (click) note("The story needs that one"); return true; }
        if (gunHas(gunDancers, p)) { if (click) gunNewMove(1 + rand() % 23); return true; }
        gunFree(p);
        if (gunDancers.empty()) { gunParty.song = rand() % 12; gunParty.at = 0; gunNewMove(0); }  // the move that is loaded already
        if (!onFoot(p)) TASK::TASK_LEAVE_ANY_VEHICLE(p, 0, 0);
        PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(p, TRUE);
        gunDancers.push_back({p, now, false, true});
        if (gunDancers.size() > 16) gunSitOut(0);
        return true;
    }
    case GUN_GONE: {
        std::vector<Entity> out;
        if (gunIsCar(e)) for (int seat = -1, n = std::min(8, VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(e)); seat < n; seat++) { const Ped p = VEHICLE::GET_PED_IN_VEHICLE_SEAT(e, seat); if (gunThere(p)) out.push_back(p); }
        out.push_back(e);
        for (auto& x : out) if (x == me() || gunDear(x)) { if (click) note("The story needs that one"); return true; }
        for (auto& x : out) { gunFree(x); remove(x); }
        return true;
    }
    }
    return false;
}
void gunFire(bool click, ULONGLONG now) {
    const Ray r = look(150);
    gunFired = now;
    if (gunMode <= GUN_BALLS) { if (!gunThrow(r, now) && !gunOwed) gunOwed = now; return; }
    if (gunMode != GUN_SURPRISE) { if (!gunDo(gunMode, r, click, now) && click) note(GUNS[gunMode].miss); return; }
    static int last;
    for (int i = 0; i < 8; i++) {  // something that works on what they look at, and not the same twice
        int m = 1 + rand() % 18;
        if (m == last || m == GUN_GLUE) continue;
        if (m <= GUN_BALLS ? !(m = gunThrow(r, now)) : !gunDo(m, r, true, now)) continue;
        last = m;
        return note(GUNS[m].name);
    }
    if (!gunThrow(r, now)) gunDo(GUN_BOOM, r, true, now);
}

// ---- Every frame ----
void gunCheck(ULONGLONG now) {  // twice a second: what vanished, died or was left far behind
    const Vector3 o = at(me());
    auto lost = [&](Entity e) { return !gunThere(e) || dist(at(e), o) > 250; };
    for (size_t i = gunReady.size(); i--;) { if (!gunThere(gunReady[i].e)) gunDrop(gunReady, i); else if (dist(at(gunReady[i].e), o) > 130) gunPut(gunReady[i].e, gunAttic()); }
    for (size_t i = gunIced.size(); i--;) if (lost(gunIced[i].e) || gunIsMe(gunIced[i].e)) gunThaw(i);
    for (size_t i = gunSizes.size(); i--;) if (lost(gunSizes[i].e) || gunSizes[i].e == me()) { gunPlain(gunSizes[i].e); gunDrop(gunSizes, i); }
    for (size_t i = gunGlued.size(); i--;) if (lost(gunGlued[i].e) || gunIsMe(gunGlued[i].e) || (gunGlued[i].to.valid() && !gunThere(gunGlued[i].to))) gunUnstick(i);
    for (size_t i = gunRunners.size(); i--;) if (now > gunRunners[i].at) {
        const Ped p = gunRunners[i].e;
        gunDrop(gunRunners, i);
        if (here(p) && onFoot(p) && p != me() && !gunHas(gunIced, p) && !gunHas(gunLifts, p) && !gunHas(gunGlued, p) && !gunHas(gunDancers, p)) TASK::TASK_FLEE_PED(p, me(), 100, 15000);
    }
    for (auto l : {&gunCars, &gunFolk, &gunToys, &gunBalls}) for (size_t i = l->e.size(); i--;) {
        const Entity e = l->e[i];
        if (gunThere(e) && (gunIsMe(e) || dist(at(e), o) < 400)) continue;
        remove(e);
        gunDrop(l->e, i);
    }
}
// People in the ice hold still in a pose, or they would walk on the spot.
void gunPoseTick() {
    for (auto& x : gunIced) if (!x.posed && here(x.e) && isPed(x.e) && PED::IS_PED_HUMAN(x.e) && !gunLies(x.e) && onFoot(x.e) && !ENTITY::IS_ENTITY_IN_AIR(x.e) && gunDict(STILL.dict)) {
        playClip(x.e, STILL, STILL_AT, 0, true, .1f);
        x.posed = true;
    }
}
void gunTick() {
    const ULONGLONG now = GetTickCount64();
    gunSoftTick(now);
    for (auto& s : gunStarts) if (gunThere(s.e) && !gunHas(gunIced, s.e) && !gunHas(gunGlued, s.e)) VEHICLE::SET_VEHICLE_FORWARD_SPEED(s.e, s.speed, FALSE);
    gunStarts.clear();
    if (!gunMode) return;
    PLAYER::DISABLE_PLAYER_FIRING(static_cast<Any>(PLAYER::GET_PLAYER_INDEX()), TRUE);
    static ULONGLONG checked;
    if (now - checked > 500) { checked = now; gunCheck(now); }
    gunRopeTick(now);
    gunFlyTick(now);
    gunLiftTick(now);
    gunSizeTick();
    gunPoseTick();
    gunPartyTick(now);
    if (!here(me())) return;
    gunMadeOne = false;
    if (!Trig.held) gunLast = Entity{};
    if (Trig.hit) gunClicked = now;
    const int pace = GUNS[gunMode].pace;
    if (Trig.hit || (Trig.held && pace && now - gunFired >= static_cast<ULONGLONG>(pace))) gunFire(Trig.hit, now);
    if (gunTwin.valid() && (!gunPressed() || now - gunFired > 600)) {
        const Entity e = gunTwin;
        gunTwin = Entity{};
        if (gunThere(e)) gunCopy(e);
    }
    gunLoad(now);
    if (!gunOwed) return;
    const ULONGLONG t = GetTickCount64();  // that click came before anything was ready
    if (t - gunOwed > 3000) gunOwed = 0;
    else if (gunThrow(look(150), t)) { gunFired = t; gunOwed = 0; }
}
void gunEnd() {
    gunUnpick();
    gunLetGo();
    while (!gunIced.empty()) { const Entity e = gunIced.back().e; gunThaw(gunIced.size() - 1); if (!ENTITY::IS_ENTITY_AN_OBJECT(e)) gunLand(e); }  // a thing may hang on a wall
    while (!gunLifts.empty()) { const GunLift l = gunLifts.back(); gunPop(gunLifts.size() - 1); if (!l.stiff && at(l.e).z > l.from.z + .5f) gunLand(l.e); }
    while (!gunGlued.empty()) { const Entity e = gunGlued.back().e; gunUnstick(gunGlued.size() - 1); gunLand(e); }
    while (!gunDancers.empty()) gunSitOut(gunDancers.size() - 1);
    for (auto& s : gunSizes) gunPlain(s.e);
    gunSizes.clear();
    if (gunParty.loud && !D.kind) send("music off");
    gunParty.loud = false;
    gunShots.clear(); gunBlows.clear(); gunRunners.clear();
    gunUnload();
    for (auto l : {&gunCars, &gunFolk, &gunToys, &gunBalls}) gunClear(*l);
}
Value gunValue("gun", 0, [](float v) {
    gunMode = v >= 1 && v < 20 ? static_cast<int>(v) : 0;
    gunRest = gunRefused = 0;
    if (!gunMode) return gunEnd();
    if (gunDancers.empty()) gunParty.move = rand() % 24;
    gunUnpick();
    gunUnload();
    note(GUNS[gunMode].hint);
});
Tick gunTicks(gunTick);
Calm gunCalm(gunEnd);
