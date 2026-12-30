// The toy box: toys one by one where the player looks, build mode, ready-made sets and a ramp on a key. Everything made here
// is in one list. What was asked for together has one number, and is taken back, put away and capped as one.
// How a piece is meant: ' ' stays as it was put, 'l' drops at once, 's' stands still until something touches its set, 'x' the
// same for explosive barrels, 'd' a giant domino, 'f' one toy that has to fit where the player looks, 'p' a parked car,
// 't' a car on top of the one before, 'b' the disco ball, 'r' something just put down:
// what is big is held in place once it lies still, and what falls through the ground is put back and held.
struct BuildToy { Entity e; bool wheels; int set; char how; float h; Vector3 home; bool known; ULONGLONG fell, pushed; int way; };  // fell: when a domino fell or barrels came loose. way: where a domino fell, 1 along the row, -1 back
struct BuildJob { Kind kind; uint64_t key; Vector3 p, r; char how; int set; std::string say; };
struct BuildTip { Entity e; Vector3 f; int frames; };
struct BuildFuse { Entity e; ULONGLONG at; };
std::deque<BuildToy> buildToys;
std::deque<BuildJob> buildJobs;    // still to be made, one a frame
std::vector<BuildTip> buildTips;   // dominoes being pushed
std::vector<BuildFuse> buildFuses; // barrels about to go off
int buildSet;                      // the newest number
constexpr uint64_t BUILD_RAMP = "racing_ramp_papa_3x5_20deg_01a"_prop, BUILD_BOX = "container_01a"_prop, BUILD_BANG = "barrel_exp_01a"_prop;
struct { Entity e; uint64_t key = BUILD_RAMP; std::string name = "Ramp"; Vector3 lo, hi; float turned = 0; bool was = false, again = false, want = false; ULONGLONG next = 0; } buildPick;  // build mode's toy
struct { Entity e[2]; int set = 0; ULONGLONG next = 0; } buildRamp;  // the ramp on a key: set is 0 while it waits out of sight
struct { Entity ball; Vector3 p; double t = 0, last = 0; int song = 0; ULONGLONG pulse = 0; } buildParty;
void buildModeFlip(bool on);
void buildKeyFlip(bool on);
Switch buildMode("build", buildModeFlip), buildKey("rampkey", buildKeyFlip);

bool buildThere(Entity e) { return e.valid() && ENTITY::DOES_ENTITY_EXIST(e); }
void buildGone(Entity& e) { if (buildThere(e)) remove(e); e = Entity{}; }
Vector3 buildDir(float h) { return vec(-std::sin(h), std::cos(h), 0); }
float buildView() { const Vector3 d = camera(); return std::atan2(-d.x, d.y); }
void buildPlace(Entity e, Vector3 p, Vector3 r) { ENTITY::SET_ENTITY_ROTATION(e, r, 2, TRUE); ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, p, FALSE, FALSE, FALSE, 0.f); }

// ---- The ground ----
// How high it is at a spot. On water that is the water, and past an edge the height stays, so that sets on a roof or in the air work too.
float buildFloor(Vector3 p, float deep = 5) {
    float z = p.z, w = 0;
    if (!floorAt(p, &z) || z < p.z - deep) z = p.z;
    if (water(vec(p.x, p.y, p.z + 50), &w) && w > z + .5f && w < p.z + 3) z = w;
    return z;
}
// From a spot on the ground to another one, following the ground in short steps.
Vector3 buildGo(Vector3 p, float h, float along, float side = 0) {
    const Vector3 f = buildDir(h);
    const int n = 1 + static_cast<int>(std::hypot(along, side) / 5);
    const float a = along / static_cast<float>(n), s = side / static_cast<float>(n);
    for (int i = 0; i < n; i++) { p.x += f.x * a + f.y * s; p.y += f.y * a - f.x * s; p.z = buildFloor(p); }
    return p;
}
// Where a set begins: ahead in the view on foot, ahead of the car while driving, further off the faster it goes.
Vector3 buildStart(float foot, float driving, float* h) {
    const Vehicle v = car();
    Vector3 p = at(mover());
    *h = v.valid() ? ENTITY::GET_ENTITY_HEADING(v) : buildView();
    p.z -= v.valid() ? .5f : 1.f;
    p.z = buildFloor(p);
    return buildGo(p, *h, v.valid() ? driving + ENTITY::GET_ENTITY_SPEED(v) * 1.5f : foot);
}
// Something from LO to HI long that begins at P and leans as the ground does.
void buildLie(Vector3 p, float h, float lo, float hi, Vector3* to, Vector3* r) {
    const float a = std::clamp(std::atan2(buildGo(p, h, hi - lo).z - p.z, hi - lo), -.3f, .3f);
    const Vector3 f = buildDir(h);
    *to = vec(p.x - f.x * lo * std::cos(a), p.y - f.y * lo * std::cos(a), p.z - lo * std::sin(a));
    *r = vec(a, 0, h);
}

// ---- The list ----
void buildHide() {
    buildRamp.set = 0;
    const Vector3 p = at(me());
    for (auto& e : buildRamp.e) if (buildThere(e)) {
        ENTITY::SET_ENTITY_VISIBLE(e, FALSE);
        ENTITY::SET_ENTITY_COLLISION(e, FALSE, FALSE, FALSE);
        ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, vec(p.x, p.y, p.z + 100), FALSE, FALSE, FALSE, 0.f);
    }
}
// What isn't built yet of a set won't be. False when it was complete.
bool buildStop(int set) {
    const size_t n = buildJobs.size();
    buildJobs.erase(std::remove_if(buildJobs.begin(), buildJobs.end(), [&](const BuildJob& j) { return j.set == set; }), buildJobs.end());
    return buildJobs.size() < n;
}
// Takes a set away. False when nothing of it was left.
bool buildDrop(int set) {
    bool any = buildStop(set);
    for (size_t i = buildToys.size(); i--;) if (buildToys[i].set == set) {
        const Entity e = buildToys[i].e;
        buildToys.erase(buildToys.begin() + static_cast<long>(i));
        if (!buildThere(e)) continue;
        any = true;
        if (e == car()) made(e); else remove(e);  // the player sits in it: "Clear the area" takes it later
    }
    if (set && set == buildRamp.set) { buildHide(); any = true; }
    return any;
}
void buildKeep(Entity e, bool wheels, int set, char how, float h) {
    buildToys.erase(std::remove_if(buildToys.begin(), buildToys.end(), [](const BuildToy& t) { return t.how != 's' && t.how != 'x' && !buildThere(t.e); }), buildToys.end());
    size_t n = 0;
    int oldest = set;
    for (auto& t : buildToys) if (t.wheels == wheels) n++, oldest = std::min(oldest, t.set);
    if (n >= (wheels ? 14u : 60u) && oldest != set) buildDrop(oldest);
    buildToys.push_back({e, wheels, set, how, h, {}, false, 0, 0, 0});
}
// Ramps and big things hold what drives over them. Loose they would slide away under the wheels.
bool buildRampy(const std::string& name) { return name.find("ramp") != std::string::npos || name.find("Ramp") != std::string::npos; }
bool buildBig(const std::string& name, Vector3 lo, Vector3 hi) {
    return buildRampy(name) || std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z}) > 4.5f;
}
void buildRoot(BuildToy& t, bool big) { t.how = 'r'; t.fell = GetTickCount64(); t.way = big; t.home = at(t.e); }
// What was just made hangs still, wherever it is, until it is moved once.
void buildWake(BuildToy& t) {
    const bool tower = t.wheels && t.how == 's';
    t.how = ' ';
    if (!buildThere(t.e)) return;
    if (t.wheels) { ENTITY::FREEZE_ENTITY_POSITION(t.e, FALSE); VEHICLE::SET_VEHICLE_FORWARD_SPEED(t.e, 1.f, FALSE); }
    ENTITY::SET_ENTITY_VELOCITY(t.e, vec(tower ? rnd(-.8f, .8f) : 0, tower ? rnd(-.8f, .8f) : 0, -.3f));
}
bool buildNew() {
    if (buildJobs.size() > 40) { note("Still busy with the last one"); return false; }
    buildSet++;
    return true;
}
void buildAdd(uint64_t key, Vector3 p, Vector3 r, char how, const std::string& say = "") { if (key) buildJobs.push_back({how == 'p' || how == 't' ? CARS : TOYS, key, p, r, how, buildSet, say}); }

// Where a thing of this size stands when the player looks there: on the ground or whatever is there, beside a wall, never
// around the player. With nothing in reach it hangs in the air there (build mode) or stands 6 m ahead.
Vector3 buildSpot(Vector3 lo, Vector3 hi, float h, Entity skip, bool air, bool ramp) {
    const Vector3 d = camera(), o = at(mover()), u = buildDir(buildView());
    const float range = air ? 25.f : 40.f, c = std::cos(h), s = std::sin(h), mx = (lo.x + hi.x) / 2, my = (lo.y + hi.y) / 2;
    auto half = [&](float x, float y) { return std::abs(x * c + y * s) * (hi.x - lo.x) / 2 + std::abs(y * c - x * s) * (hi.y - lo.y) / 2; };
    Ray r = look(range);
    if (skip.valid() && r.e == skip) {  // on behind it, but no further than without it, or it would jump away
        const float left = std::max(.1f, range - dist(o, r.p));
        r = ray(r.p, vec(r.p.x + d.x * left, r.p.y + d.y * left, r.p.z + d.z * left), skip);
    }
    float z = 0;
    if (d.z < -.02f && water(vec(r.p.x, r.p.y, r.p.z + 50), &z) && z > r.p.z + .3f && z < o.z + 1) {  // a ray goes on under water: back to where it went in
        const float k = (r.p.z - z) / d.z;
        r.hit = true; r.p = vec(r.p.x - d.x * k, r.p.y - d.y * k, z); r.n = vec(0, 0, 1);
    }
    Vector3 p = r.p;
    const float n = std::hypot(r.n.x, r.n.y);
    if (!r.hit && air) { p.z -= (hi.z - lo.z) / 2; if (floorAt(vec(p.x, p.y, o.z), &z) && z > p.z) p.z = z; }
    else if (!r.hit) { p = vec(o.x + u.x * 6, o.y + u.y * 6, o.z - 1); p.z = buildFloor(p, 1000); }
    else if (r.n.z < .5f || (r.e.valid() && isPed(r.e))) {  // a wall, a ceiling or a person: the ground beside or below, not the awning above
        const float k = n > .1f ? (half(r.n.x / n, r.n.y / n) + .05f) / n : 0;
        p.x += r.n.x * k; p.y += r.n.y * k;
        if (floorAt(vec(p.x, p.y, p.z - (r.n.z < -.5f ? 3.f : 1.7f)), &z) || floorAt(p, &z)) p.z = z;
    }
    const float gap = (p.x - o.x) * u.x + (p.y - o.y) * u.y - half(u.x, u.y), need = std::max(0.f, (car().valid() ? 3.5f : .9f) - gap);
    // Ramps reach a little below their own ground, for a flush edge. Anything else would fall through the ground from there.
    return vec(p.x + u.x * need - mx * c + my * s, p.y + u.y * need - mx * s - my * c, p.z + (ramp && std::abs(lo.z) < .13f ? 0 : .02f - lo.z));
}

// Makes the next piece. True when that took its time.
bool buildNext() {
    if (buildJobs.empty()) return false;
    const BuildJob j = buildJobs.front();
    buildJobs.pop_front();
    if (dist(at(me()), j.p) > 250) { buildJobs.clear(); return false; }  // the player is somewhere else by now
    static float top;
    static int tower;
    if (j.how == 't' && tower != j.set) { tower = j.set; top = j.p.z; }
    // Made high above and set down in one go: turned in place it would knock against its neighbours.
    const Entity e = make(j.kind, j.key, vec(j.p.x, j.p.y, j.p.z + 30), j.kind == CARS ? j.r.z : 0);
    if (!e.valid()) { if (!j.say.empty()) note("The game refused that one"); return true; }
    Vector3 p = j.p, r = j.r, lo, hi;
    if (!box(j.key, &lo, &hi)) { lo = vec(-1, -2.3f, -.6f); hi = vec(1, 2.3f, .9f); }
    char how = j.how;
    if (how == 'f') { r = vec(0, 0, buildView()); p = buildSpot(lo, hi, r.z, Entity{}, false, buildRampy(j.say)); }
    if (how == 'p') p.z += .04f - lo.z;
    if (how == 't') { p.z = top + .04f - lo.z; top = p.z + hi.z; how = 's'; ENTITY::FREEZE_ENTITY_POSITION(e, TRUE); }
    buildPlace(e, p, r);
    buildKeep(e, j.kind == CARS, j.set, how, r.z);
    if (how == 'f' || how == 'p' || how == 'l') buildWake(buildToys.back());
    if (how == 'f') buildRoot(buildToys.back(), buildBig(j.say, lo, hi));
    if (how == ' ') ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);  // what was just made hangs still by itself, but only until something touches it
    if (j.key == BUILD_BANG) buildToys.back().how = 'x';
    else if (j.kind == TOYS && ENTITY::GET_ENTITY_SPEED(e) > .1f) ENTITY::SET_ENTITY_VELOCITY(e, vec(0, 0, 0));  // it had begun to fall up there
    if (how == 'b') { buildParty.ball = e; buildParty.p = p; buildParty.t = 0; buildParty.song = rand() % 12; }
    if (!j.say.empty()) note(j.say);
    return true;
}

// ---- What stands until it is touched ----
void buildTip(BuildToy& t, int way, ULONGLONG now) {
    if (now - t.pushed < 1500) return;
    t.pushed = now;
    const Vector3 f = buildDir(t.h);
    const float k = static_cast<float>(way);
    buildTips.push_back({t.e, vec(f.x * k, f.y * k, 0), 5});
}
float buildLean(Entity e) { const Vector3 r = ENTITY::GET_ENTITY_ROTATION(e, 2); return std::max(std::abs(r.x), std::abs(r.y)); }
// Something ran into a set. What hasn't moved yet would hang in the air without what it stood on.
void buildCrash(int set, ULONGLONG now) {
    buildStop(set);
    for (auto& t : buildToys) if (t.set == set && (t.how == 's' || t.how == 'x')) {
        const char was = t.how;
        if (buildThere(t.e) && t.known && dist(at(t.e), t.home) > .05f) t.how = ' '; else buildWake(t);
        if (was == 'x') { t.how = was; t.fell = now; }  // loose barrels still go off together
    }
}
// One barrel went off: the others follow, the nearest ones first.
void buildLight(int set, Vector3 from, ULONGLONG now) {
    buildStop(set);
    std::vector<std::pair<float, Entity>> l;
    for (auto& t : buildToys) if (t.set == set && t.how == 'x') { if (buildThere(t.e)) l.push_back({dist(at(t.e), from), t.e}); t.how = ' '; }
    std::sort(l.begin(), l.end(), [](auto& a, auto& b) { return a.first < b.first; });
    for (size_t i = 0; i < l.size(); i++) buildFuses.push_back({l[i].second, now + 90 * i});
}
void buildWatch(ULONGLONG now) {
    if (buildToys.empty()) return;
    const Vehicle v = car();
    if (v.valid()) for (size_t i = 0; i < buildToys.size(); i++) if (buildToys[i].e == v && buildToys[i].how == ' ') {  // what the player drives is theirs, no toy any more
        made(v);
        buildToys.erase(buildToys.begin() + static_cast<long>(i));
        break;
    }
    const Vector3 o = at(mover());
    const float reach = v.valid() ? 3.4f : 1.3f;
    int hit = 0, lit = 0;
    Vector3 from;
    for (int i = 0; i < static_cast<int>(buildToys.size()); i++) {
        BuildToy& t = buildToys[static_cast<size_t>(i)];
        if (t.how == 'r') {
            float z;
            const ULONGLONG since = now - t.fell;
            const bool there = buildThere(t.e), sunk = there && floorAt(t.home, &z) && at(t.e).z < std::min(z, t.home.z) - 1.2f;  // some have no body of their own
            if (sunk) ENTITY::SET_ENTITY_COORDS_NO_OFFSET(t.e, t.home, FALSE, FALSE, FALSE, 0.f);
            if (!there || sunk || since > 6000 || (t.way && since > 1000 && ENTITY::GET_ENTITY_SPEED(t.e) < .05f)) {
                if (there && (sunk || t.way)) ENTITY::FREEZE_ENTITY_POSITION(t.e, TRUE);
                t.how = ' '; t.way = 0; t.fell = 0;
            }
            continue;
        }
        if (t.how != 's' && t.how != 'x' && t.how != 'd') continue;
        const bool there = buildThere(t.e);
        if (there && !t.known) {
            t.home = at(t.e); t.known = true;
            if (t.wheels) ENTITY::FREEZE_ENTITY_POSITION(t.e, FALSE);  // thawed it still hangs, but gives way when it is hit
            continue;
        }
        if (t.how == 'x' && (!there || ENTITY::GET_ENTITY_HEALTH(t.e) < 995)) { lit = t.set; from = there ? at(t.e) : t.home; continue; }
        if (t.how != 'd') { if (!there || (!t.fell && dist(at(t.e), t.home) > .15f)) hit = t.set; continue; }
        if (!there) { t.how = ' '; continue; }
        if (!t.fell) {
            const float x = o.x - t.home.x, y = o.y - t.home.y;
            const Vector3 f = buildDir(t.h);
            const float along = x * f.x + y * f.y, side = x * f.y - y * f.x;
            if (buildLean(t.e) > .35f) { t.fell = now; t.way = ENTITY::GET_ENTITY_ROTATION(t.e, 2).x > 0 ? -1 : 1; }
            else if (std::abs(along) < reach && side > -3.9f && side < 1.7f && std::abs(o.z - t.home.z) < 3) buildTip(t, along < 0 ? 1 : -1, now);  // a person alone couldn't push it over
            continue;
        }
        if (now - t.fell < 700) continue;
        t.how = ' ';
        // By now the next one is falling as well. If this one missed it, it gets a push.
        for (int k = i + t.way; k >= 0 && k < static_cast<int>(buildToys.size()); k += t.way) {
            BuildToy& n = buildToys[static_cast<size_t>(k)];
            if (n.set != t.set) continue;
            if (n.how == 'd' && !n.fell && buildThere(n.e) && buildLean(n.e) < .1f) buildTip(n, t.way, now);
            break;
        }
    }
    if (lit) buildLight(lit, from, now); else if (hit) buildCrash(hit, now);
}

// ---- The party: a song from the speakers, softer the further away, and the ball turns ----
void buildDisco(ULONGLONG now) {
    auto& b = buildParty;
    if (!b.ball.valid()) return;
    if (!buildThere(b.ball)) { b.ball = Entity{}; if (!D.kind) send("music off"); return; }
    const double t = seconds(), step = t - b.last;
    b.last = t;
    const float away = dist(at(me()), b.p);
    if (away > 45) return;  // without a line from here the song ends by itself
    if (step < .5) b.t += step * g_timeScale;
    const float a = static_cast<float>(std::fmod(b.t, 6283.));
    ENTITY::SET_ENTITY_ROTATION(b.ball, vec(0, 0, std::fmod(a * .8f, 6.2832f)), 2, TRUE);
    for (float i = 0; i < 3; i++) {
        const uint32_t c = hue(a * .11f + i / 3);
        GRAPHICS::DRAW_LIGHT_WITH_RANGE(vec(b.p.x + std::cos(a * 1.3f + i * 2.1f) * 3, b.p.y + std::sin(a * 1.3f + i * 2.1f) * 3, b.p.z - 1.2f), static_cast<int>(c >> 16), static_cast<int>(c >> 8 & 255), static_cast<int>(c & 255), 9.f, 6.f);
    }
    if (D.kind || now - b.pulse < 250) return;  // a dance has its own song
    b.pulse = now;
    char l[96];
    snprintf(l, sizeof(l), "music %s %.2f %.3f %.2f", SONGS[b.song].file, g_volume * std::clamp(1 - (away - 6) / 39, 0.f, 1.f), b.t, g_timeScale);
    send(l);
}

// ---- Build mode ----
void buildFollow(bool put = false) {
    auto& b = buildPick;
    const float h = std::remainder(buildView() + b.turned, 6.2831853f);
    const Vector3 p = buildSpot(b.lo, b.hi, h, b.e, true, buildRampy(b.name));
    if (put) { ENTITY::SET_ENTITY_COLLISION(b.e, TRUE, TRUE, FALSE); ENTITY::RESET_ENTITY_ALPHA(b.e); }  // solid after the look, which it would be in the way of, and before its last move
    buildPlace(b.e, p, vec(0, 0, h));
    ENTITY::SET_ENTITY_VELOCITY(b.e, vec(0, 0, 0));  // or its fall adds up from frame to frame
}
void buildModeFlip(bool on) {
    auto& b = buildPick;
    buildGone(b.e);
    b.was = true;  // a button still down from the menu doesn't count
    b.again = b.want = false;
    b.turned = 0;
    b.next = 0;
    if (!b.key) { b.key = BUILD_RAMP; b.name = "Ramp"; }
    if (on) note("Close the menu, then click to place it");
}
void buildHand() {
    auto& b = buildPick;
    if (!buildMode.on) return;
    if (tapped('Y')) { turn(buildMode, false); return note("Build mode is off"); }
    if (!b.key) return;
    // The click is for the toy alone: no shot and no punch. A click kept from the game may only be seen by getMouseState.
    PLAYER::DISABLE_PLAYER_FIRING(static_cast<Any>(PLAYER::GET_PLAYER_INDEX()), TRUE);
    if (!g_open) blockGameInput(VH_BLOCK_MOUSE);
    VhMouse m{};
    m.size = sizeof(m);
    VhPad s{};
    const bool press = down(VK_LBUTTON) || (getMouseState(&m) && (m.buttons & 1)) || (!car().valid() && getPadState(&s) && s.rightTrigger > 90);
    const bool click = (press && !b.was) || b.want;
    b.was = press;
    b.want = false;
    if (!buildThere(b.e)) return;
    if (down('T') && !g_typing) b.turned += dt() * 1.6f;
    const bool put = click && !g_open && here(me());
    buildFollow(put);
    if (!put) return;
    buildKeep(b.e, false, ++buildSet, ' ', 0);
    buildWake(buildToys.back());
    buildRoot(buildToys.back(), buildBig(b.name, b.lo, b.hi));
    if (b.key == BUILD_BANG) buildToys.back().how = 'x';
    b.e = Entity{};
    b.next = 0;
    b.again = true;
}
void buildShow(ULONGLONG now) {
    auto& b = buildPick;
    if (!buildMode.on || !b.key || now < b.next || buildThere(b.e)) return;
    const Vector3 o = at(mover());
    b.e = make(TOYS, b.key, vec(o.x, o.y, o.z + 30));
    b.next = GetTickCount64() + 500;
    b.want = b.again && (GetAsyncKeyState(VK_LBUTTON) & 1);  // clicked again while this one was being made
    b.again = false;
    if (!b.e.valid()) { b.key = 0; return note("The game refused " + b.name); }
    if (!box(b.key, &b.lo, &b.hi)) { b.lo = vec(-1, -1, 0); b.hi = vec(1, 1, 1); }
    ENTITY::SET_ENTITY_COLLISION(b.e, FALSE, FALSE, FALSE);
    ENTITY::SET_ENTITY_ALPHA(b.e, 190, FALSE);
    buildFollow();
}

// ---- The ramp on a key ----
void buildKeyFlip(bool on) {
    buildRamp.set = 0;
    buildRamp.next = 0;
    if (!on) for (auto& e : buildRamp.e) buildGone(e);
}
void buildDrive() {
    static Vector3 was;
    static bool want;
    if (!buildKey.on) { want = false; return; }
    const Vector3 p = at(mover());
    const float x = p.x - was.x, y = p.y - was.y, l = std::hypot(x, y);
    was = p;
    Vehicle v;
    if (tapped('T') && !(buildMode.on && buildThere(buildPick.e)) && needCar(v)) want = true;
    v = car();
    if (!v.valid()) want = false;
    if (!want || !buildThere(buildRamp.e[0]) || !buildThere(buildRamp.e[1])) return;
    if (buildRamp.set) return buildHide();  // out of the way first, or the new one could be laid on top of the old one
    want = false;
    const float speed = ENTITY::GET_ENTITY_SPEED(v), h = speed > 3 && l > .02f && l < 5 ? std::atan2(-x, y) : ENTITY::GET_ENTITY_HEADING(v);  // where it goes, not where it points
    Vector3 g = vec(p.x, p.y, p.z - .5f), to, r;
    g.z = buildFloor(g, 1000);  // the road below, also while the car flies over it
    buildLie(buildGo(g, h, std::clamp(8 + speed * 1.2f, 12.f, 70.f)), h, -2.63f, 2.25f, &to, &r);
    for (int i = 0; i < 2; i++) {
        const float s = i ? 1.53f : -1.53f;
        ENTITY::SET_ENTITY_COLLISION(buildRamp.e[i], TRUE, TRUE, FALSE);
        buildPlace(buildRamp.e[i], vec(to.x + std::cos(h) * s, to.y + std::sin(h) * s, to.z), r);
        ENTITY::SET_ENTITY_VISIBLE(buildRamp.e[i], TRUE);
    }
    buildRamp.set = ++buildSet;
}
// Made beforehand, so that it is there the moment the key goes down.
bool buildReady(ULONGLONG now) {
    if (!buildKey.on || now < buildRamp.next || !car().valid()) return false;
    const Vector3 o = at(mover());
    for (auto& e : buildRamp.e) if (!buildThere(e)) {
        e = make(TOYS, BUILD_RAMP, vec(o.x, o.y, o.z + 40));
        if (e.valid()) ENTITY::FREEZE_ENTITY_POSITION(e, TRUE);
        buildHide();
        buildRamp.next = GetTickCount64() + (e.valid() ? 100 : 3000);
        return true;
    }
    buildRamp.next = now + 1000;
    if (!buildRamp.set && dist(at(buildRamp.e[0]), o) > 160) buildHide();  // it comes along: what is far away may not be whole any more
    return false;
}

// ---- Ready-made ----
const float BUILD_PI = 3.1415927f;
// Two ramps side by side from P on: one alone is hardly wider than a car.
void buildRamps(uint64_t key, float lo, float hi, Vector3 p, float h) {
    Vector3 to, r;
    buildLie(p, h, lo, hi, &to, &r);
    for (float s : {-1.51f, 1.51f}) buildAdd(key, vec(to.x + std::cos(h) * s, to.y + std::sin(h) * s, to.z), r, ' ');
}
// The highest ground under something that has to be level.
Vector3 buildLevel(Vector3 p, float r) {
    float z = p.z;
    for (float x : {-r, r}) for (float y : {-r, r}) z = std::max(z, buildFloor(vec(p.x + x, p.y + y, p.z)));
    return vec(p.x, p.y, z + .02f);
}
Deed buildRampSet("setramp", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildStart(8, 28, &h);
    buildRamps("racing_ramp_papa_vicecity_01a"_prop, -2.67f, 11.01f, o, h);
});
// 18 m from ramp to ramp: enough speed is about 60 km/h.
Deed buildJumpSet("setjump", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildStart(10, 40, &h);
    buildRamps(BUILD_RAMP, -2.63f, 2.25f, o, h);
    buildRamps(BUILD_RAMP, -2.63f, 2.25f, buildGo(o, h, 28.1f), h + BUILD_PI);
    for (float i = 0; i < 5; i++) buildAdd(oneOf(g_castCars), buildGo(o, h, 6.9f + 3.3f * i), vec(0, 0, h + BUILD_PI / 2), 'p');
});
// Containers end to end, two abreast: up, over and down again. The first and the last ones lie in the ground up to their
// edge, those are the ramps.
Deed buildSkySet("setsky", [] {
    if (!buildNew()) return;
    const float up[] = {.16f, .32f, .32f, .16f}, len = 12.2f, high = 2.82f;
    float h, climb = 0, k = 1;
    const Vector3 o = buildStart(8, 25, &h), f = buildDir(h);
    for (float a : up) climb += len * std::sin(a);
    // The way down is as steep as it takes to meet the ground at the other end.
    const float drop = climb + o.z - buildGo(o, h, 106.7f).z;
    for (int i = 0; i < 6; i++) { float now = 0; for (float a : up) now += len * std::sin(k * a); k = std::clamp(k * drop / now, .2f, 1.7f); }
    float x = 0, z = o.z + .03f;  // where the road has got to
    for (int i = 0; i < 9; i++) {
        const float a = i < 4 ? up[i] : i == 4 ? 0 : -k * up[8 - i], c = std::cos(a), s = std::sin(a), m = x + len / 2 * c + high * s;
        for (float w : {-1.32f, 1.32f}) buildAdd(BUILD_BOX, vec(o.x + f.x * m + f.y * w, o.y + f.y * m - f.x * w, z + len / 2 * s - high * c), vec(a, 0, h), ' ');
        x += len * c;
        z += len * s;
    }
});
Deed buildPyramidSet("setpyramid", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildLevel(buildStart(12, 35, &h), 1), f = buildDir(h);
    for (int n = 3; n; n--) for (int i = 0; i < n * n; i++) {
        const float mid = static_cast<float>(n - 1) / 2, a = (static_cast<float>(i / n) - mid) * .7f, s = (static_cast<float>(i % n) - mid) * .7f;
        buildAdd(BUILD_BANG, vec(o.x + f.x * a + f.y * s, o.y + f.y * a - f.x * s, o.z + static_cast<float>(3 - n) * .885f), vec(0, 0, h), 'x');
    }
});
Deed buildHaySet("sethay", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildLevel(buildStart(10, 35, &h), 2), f = buildDir(h);
    for (int row = 0; row < 4; row++) for (int i = 0, n = 5 - row % 2; i < n; i++) {  // laid like bricks
        const float s = (static_cast<float>(i) - static_cast<float>(n - 1) / 2) * 1.13f;
        buildAdd("haybale_01a"_prop, vec(o.x + f.y * s, o.y - f.x * s, o.z + .03f + static_cast<float>(row) * .545f), vec(0, 0, h + BUILD_PI / 2), 's');
    }
});
Deed buildTowerSet("settower", [] {
    if (g_castCars.empty()) return note("No cars to stack yet, try again soon");
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildStart(9, 30, &h);
    for (int i = 0; i < 5; i++) buildAdd(oneOf(g_castCars), o, vec(0, 0, h + BUILD_PI / 2), 't');
});
Deed buildRingSet("setring", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildStart(0, 0, &h);
    for (int i = -3; i < 4; i++) {  // seven sides of eight, the way out is behind
        const float a = h + static_cast<float>(i) * BUILD_PI / 4, t = a + BUILD_PI / 2;
        Vector3 to, r;
        buildLie(buildGo(buildGo(o, a, 16.05f), t, -6.1f), t, -6.1f, 6.1f, &to, &r);
        buildAdd(BUILD_BOX, to, r, ' ');
    }
});
Deed buildPartySet("setparty", [] {
    if (!buildNew()) return;
    float h;
    const Vector3 o = buildStart(5, 20, &h);
    auto put = [&](uint64_t key, float along, float side, float up, float turned, char how) { Vector3 p = buildGo(o, h, along, side); p.z += up; buildAdd(key, p, vec(0, 0, h + turned), how); };
    put("disco_ball_01a"_prop, 5, 0, 4.2f, 0, 'b');
    put("balloon_display_arch_01a"_prop, 0, 0, 0, 0, ' ');
    for (float s : {-1.f, 1.f}) {
        put("speaker_stage_01c"_prop, 9.5f, 2.6f * s, 1.43f, BUILD_PI, ' ');
        put("balloon_bunch_01a"_prop, 9, 4.6f * s, 0, 0, ' ');
        put("beachball_01a"_prop, 2.5f, 1.6f * s, .3f, 0, 'l');
    }
    put("drum_kit_01a"_prop, 9.5f, 0, .1f, BUILD_PI, ' ');
    put("inflatable_beer_and_ice_01a"_prop, 14, 0, .1f, 0, 'l');
    put("inflatable_flamingo_01a"_prop, 4, -4, .1f, -.8f, 'l');
    put("inflatable_pelican_01a"_prop, 4, 4, .2f, .8f, 'l');
    put("inflatable_alligator_01a"_prop, 7.2f, -4.6f, .1f, -1.2f, 'l');
    put("inflatable_turtle_01a"_prop, 7.2f, 4.6f, .2f, 1.2f, 'l');
    put("jukebox_01a"_prop, 7.5f, 6.8f, 0, BUILD_PI / 2, ' ');
    put("paddlingpool_01a"_prop, 4.5f, -8, .05f, 0, 'l');
});
Deed buildDominoSet("setdomino", [] {
    if (!buildNew()) return;
    float h;
    Vector3 p = buildStart(9, 30, &h);
    for (int i = 0; i < 14; i++) {  // a long S that ends in the direction it began
        const float a = h + .4f * std::sin(static_cast<float>(i) * 2 * BUILD_PI / 13);
        buildAdd("statue_hand_01a"_prop, vec(p.x, p.y, p.z + .03f), vec(0, 0, a), 'd', i == 13 ? "Walk or drive into the first hand" : "");
        p = buildGo(p, a, 3.6f);
    }
});

// ---- From the menu ----
Said buildToy("toy", [](const std::string& key, const std::string& name) {
    const uint64_t k = strtoull(key.c_str(), nullptr, 16);
    if (buildMode.on) {
        buildGone(buildPick.e);
        buildPick.key = k; buildPick.name = name; buildPick.next = 0;
        return note(name + ": click to put it down");
    }
    if (buildNew()) buildAdd(k, at(me()), {}, 'f', "Here is " + name);
});
Deed buildUndo("undo", [] {
    for (;;) {
        int last = buildRamp.set;
        for (auto& t : buildToys) last = std::max(last, t.set);
        for (auto& j : buildJobs) last = std::max(last, j.set);
        if (!last) return note("There is no toy to take back");
        if (buildDrop(last)) return note("Taken back");  // else it had gone by itself: the one before
    }
});
void buildClear() {
    buildJobs.clear();
    buildHide();
    while (!buildToys.empty()) buildDrop(buildToys.back().set);
}
Deed buildAway("cleartoys", [] { buildClear(); note("Every toy is put away"); });
Calm buildCalm(buildClear);

void buildTick() {
    const ULONGLONG now = GetTickCount64();
    static ULONGLONG when;
    for (size_t i = buildTips.size(); i--;) {
        BuildTip& t = buildTips[i];
        const bool there = buildThere(t.e);
        if (there) { ENTITY::SET_ENTITY_ANGULAR_VELOCITY(t.e, vec(-t.f.y * 2.5f, t.f.x * 2.5f, 0)); ENTITY::SET_ENTITY_VELOCITY(t.e, vec(t.f.x * 2.25f, t.f.y * 2.25f, 0)); }
        if (!there || !--t.frames) buildTips.erase(buildTips.begin() + static_cast<long>(i));
    }
    for (size_t i = 0; i < buildFuses.size(); i++) if (now >= buildFuses[i].at) {
        Entity e = buildFuses[i].e;
        buildFuses.erase(buildFuses.begin() + static_cast<long>(i));
        if (buildThere(e)) { const Vector3 p = at(e); buildGone(e); FIRE::ADD_EXPLOSION(vec(p.x, p.y, p.z + .4f), 2, 1.f, TRUE, FALSE, .5f); }
        break;
    }
    if (now - when >= 100) { when = now; buildWatch(now); }
    buildDisco(now);
    buildDrive();
    buildHand();
    if (!buildReady(now) && !buildNext()) buildShow(now);  // one thing a frame at most
}
Tick buildTicks(buildTick);
