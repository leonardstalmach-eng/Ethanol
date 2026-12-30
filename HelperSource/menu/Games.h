// Games: car bowling, zombies, a bomb in the car, the floor is lava and fights, of which one runs at a time. Beside them
// chaos mode, enemies and guards. What this file makes is in its own lists, is capped there and goes with them.
bool sandboxSet(const std::string& k, const std::string& rest);  // further down in Sandbox.h
struct GameNow {
    enum { NONE, BOWL, ZOMBIES, BOMB, LAVA, FIGHT };
    int kind = NONE, phase = 0, round = 0, score = 0, queue = 0, tries = 0, fails = 0, pin = 0, team[2] = {};
    float t = 0, grace = 0, heat = 0, closest = 0, h = 0;  // t: seconds played. grace: seconds before it hurts
    bool gun = false, lost = false;
    ULONGLONG at = 0, next = 0, fired = 0, burn = 0, flame = 0;
    Entity e;   // the car with the bomb, or what the player stands on
    Vector3 p, side[2];
} gameNow;
// hops: throws itself at the other, as it won't fight. was: how far off it was at the last order.
struct GameMan { Ped e; int team, side, does; bool ready, hops; float pace, was; Ped foe; ULONGLONG order, bite, down, hop, stirred; Vector3 v, last; };
std::vector<GameMan> gameMen, gameFoes, gameGuards;  // zombies or fighters; people set on the player; the player's guards
Pile gameBodies(6);
Entity gamePin[10];
Vector3 gameSpot[10];
std::deque<Vector3> gameFires;
std::string gameLine, gameLuckLine;  // what the running game and chaos mode have to say
bool gameBusy;                       // something was made in this frame, and one is enough
Vehicle gameCar;                     // the last one the player drove: chaos can't move or break it while it is parked
void gameEnemiesFlip(bool on);
void gameChaosSet(float v);
void gameGuardsSet(float v);
Switch gameEnemies("enemies", gameEnemiesFlip);
Value gameTeamA("teama", 0), gameTeamB("teamb", 1), gameTeamSize("teamsize", 6), gameChaos("chaosmode", 0, gameChaosSet), gameGuardCount("guards", 0, gameGuardsSet);

enum { GAMEUNDEAD = 8, GAMEGUARD = 10 };
struct GameTeam { const char* name; std::vector<uint64_t> keys; uint32_t arms; bool hops; };  // no keys: anybody from the streets
const GameTeam GAMETEAMS[] = {{"Women and men", {}, 0, false},
    {"Alligators", {0x2BAC3FDB15AB81A9, 0xCC163C23E5B4C53A, 0xD824844D21A18524, 0x3B07B997653A57C7, 0x16CE78044EED2B21}, 0, false},
    {"Bears", {0x77DC3510037DCE9B, 0x0A96439A006436D6, 0x2FFE1F58C74E6F91}, 0, false},
    {"Cougars", {0x26417F50D0746FE7, 0xC6E7E49266B1EE9F, 0xE33C86AE4646CB4E}, 0, false},
    {"Dogs", {0x3B7318464FD78059, 0x0D218D6D1BC9A48E, 0x1CFE14F55D98CE23, 0x9358E3A84ADD3C63, 0x1FC105F712AC5FFE}, 0, false},
    {"Police", {0x98DE1B2A94C0E721, 0x3FE601453841B7C1, 0x2E713F3A837DDE71, 0xED75019EC9F6E151, 0x0BAF7D0D002F6FFE}, 0x5875B5DC, false},
    {"Bikers", {0x1FBF3726A9B86031, 0xF409F72CEE49EDE6, 0x760B47539CCB62EF}, 0xF6A49C8C, false},
    {"Pigs", {0x1BBCE74E70DFE583}, 0, true}, {"Zombies", {}, 0, false}, {"Cows", {0x3FEAC7E484A76A55, 0xBDD54D10ADBAC9D8}, 0, true},
    {"Guards", {0x4C526F3BBA2D8444, 0x338C29CB996D7D58, 0x1DB6838691F188B1, 0x0CF7D6E42B585A9F}, 0x9B877501, false}};
const std::vector<uint64_t> GAMECAST = {0x85021880E875827C, 0x2BCA866CE8670F3E, 0xCD310BA7B5C219B3, 0x1DAA0FB76A94FC2C, 0x0CEB8A08CC4A588D, 0x09F52475B7518AE5};  // until the Mac has sent its own
struct GamePins { uint64_t key; const char* name; float wide; };
const GamePins GAMEPINS[] = {{"excon_santa_01a"_prop, "Santas", 1.28f}, {"excon_snowman_01a"_prop, "snowmen", 1.04f}, {"mannequin_01a"_prop, "dummies", .62f}};

// ---- Where things go ----
float gameYaw() { return gaze().z; }
float gameFace(Vector3 a, Vector3 b) { return std::atan2(a.x - b.x, b.y - a.y); }  // the heading from A to B
// So many metres along the ground, up and down hills, but not through walls. *GOT: how far that went.
Vector3 gameWalk(Vector3 from, float h, float want, float* got) {
    Vector3 p = onGround(from);
    const float x = -std::sin(h), y = std::cos(h);
    float l = 0;
    while (want - l > .1f) {
        const float s = std::min(8.f, want - l);
        const Vector3 n = onGround(vec(p.x + x * s, p.y + y * s, p.z)), a = vec(p.x, p.y, p.z + 1);
        const Ray r = ray(a, vec(n.x, n.y, n.z + 1), mover());
        if (r.hit && !r.e.valid()) {
            const float d = std::max(0.f, dist(r.p, a) - 1.5f);
            p = onGround(vec(p.x + x * d, p.y + y * d, p.z)); l += d;
            break;
        }
        p = n; l += s;
    }
    *got = l;
    return p;
}
bool gameWet(Vector3 p) { float w; return water(vec(p.x, p.y, p.z + 30), &w) && w > p.z + .7f; }  // the ground there is under water
void gamePlace(Ped e, Vector3 p) { ENTITY::SET_ENTITY_COORDS_NO_OFFSET(e, vec(p.x, p.y, p.z + 1), FALSE, FALSE, FALSE, 0.f); }

// ---- People ----
bool gameIn(const std::vector<GameMan>& l, Entity e) { for (auto& m : l) if (m.e == e) return true; return false; }
Entity gameMake(Kind k, uint64_t key, Vector3 p, float h) { if (gameBusy) return Entity{}; gameBusy = true; return make(k, key, p, h); }
bool gameAdd(std::vector<GameMan>& l, int team, int side, Vector3 p, float h) {
    const auto& k = GAMETEAMS[team].keys;
    GameMan m{};
    m.e = gameMake(PEOPLE, oneOf(!k.empty() ? k : g_cast.empty() ? GAMECAST : g_cast), vec(p.x, p.y, p.z + 1), h);
    if (!m.e.valid()) return false;
    m.team = team; m.side = side; m.hops = GAMETEAMS[team].hops;
    l.push_back(m);
    return true;
}
void gameBrave(Ped e, bool on) { PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(e, on); for (int x : {5, 46}) PED::SET_PED_COMBAT_ATTRIBUTES(e, x, on); }
// Back to what they were doing before.
void gameForgive(Ped e) {
    if (!here(e) || e == me()) return;
    gameBrave(e, false);
    TASK::CLEAR_PED_TASKS(e, TRUE, FALSE);
    const Vehicle v = PED::GET_VEHICLE_PED_IS_USING(e, FALSE);
    if (!v.valid()) TASK::TASK_WANDER_STANDARD(e, 10.f, 10);
    else if (VEHICLE::GET_PED_IN_VEHICLE_SEAT(v, -1) == e) TASK::TASK_VEHICLE_DRIVE_WANDER(e, v, 20.f, 786603, FALSE);
}
// Someone who already has something to do here, or for a mission: nobody else gives them orders.
bool gameTaken(Ped e) { return gameIn(gameFoes, e) || gameIn(gameMen, e) || gameIn(gameGuards, e) || ofTheStory(e) || onLoan(e) || std::find(g_pals.begin(), g_pals.end(), e) != g_pals.end(); }
bool gameWhole(Ped e) { return ENTITY::DOES_ENTITY_HAVE_PHYSICS(e) && ENTITY::DOES_ENTITY_HAVE_DRAWABLE(e); }
// Weapon, courage and walk, as soon as somebody new is fully there. No orders before that.
bool gameReady(GameMan& m) {
    if (m.ready) return true;
    if (!here(m.e) || !gameWhole(m.e)) return false;
    if (GAMETEAMS[m.team].arms) {
        if (gameBusy) return false;
        gameBusy = true;
        giveWeapon(m.e, GAMETEAMS[m.team].arms);  // this takes a few frames
        if (!here(m.e)) return false;
    }
    if (PED::IS_PED_HUMAN(m.e)) gameBrave(m.e, true);
    if (m.team == GAMEUNDEAD) { PED::_SET_PED_DRUNKNESS(m.e, TRUE, 1.f); pedBoneRotationSet(m.e, HEAD, 25, 0, 25); }
    if (m.team == GAMEGUARD) PED::SET_PED_RELATIONSHIP_GROUP_HASH(m.e, PED::GET_PED_RELATIONSHIP_GROUP_HASH(me()));
    return m.ready = true;
}
// Out of the world, unless the player has become this one.
void gameDrop(GameMan& m) {
    if (m.team == GAMEUNDEAD) { pedBoneRotationClear(m.e, HEAD); if (m.e == me() && !F[DRUNK].on) PED::_SET_PED_DRUNKNESS(m.e, FALSE, 0.f); }
    remove(m.e);
}
// Did it move within the last second? If not it is in the ice, or time stands still, and it can't hurt anybody.
bool gameStirs(GameMan& m, Vector3 p, ULONGLONG now) { if (dist(p, m.last) > .002f) { m.last = p; m.stirred = now; } return now - m.stirred < 1000; }
void gameFight(GameMan& m, Ped foe) { m.foe = foe; m.order = GetTickCount64(); TASK::TASK_COMBAT_PED(m.e, foe, 0, 16, 0, 0); }
void gameHurt(float part, Entity by) {
    if (T[GOD].on || H.god) return;
    const Ped p = me();
    const int less = std::max(1, static_cast<int>(part * static_cast<float>(ENTITY::GET_ENTITY_MAX_HEALTH(p, FALSE))));
    ENTITY::SET_ENTITY_HEALTH(p, std::max(0, ENTITY::GET_ENTITY_HEALTH(p) - less), by, FALSE, FALSE);
    shake("JOLT_SHAKE", .4f);
}

// ---- Beginning and end ----
Value* gameValue(const std::string& id) { for (auto x : g_values) if (id == x->id) return x; return nullptr; }
// Later than this there is hardly anything to see away from the street lights, so the clock stands still.
void gameDusk() { CLOCK::SET_CLOCK_TIME(19, 5, 0, FALSE); CLOCK::PAUSE_CLOCK(TRUE, FALSE); }
// Dusk and fog, and after that the time and the weather there were. A weather picked in the menu meanwhile stays.
void gameNight(bool on) {
    static int h, m;
    static Hash sky;
    static std::string before;
    static ULONGLONG ended;
    if (on) {
        // Right after the last night the game still says fog: then what was there before that one counts.
        if (GetTickCount64() - ended > 5000) { h = CLOCK::GET_CLOCK_HOURS(); m = CLOCK::GET_CLOCK_MINUTES(); sky = MISC::GET_PREV_WEATHER_TYPE_HASH_NAME(); }
        before = g_weather; g_weather = "am_fog";
        setWeather();
        gameDusk();
        return;
    }
    ended = GetTickCount64();
    if (g_weather == "am_fog") {
        g_weather = before;
        if (!before.empty()) setWeather();
        else { if (sky) MISC::SET_WEATHER_TYPE(sky, TRUE, TRUE, TRUE, 0.f, TRUE, FALSE); if (!F[THUNDER].on) MISC::CLEAR_WEATHER_TYPE_PERSIST(); }
    }
    CLOCK::PAUSE_CLOCK(T[FREEZETIME].on, FALSE);
    CLOCK::SET_CLOCK_TIME(h, m, 0, FALSE);
}
void gameEnd() {
    const GameNow g = gameNow;
    gameNow = GameNow{};
    gameLine.clear();
    if (!g.kind) return;
    for (auto& m : gameMen) gameDrop(m);
    gameMen.clear(); gameBodies.clear();
    for (auto& e : gamePin) { if (e.valid()) remove(e); e = Entity{}; }
    for (auto& f : gameFires) FIRE::STOP_FIRE_IN_RANGE(f, 1.5f);
    gameFires.clear();
    if (g.kind == GameNow::ZOMBIES) gameNight(false);
    if (g.kind == GameNow::LAVA && here(me())) FIRE::STOP_ENTITY_FIRE(me(), TRUE, FALSE);
    const Value* v = gameValue("gun");
    if (g.gun && v && v->v == 1) sandboxSet("gun", "0");
}
void gameBegin(int kind) { gameEnd(); gameNow.kind = kind; gameNow.at = GetTickCount64(); }
std::string gameSum() {
    static float best[6];
    const GameNow& g = gameNow;
    const float s = g.kind == GameNow::BOWL ? static_cast<float>(g.score) : g.kind == GameNow::ZOMBIES ? static_cast<float>(g.round * 1000 + g.score) : std::floor(g.t);
    std::string w;
    if (g.kind == GameNow::BOWL) w = g.round ? std::to_string(g.score) + " of " + std::to_string(g.round * 10) + " down" : "Bowling is over";
    else if (g.kind == GameNow::ZOMBIES && !g.round) return "The zombies are gone";
    else if (g.kind == GameNow::ZOMBIES) w = "Wave " + std::to_string(g.round) + ", " + std::to_string(g.score) + " zombies down";
    else if (g.kind == GameNow::FIGHT) return "The fight is off";
    else if (s < 1) return g.kind == GameNow::BOMB ? "The bomb is off" : "The lava is gone";
    else w = "You lasted " + std::to_string(static_cast<int>(s)) + (s < 2 ? " second" : " seconds");
    if (best[g.kind] > 0 && s > best[g.kind]) w += ", your best yet";
    best[g.kind] = std::max(best[g.kind], s);
    return w;
}
void gameOver(const std::string& first = "") { const std::string w = first + gameSum(); gameEnd(); note(w); }

// ---- Bowling ----
// Ten pins ahead, as far off as there is room. No room that way: where they were, turned to the player.
bool gameSetUp() {
    GameNow& g = gameNow;
    const Vehicle v = car();
    const Vector3 o = at(mover());
    const float want = v.valid() ? std::min(110.f, 40 + 3 * ENTITY::GET_ENTITY_SPEED(v)) : 22.f, h = v.valid() ? ENTITY::GET_ENTITY_HEADING(v) : gameYaw(), w = GAMEPINS[g.pin].wide + .35f;
    float got;
    gameWalk(o, h, want + 8, &got);
    if (got > (v.valid() ? 28 + 2 * ENTITY::GET_ENTITY_SPEED(v) : 18)) { g.h = h; g.p = gameWalk(o, h, got - 8, &got); }
    else if (g.round && dist(o, g.p) < 170 && dist(o, g.p) > 12) g.h = gameFace(o, g.p);
    else return false;
    if (gameWet(g.p)) return false;
    const float x = -std::sin(g.h), y = std::cos(g.h);
    for (int row = 0, i = 0; row < 4; row++) for (int j = 0; j <= row; j++, i++) {
        const float a = static_cast<float>(row) * w * .87f, s = (static_cast<float>(j) - static_cast<float>(row) * .5f) * w;
        gameSpot[i] = onGround(vec(g.p.x + x * a + y * s, g.p.y + y * a - x * s, g.p.z));
        gameSpot[i].z += .05f;
    }
    for (auto& e : near_(1, 16, g.p)) for (auto& q : gameSpot) if (e != v && dist(at(e), q) < 3.2f) return false;  // a car stands there
    g.phase = 0; g.closest = 1e9f; g.fired = 0;
    return true;
}
bool gameFell(int i) {
    if (!ENTITY::DOES_ENTITY_EXIST(gamePin[i])) return true;
    const Vector3 r = ENTITY::GET_ENTITY_ROTATION(gamePin[i], 2), p = at(gamePin[i]);
    return std::cos(r.x) * std::cos(r.y) < .8f || dist(p, vec(gameSpot[i].x, gameSpot[i].y, p.z)) > .6f;
}
void gameRoll(int down) {
    gameNow.score += down;
    if (++gameNow.round == 5) return gameOver(down == 10 ? "Strike. " : "");
    const Value* v = gameValue("gun");
    if (gameNow.gun && v && v->v == 1) { sandboxSet("gun", "0"); sandboxSet("gun", "1"); }  // the cars that were thrown go away
    note(down == 10 ? "Strike. All ten down" : down ? std::to_string(down) + " down" : "Missed them all");
    gameNow.phase = 3; gameNow.next = 0;
}
// 0 the pins come, one a frame, or stand up again. 1 they wait. 2 they fall. 3 looking for room.
void gameBowlTick(ULONGLONG now, bool f100) {
    GameNow& g = gameNow;
    if (Trig.held) g.fired = now;
    if (g.phase == 0) {
        for (int i = 0; i < 10; i++) if (!ENTITY::DOES_ENTITY_EXIST(gamePin[i])) {
            gamePin[i] = gameMake(TOYS, GAMEPINS[g.pin].key, gameSpot[i], g.h + 3.14159f);
            if (gamePin[i].valid()) g.fails = 0; else if (++g.fails > 5) { gameEnd(); note("The game refused the pins"); }
            return;
        }
        for (int i = 0; i < 10; i++) {
            if (ENTITY::IS_ENTITY_ATTACHED(gamePin[i])) ENTITY::DETACH_ENTITY(gamePin[i], TRUE, TRUE);  // stuck to the car, see Tricks.h
            ENTITY::SET_ENTITY_COORDS_NO_OFFSET(gamePin[i], gameSpot[i], FALSE, FALSE, FALSE, 0.f);
            ENTITY::SET_ENTITY_ROTATION(gamePin[i], vec(0, 0, g.h + 3.14159f), 2, TRUE);
            ENTITY::SET_ENTITY_VELOCITY(gamePin[i], vec(0, 0, 0));
            ENTITY::SET_ENTITY_ANGULAR_VELOCITY(gamePin[i], vec(0, 0, 0));
        }
        g.phase = 1; g.at = now;
    }
    if (!f100) return;
    int down = 0;
    if (g.phase == 3) { if (now >= g.next) { g.next = now + 400; gameSetUp(); } }
    else if (now - g.at > 600) {  // until then they settle
        const float d = dist(at(mover()), g.p);
        const bool c = car().valid();
        g.closest = std::min(g.closest, d);
        for (int i = 0; i < 10; i++) down += gameFell(i);
        if (g.phase == 2) { if (now - g.at > (down == 10 ? 1300u : 3200u)) return gameRoll(down); }
        else if (down && (d < (c ? 25.f : 8.f) || now - g.fired < 6000)) { g.phase = 2; g.at = now - 601; }
        else if (down) { if (now >= g.next) { g.next = now + 1000; g.phase = 0; } }  // somebody else's doing: it doesn't count
        else if (c && g.closest < 15 && d > 45) return gameRoll(0);
        else if (d > 180) { g.phase = 3; g.next = 0; }
    }
    gameLine = "Round " + std::to_string(g.round + 1) + " of 5, " + (g.phase == 3 ? ENTITY::GET_ENTITY_SPEED(mover()) > 44 ? "slow down a little" : "find an open road" : std::to_string(g.score + (g.phase == 2 ? down : 0)) + " down");
}
void gameBowling() {
    static int turn;
    gameBegin(GameNow::BOWL);
    gameNow.phase = 3; gameNow.pin = turn++ % 3;
    const Value* v = gameValue("gun");
    const std::string who = std::string("the ten ") + GAMEPINS[gameNow.pin].name;
    if (car().valid()) return note("Drive through " + who);
    if (v && v->v == 0) { sandboxSet("gun", "1"); gameNow.gun = true; }  // nothing to bowl with: the toy gun fires cars
    note(!v ? "Get a car and drive through " + who : v->v == 1 ? "Aim and fire cars at " + who : "Knock over " + who);
}

// ---- Zombies ----
// A place around the player, each from another side, and closer the longer none is found.
bool gameLurk(Vector3* to) {
    static float turn;
    const Vector3 o = at(me());
    const float less = static_cast<float>(gameNow.tries);
    float got;
    turn = std::fmod(turn + 2.4f, 6.283f);
    const Vector3 p = gameWalk(o, turn, std::max(4.f, rnd(16, 25) - less), &got);
    if (got < std::max(3.5f, 12 - less) || std::abs(p.z + 1 - o.z) > 8 || gameWet(p)) { gameNow.tries++; return false; }
    gameNow.tries = 0;
    *to = p;
    return true;
}
void gameZombieTick(ULONGLONG now, bool f100) {
    if (!f100) return;
    GameNow& g = gameNow;
    const Ped p = me();
    const Vector3 o = at(p);
    Vector3 to = o;
    for (size_t i = gameMen.size(); i--;) {
        GameMan& m = gameMen[i];
        if (m.e == p) gameDrop(m);
        else if (here(m.e)) continue;
        else if (ENTITY::DOES_ENTITY_EXIST(m.e)) { g.score++; pedBoneRotationClear(m.e, HEAD); gameBodies.add(m.e); }
        else g.queue++;  // the game took it away: another one comes
        gameMen.erase(gameMen.begin() + static_cast<long>(i));
    }
    if (!T[NOPOLICE].on && g_wanted < 0 && PLAYER::GET_PLAYER_WANTED_LEVEL(p) > 0) PLAYER::CLEAR_PLAYER_WANTED_LEVEL(p);  // shooting zombies is no crime
    if (g.phase == 0 && now >= g.at) {
        g.round++; g.phase = 1; g.queue += std::min(40, 2 + 4 * g.round);
        gameDusk();
    }
    bool moved = false;
    for (auto& m : gameMen) {
        const Vector3 q = at(m.e);
        const float d = dist(q, o);
        if (d > 70) { if (!moved && gameLurk(&to)) { gamePlace(m.e, to); m.does = 0; } moved = true; continue; }
        if (!gameReady(m)) continue;
        const bool awake = gameStirs(m, q, now);
        // Close enough for a bite, unless it lies on the ground.
        if (awake && d < 1.7f && now >= m.bite && !car().valid() && PED::GET_PED_BONE_COORDS(m.e, HEAD, vec(0, 0, 0)).z > q.z + .3f) { m.bite = now + 1400; gameHurt(.05f, m.e); }
        const int want = d < 3.5f || m.hops ? 2 : d > 6 || !m.does ? 1 : m.does;  // 1 shambles nearer, 2 fights
        if (want == m.does) {
            if (now - m.order < 4000 || (d < 1.7f && PED::IS_PED_IN_COMBAT(m.e, Entity{}))) continue;
            const bool closer = d < m.was - 1 || ENTITY::_IS_ENTITY_FROZEN(m.e);
            m.order = now; m.was = d;
            if (d > 3.5f) {  // stuck: runs from now on. Close by but no nearer, it was knocked over: once more
                if (closer) continue;
                if (m.hops && d > 12) { if (!moved && gameLurk(&to)) { gamePlace(m.e, to); m.does = 0; } moved = true; continue; }  // it never gets here from there, and the wave would never end
                m.hops = true;
            }
        }
        m.does = want; m.was = d; m.order = now;
        if (want == 2 || m.hops) gameFight(m, p); else TASK::TASK_GO_TO_ENTITY(m.e, p, -1, .9f, m.pace);
    }
    if (g.phase && g.queue > 0 && gameMen.size() < 12 && now >= g.next && !gameBusy && gameLurk(&to)) {
        g.next = now + 120;
        if (gameAdd(gameMen, GAMEUNDEAD, 0, to, gameFace(to, o))) { g.queue--; g.fails = 0; gameMen.back().pace = rnd(1.f, std::min(2.8f, 1.4f + .25f * static_cast<float>(g.round))); }
        else if (++g.fails > 8) { gameEnd(); return note("The game has no room for more zombies"); }
    }
    if (g.phase && !g.queue && gameMen.empty()) { g.phase = 0; g.at = now + 3500; note("Wave " + std::to_string(g.round) + " survived"); }
    gameLine = g.phase ? "Wave " + std::to_string(g.round) + ", " + std::to_string(g.queue + static_cast<int>(gameMen.size())) + " left" : "Wave " + std::to_string(g.round + 1) + " is coming";
}
void gameZombies() {
    gameBegin(GameNow::ZOMBIES);
    gameNight(true);
    gameNow.at += 1200;
    note(T[GOD].on ? "You can't be hurt, so they can't win" : "They come from all sides");
}

// ---- The bomb in the car ----
void gameBombTick(ULONGLONG now, float s, bool f100) {
    GameNow& g = gameNow;
    if (!here(g.e)) return gameOver();
    if (G.phase) return;  // on the way to another place
    if (car() != g.e) {  // jumped out: it goes up behind them, but not if they became somebody else and their own body sits in it
        if (g.phase && !(g_self.valid() && dist(at(g_self), at(g.e)) < 15)) { g_later.push_back({g.e, now + 1500, 1}); gameCar = Vehicle{}; }
        return gameOver();
    }
    const float k = ENTITY::GET_ENTITY_SPEED(g.e) * 3.6f;
    const bool slow = k < 50;
    if (!g.phase && !slow) g.phase = 1, g.grace = 5;
    if (g.phase) {
        g.t += s;
        g.grace = slow ? g.grace - s : std::min(5.f, g.grace + s * .5f);
        if (g.grace <= 0) { VEHICLE::EXPLODE_VEHICLE(g.e, TRUE, FALSE, Entity{}); return gameOver("Boom. "); }
        if (slow && now >= g.next) { g.next = now + 500; shake("JOLT_SHAKE", .3f); }
    }
    if (!f100) return;
    char b[64];
    if (!g.phase) snprintf(b, sizeof(b), "%.0f km/h, the bomb wakes at 50", k);
    else if (slow) snprintf(b, sizeof(b), "%.0f km/h is too slow, %.1f seconds", k, g.grace);
    else snprintf(b, sizeof(b), "%.0f km/h, %d seconds", k, static_cast<int>(g.t));
    gameLine = b;
}
void gameBomb() {
    Vehicle v;
    if (!needCar(v)) return;
    gameBegin(GameNow::BOMB);
    gameNow.e = v;
    note(T[CARGOD].on ? "Your car can't break, so this one is easy" : "Stay above 50 km/h or it blows up");
}

// ---- The floor is lava ----
void gameFlame(Vector3 p) {
    if (!near_(1, 6, p).empty()) return;  // vehicles would blow up
    gameFires.push_back(onGround(p));
    FIRE::ADD_EXPLOSION(gameFires.back(), 3, 1.f, FALSE, FALSE, 0.f);  // a burning bottle: START_SCRIPT_FIRE burns, but nobody sees it
    if (gameFires.size() > 14) gameFires.pop_front();                  // they go out by themselves
}
void gameLavaTick(ULONGLONG now, float s, bool f100) {
    const float hot = 20;  // so many seconds on the same thing, then that burns too
    GameNow& g = gameNow;
    if (g.grace > 0) g.grace -= s; else g.t += s;
    g.heat += s;
    if (!f100) return;
    const Ped p = me();
    const Vector3 o = at(p);
    Entity on = car();
    bool floor = false;
    if (!on.valid()) {
        const Ray r = ray(o, vec(o.x, o.y, o.z - 1.3f), p);
        if (r.e.valid()) on = r.e; else floor = r.hit || ENTITY::IS_ENTITY_IN_WATER(p);
    }
    if (on.valid() && on != g.e) { g.e = on; g.heat = 0; }  // in the air the old one still counts
    if (floor) g.heat = std::max(0.f, g.heat - .4f);        // left alone it cools off
    const bool burns = floor || (on.valid() && g.heat > hot);
    if (burns && g.grace <= 0 && now >= g.burn) {
        g.burn = now + 500;
        gameHurt(.07f, Entity{});
        if (floor) gameFlame(ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(p, vec(0, -2.2f, 0)));
    }
    if (now >= g.flame) {  // flames around, and the others feel it too
        g.flame = now + 450;
        const float a = rnd(0, 6.283f), l = rnd(5, 20);
        gameFlame(vec(o.x + std::cos(a) * l, o.y + std::sin(a) * l, o.z));
        if (now >= g.next && g.grace <= 0) {
            g.next = now + 1700;
            const auto w = around(25, true, false, 12);
            const Entity e = w.empty() ? Entity{} : w[static_cast<size_t>(rand()) % w.size()];
            // Not when chaos or a shove may have knocked them over just now: twice within 1.5 s, and the game locks up.
            if (e.valid() && !ofTheStory(e) && gameChaos.v <= 0 && std::none_of(g_shoves.begin(), g_shoves.end(), [&](auto& x) { return x.e == e; })) knock(e, 2500);
        }
    }
    const std::string secs = std::to_string(static_cast<int>(g.t)) + " seconds";
    if (g.grace > 0) gameLine = (floor ? "Get off the ground, " : "The floor is lava in ") + std::to_string(static_cast<int>(g.grace) + 1);
    else if (burns) gameLine = secs + ", you are burning";
    else if (on.valid() && g.heat > hot - 6) gameLine = secs + ", too hot here in " + std::to_string(static_cast<int>(hot - g.heat) + 1);
    else gameLine = secs;
}
void gameLava() {
    gameBegin(GameNow::LAVA);
    gameNow.grace = 5;
    note(T[GOD].on ? "You can't be hurt, so this one is easy" : "Get on a car, a box, anything but the floor");
}

// ---- Two teams ----
void gameFightTick(ULONGLONG now, bool f100) {
    GameNow& g = gameNow;
    for (auto& m : gameMen) if (now < m.hop && here(m.e)) ENTITY::SET_ENTITY_VELOCITY(m.e, m.v);
    if (dist(at(mover()), g.p) > 160) return gameOver();
    if (g.phase == 0) {
        bool all = g.tries >= g.queue * 2;
        for (auto& m : gameMen) if (here(m.e) && !gameReady(m)) all = false;  // as they come, or they would run from the bears
        if (all || now - g.at > 5000) { g.phase = 1; g.at = now; }
        else if (g.tries < g.queue * 2 && !gameBusy) {  // left and right in turn, in rows of five. One the game refuses is missing then
            const int side = g.tries % 2, i = g.tries / 2;
            g.tries++; g.at = now;
            const float along = static_cast<float>(i % 5 - 2) * 2.2f, in = gameFace(g.side[side], g.p), k = static_cast<float>(i / 5) * 2.2f;
            float got;
            const Vector3 q = gameWalk(g.side[side], along < 0 ? g.h + 3.14159f : g.h, std::abs(along), &got);
            gameAdd(gameMen, g.team[side], side, onGround(vec(q.x - std::sin(in) * k, q.y + std::cos(in) * k, q.z)), in);
        }
    }
    if (!f100) return;
    int n[2] = {};
    for (auto& m : gameMen) if (here(m.e) && m.e != me()) n[m.side]++;
    gameLine = std::string(GAMETEAMS[g.team[0]].name) + " " + std::to_string(n[0]) + ", " + GAMETEAMS[g.team[1]].name + " " + std::to_string(n[1]);
    if (g.phase == 2 && now - g.at > 8000) return gameEnd();
    if (g.phase != 1) return;
    if (!n[0] || !n[1] || now - g.at > 90000) {
        g.phase = 2; g.at = now;
        return note(n[0] == n[1] ? "Nobody wins" : std::string(GAMETEAMS[g.team[n[0] > n[1] ? 0 : 1]].name) + " win");
    }
    for (auto& m : gameMen) {
        if (!here(m.e) || m.e == me() || !gameReady(m)) continue;
        const Vector3 a = at(m.e);
        if (!here(m.foe) || m.foe == me()) {
            float best = 1e9f;
            for (auto& x : gameMen) if (x.side != m.side && here(x.e) && x.e != me()) { const float l = dist(at(x.e), a); if (l < best) { best = l; m.foe = x.e; } }
            m.does = 0;
            if (best > 1e8f) continue;
        }
        const Vector3 b = at(m.foe);
        const float d = dist(a, b);
        if (!m.hops) {
            const bool late = m.does && now - m.order > 4000, fell = m.was == 0 || (late && d <= 4 && PED::IS_PED_HUMAN(m.e) && !PED::IS_PED_IN_COMBAT(m.e, Entity{}));
            const bool stuck = late && (fell || (d > 4 && d > m.was - 1));
            if (stuck && !fell && !PED::IS_PED_HUMAN(m.e)) m.hops = true;  // an animal that would rather not
            if (!m.does || stuck) { gameFight(m, m.foe); m.does = 1; m.was = d; }
            else if (now - m.order > 4000) { m.order = now; m.was = d; }
            continue;
        }
        const bool awake = gameStirs(m, a, now);
        if (now >= m.order) {
            const float k = std::clamp(d * 1.4f, 4.f, 10.f) / std::max(.5f, d);
            ENTITY::SET_ENTITY_HEADING(m.e, gameFace(a, b));
            m.v = vec((b.x - a.x) * k, (b.y - a.y) * k, 3.2f);
            m.hop = now + 140; m.order = now + static_cast<ULONGLONG>(rnd(1000, 1500));
        }
        if (awake && d < 2.6f && now >= m.bite) {
            m.bite = now + 1300;
            ENTITY::SET_ENTITY_HEALTH(m.foe, std::max(0, ENTITY::GET_ENTITY_HEALTH(m.foe) - ENTITY::GET_ENTITY_MAX_HEALTH(m.foe, FALSE) / 3), m.e, FALSE, FALSE);
            for (auto& x : gameMen) if (x.e == m.foe && now - x.down > 1700) {
                const float k = 9 / std::max(.5f, d);
                x.down = now;
                if (!x.hops) { x.was = 0; x.order = now - 1500; }  // back into the fight soon
                shove(x.e, vec((b.x - a.x) * k, (b.y - a.y) * k, 5), 2000);
            }
        }
    }
}
void gameFightStart() {
    const float h = gameYaw();
    float got, l, r;
    const Vector3 mid = gameWalk(at(mover()), h, 20, &got), a = gameWalk(mid, h + 1.5708f, 12.5f, &l), b = gameWalk(mid, h - 1.5708f, 12.5f, &r);
    if (l + r < 10 || gameWet(a) || gameWet(b)) return note("Not enough room here, look somewhere open");
    gameBegin(GameNow::FIGHT);
    GameNow& g = gameNow;
    g.h = h; g.p = mid; g.side[0] = a; g.side[1] = b;
    g.team[0] = std::clamp(static_cast<int>(gameTeamA.v), 0, 9); g.team[1] = std::clamp(static_cast<int>(gameTeamB.v), 0, 9);
    g.queue = std::clamp(static_cast<int>(gameTeamSize.v), 1, 10);
    note(std::string(GAMETEAMS[g.team[0]].name) + " against " + GAMETEAMS[g.team[1]].name);
}

// ---- Chaos mode ----
// Nothing in here saves, spends or blows anything up. EVERY: a single action, again after so many ms. WHERE: 1 only on
// foot, 2 only in a vehicle. ALSO: a second switch that belongs to it.
struct GameLuck { const char *name, *id, *on = "1", *off = "0"; int every = 0, where = 0; const char* also = nullptr; };
const GameLuck GAMELUCK[] = {{"You are a tornado", "tornado"}, {"Moon gravity", "lowgrav"}, {"Drunk", "drunk"}, {"Earthquake", "quake"}, {"Disco traffic", "disco", "1", "0", 0, 2}, {"Everybody follows you", "followers", "1", "0", 0, 1},
    {"Cars keep away", "repulsor"}, {"Raining animals", "rainpets"}, {"Raining cars", "raincars", "1", "0", 0, 1}, {"Bouncing car", "bounce", "1", "0", 0, 2}, {"Days fly by", "fastdays"}, {"Slow motion", "slowmo", "0.4", "1"},
    {"Big heads", "shape", "1", "0", 0, 0, "allshapes"}, {"No heads", "shape", "6", "0", 0, 0, "allshapes"}, {"Cartoon people", "shape", "5", "0", 0, 0, "allshapes"}, {"Black and white", "look"}, {"Comic colours", "look", "3"},
    {"Night vision", "look", "7"}, {"You are a giant", "mysize", "4", "1", 0, 1}, {"You are tiny", "mysize", "0.3", "1", 0, 1}, {"Everybody another size", "allsizes"}, {"Everything sticks to you", "sticky"}, {"Cars weigh nothing", "floaty"},
    {"Time stands still", "stoptime"}, {"Your horn throws cars", "hornpush", "1", "0", 0, 2}, {"Your gun fires animals", "gun", "2", "0", 0, 1}, {"Your gun fires bowling balls", "gun", "5", "0", 0, 1}, {"Your shots make balloons", "gun", "9", "0", 0, 1},
    {"Your shots make dancers", "gun", "17", "0", 0, 1}, {"Everybody flies", "launchpeople", "", "", 6000}, {"Falling like dominoes", "domino", "", "", 10000}, {"Riot", "riot", "", "", 12000}, {"Flying traffic", "launchtraffic", "", "", 6000},
    {"Everybody runs from you", "flee", "", "", 8000}, {"Hero landings", "hero", "", "", 8000, 1}, {"You keep falling over", "fall", "", "", 5000, 1}, {"Doors open and shut", "doors", "", "", 900, 2}};
const GameLuck* gameLuck;
float gameLuckLeft;
int gameHour, gameMinute;  // from before the days flew by
ULONGLONG gameLuckNext;
bool gameCarKept;
void gameKeepCar(bool on) {
    if (!on && !gameCarKept) return;
    gameCarKept = on;  // said again and again while it is kept: other mods thaw what is around
    if (!ENTITY::DOES_ENTITY_EXIST(gameCar)) return;
    ENTITY::FREEZE_ENTITY_POSITION(gameCar, on);
    if (!on) VEHICLE::SET_VEHICLE_FORWARD_SPEED(gameCar, .1f, FALSE);  // or it hangs still
    if (on || !T[CARGOD].on) ENTITY::SET_ENTITY_INVINCIBLE(gameCar, on);
}
// What a switch or value of the menu stands at now, -1 for one that isn't there.
float gameState(const std::string& id) {
    for (auto& f : F) if (id == f.id) return f.on ? 1.f : 0.f;
    if (id == "slowmo") return g_slowmo;
    if (id == "look") return static_cast<float>(g_look);
    if (id == "shape") return static_cast<float>(g_shape);
    for (auto s : g_switches) if (id == s->id) return s->on ? 1.f : 0.f;
    const Value* v = gameValue(id);
    return v ? v->v : -1;
}
bool gameIs(const char* id, const char* v) { return gameState(id) == static_cast<float>(atof(v)); }
// Chaos keeps its hands off what the player has set. Shapes and sizes share the same bones: only one of them at a time.
bool gameCan(const GameLuck& l, int where) {
    if ((l.where && l.where != where) || (!l.every && !gameIs(l.id, l.off)) || (l.also && !gameIs(l.also, "0"))) return false;
    const std::string id = l.id;
    if (id == "fastdays") return gameNow.kind != GameNow::ZOMBIES;
    if (id == "riot" || id == "followers") return !gameEnemies.on && gameGuards.empty() && gameMen.empty();  // these would forget whom they are after or with
    const float mine = gameState("mysize");
    return (id != "shape" && id != "mysize" && id != "allsizes") || (!g_shape && (mine < 0 || mine == 1) && gameState("allsizes") <= 0);
}
void gameTell(const char* id, const char* v) { if (!funSet(id, v)) sandboxSet(id, v); }
std::vector<Ped> gameRioters;
void gameLuckOff() {
    const GameLuck* l = gameLuck;
    gameLuck = nullptr;
    gameLuckLine.clear();
    if (!l) return;
    gameLuckLeft = 2;  // whoever lies on the ground gets up first: knocked over twice within 1.5 s, they lock up the game
    const std::string id = l->id;
    for (auto& e : gameRioters) if (someone(e) && !gameTaken(e)) gameForgive(e);  // also those the player has long driven away from
    gameRioters.clear();
    if (id == "domino") g_later.erase(std::remove_if(g_later.begin(), g_later.end(), [](auto& x) { return !x.what; }), g_later.end());
    if (id == "doors" && ENTITY::DOES_ENTITY_EXIST(gameCar)) VEHICLE::SET_VEHICLE_DOORS_SHUT(gameCar, FALSE);
    if (l->every) return;
    if (gameIs(l->id, l->on)) gameTell(l->id, l->off);  // unless the player has picked something else there meanwhile
    if (l->also && gameIs(l->also, "1")) gameTell(l->also, "0");
    if (id == "fastdays" && gameNow.kind != GameNow::ZOMBIES) CLOCK::SET_CLOCK_TIME(gameHour, gameMinute, 0, FALSE);
}
void gameLuckTick(ULONGLONG now, float s) {
    static const GameLuck* last[4];
    static int turn;
    const int where = car().valid() ? 2 : 1;
    if (gameLuck && gameLuck->where == 2 && where == 1) return gameLuckOff();  // they got out, and disco would paint their car as well
    if ((gameLuckLeft -= s) <= 0) {
        if (gameLuck) return gameLuckOff();
        std::vector<const GameLuck*> can;
        for (auto& l : GAMELUCK) if (gameCan(l, where) && std::find(last, last + 4, &l) == last + 4) can.push_back(&l);
        if (can.empty()) { gameLuckLeft = 5; return; }
        last[turn++ % 4] = gameLuck = can[static_cast<size_t>(rand()) % can.size()];
        gameLuckLeft = gameChaos.v; gameLuckNext = 0;
        gameHour = CLOCK::GET_CLOCK_HOURS(); gameMinute = CLOCK::GET_CLOCK_MINUTES();
        if (!gameLuck->every) { gameTell(gameLuck->id, gameLuck->on); if (gameLuck->also) gameTell(gameLuck->also, "1"); }
    }
    if (!gameLuck) return;
    if (gameLuck->every && now >= gameLuckNext && (!gameLuck->where || gameLuck->where == where)) {
        gameLuckNext = now + static_cast<ULONGLONG>(gameLuck->every);
        if (std::string(gameLuck->id) == "riot") for (auto& e : around(50, true, false, 40)) if (PED::IS_PED_HUMAN(e) && std::find(gameRioters.begin(), gameRioters.end(), e) == gameRioters.end()) gameRioters.push_back(e);  // the same ones as funAct
        funAct(gameLuck->id);
    }
    gameLuckLine = std::string(gameLuck->name) + ", " + std::to_string(static_cast<int>(gameLuckLeft) + 1) + " s";
}
void gameChaosSet(float v) { if (v > 0) gameLuckLeft = std::min(gameLuckLeft, v); else { gameLuckOff(); gameKeepCar(false); } }

// ---- Enemies ----
void gameEnemiesFlip(bool on) {
    if (on) { if (T[IGNORED].on) note("Turn off Nobody notices you for this"); return; }
    for (auto& m : gameFoes) gameForgive(m.e);
    gameFoes.clear();
}
void gameFoeTick(ULONGLONG now) {
    static Ped whom;
    const Ped p = me();
    const Vector3 o = at(p);
    const bool other = whom != p;  // the player became somebody else
    whom = p;
    for (size_t i = gameFoes.size(); i--;) {
        const Ped e = gameFoes[i].e;
        if (e != p && here(e) && dist(at(e), o) < 75) continue;
        gameForgive(e);
        gameFoes.erase(gameFoes.begin() + static_cast<long>(i));
    }
    for (auto& m : gameFoes) if (other || (now - m.order > 7000 && (dist(at(m.e), o) > 8 || !PED::IS_PED_IN_COMBAT(m.e, Entity{})))) gameFight(m, p);  // or it was knocked over
    int fresh = 0;
    for (auto& e : near_(0, 45, o)) {
        if (gameFoes.size() >= 16 || fresh >= 3) break;
        if (!someone(e) || !PED::IS_PED_HUMAN(e) || !gameWhole(e) || gameTaken(e)) continue;
        GameMan m{};
        m.e = e;
        gameBrave(e, true);
        gameFight(m, p);
        gameFoes.push_back(m);
        fresh++;
    }
}

// ---- Guards ----
void gameGuardsSet(float v) {
    if (v > 0 && gameGuards.empty()) note("Your guards are right behind you");
    while (static_cast<float>(gameGuards.size()) > v) { gameDrop(gameGuards.back()); gameGuards.pop_back(); }
    if (v <= 0 && !gameNow.kind) gameBodies.clear();
}
// does: 0 nothing yet, 1 follows, 2 fights, 3 rides along
void gameGuardTick(ULONGLONG now) {
    static Ped whom, mark;
    static ULONGLONG next, marked, onFootAt;
    static int fails;
    const Ped p = me();
    const Vector3 o = at(p);
    const Vehicle v = car();
    const float speed = ENTITY::GET_ENTITY_SPEED(mover());
    const bool other = whom != p;
    whom = p;
    if (!v.valid()) onFootAt = now;
    for (size_t i = gameGuards.size(); i--;) {
        GameMan& m = gameGuards[i];
        if (m.e != p && here(m.e)) { if (other) m.does = 0; continue; }
        if (m.e != p && ENTITY::DOES_ENTITY_EXIST(m.e)) gameBodies.add(m.e);
        next = now + 1500;
        gameGuards.erase(gameGuards.begin() + static_cast<long>(i));
    }
    // Whom they fight: whoever the player shoots at, and whoever is after the player.
    const Value* gun = gameValue("gun");
    if (Trig.held && (!gun || gun->v == 0)) { const Ped a = aimed(0, 60); if (a.valid() && !gameIn(gameGuards, a)) { mark = a; marked = now; } }
    std::vector<Ped> bad;
    if (now - marked < 15000 && here(mark) && mark != p) bad.push_back(mark);
    for (auto& e : near_(0, 45, o)) {
        if (bad.size() >= 8) break;
        if (!someone(e) || e == mark || gameIn(gameGuards, e)) continue;
        if (gameIn(gameFoes, e) || (gameNow.kind == GameNow::ZOMBIES && gameIn(gameMen, e)) || (PED::IS_PED_HUMAN(e) && PED::IS_PED_IN_COMBAT(e, p))) bad.push_back(e);
    }
    bool moved = false;  // one a time is put somewhere
    float got;
    size_t i = 0;
    for (auto& m : gameGuards) {
        i++;
        if (!gameReady(m)) continue;
        const Vehicle in = PED::GET_VEHICLE_PED_IS_USING(m.e, FALSE);
        const float d = dist(at(m.e), o);
        if (v.valid() && in != v && !moved && now - onFootAt > 1000) {
            for (int s = 0, seats = std::min(7, VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(v)); s < seats && !moved; s++) if (VEHICLE::IS_VEHICLE_SEAT_FREE(v, s)) { PED::SET_PED_INTO_VEHICLE(m.e, v, s); moved = true; }
            if (moved) { PED::SET_PED_COMBAT_ATTRIBUTES(m.e, 3, FALSE); m.does = 3; continue; }  // stays in and shoots from there
        }
        if (in.valid() && in != v) { if (m.does == 3 || now - m.order > 2500) { m.does = 0; m.order = now; PED::SET_PED_COMBAT_ATTRIBUTES(m.e, 3, TRUE); TASK::TASK_LEAVE_ANY_VEHICLE(m.e, 0, 0); } continue; }
        if (d > 55) {
            if (!moved && speed < 6) { const Vector3 q = gameWalk(o, gameYaw() + 3.14159f + rnd(-1.2f, 1.2f), 8, &got); if (got > 2 && !gameWet(q)) { gamePlace(m.e, q); m.does = 0; } }
            moved = true;
            continue;
        }
        if (m.does == 2 && here(m.foe) && dist(at(m.foe), o) < 60 && now - m.order < 8000) continue;
        if (!bad.empty()) { m.does = 2; gameFight(m, bad[i % bad.size()]); continue; }
        if (in.valid()) { m.does = 3; continue; }
        if (m.does == 1 && (d < 10 || now - m.order < 5000)) continue;
        if (m.does == 2) TASK::CLEAR_PED_TASKS(m.e, TRUE, FALSE);
        m.does = 1; m.order = now;
        const float n = static_cast<float>(i - 1);
        TASK::TASK_FOLLOW_TO_OFFSET_OF_ENTITY(m.e, p, vec((std::fmod(n, 4.f) - 1.5f) * 1.6f, -2.f - std::floor(n / 4) * 1.6f, 0), 3.f, -1, 2.f, TRUE, FALSE, FALSE, FALSE, FALSE);
    }
    if (static_cast<float>(gameGuards.size()) < gameGuardCount.v && now >= next && speed < 8 && !gameBusy) {
        next = now + 400;
        const Vector3 q = gameWalk(o, gameYaw() + 3.14159f + rnd(-1.4f, 1.4f), 7, &got);
        if (got < 2 || gameWet(q)) return;
        if (gameAdd(gameGuards, GAMEGUARD, 0, q, gameFace(q, o))) fails = 0;
        else if (++fails > 5) { fails = 0; next = now + 20000; }  // the game has no room for more just now
    }
}

// ---- Every frame ----
void gameTick() {
    static ULONGLONG last, t100, t300;
    static Ped was;
    static std::string shown;
    const ULONGLONG now = GetTickCount64(), gap = now - last;
    const float s = std::min(.5f, static_cast<float>(gap) / 1000);
    const Ped p = me();
    const bool f100 = now - t100 >= 100, f300 = now - t300 >= 300, alive = here(p);
    last = now;
    if (f100) t100 = now;
    if (f300) t300 = now;
    gameBusy = false;
    if (gameNow.kind && gap > 2500) {
        if (p != was) gameEnd();  // another save, or back after dying
        else { gameNow.at += gap; if (gameNow.t > 0) gameNow.grace = 5; }  // back from a break
    }
    was = p;
    if (!alive) {
        // What happened is said at once, but the zombies stay until the player is back on their feet somewhere.
        if (gameNow.kind && !gameNow.lost) { gameNow.lost = true; gameLine.clear(); note(gameSum()); }
        gameLuckOff();
    } else {
        if (gameNow.lost) gameEnd();
        switch (gameNow.kind) {
        case GameNow::BOWL: gameBowlTick(now, f100); break;
        case GameNow::ZOMBIES: gameZombieTick(now, f100); break;
        case GameNow::BOMB: gameBombTick(now, s, f100); break;
        case GameNow::LAVA: gameLavaTick(now, s, f100); break;
        case GameNow::FIGHT: gameFightTick(now, f100); break;
        }
        const Vehicle v = car();
        if (v.valid() && v != gameCar) { gameKeepCar(false); gameCar = v; }
        // At once when the player gets in or out: a tenth of a second later chaos has thrown it away.
        if (gameChaos.v > 0 && (f300 || gameCarKept == v.valid())) gameKeepCar(!v.valid() && ENTITY::DOES_ENTITY_EXIST(gameCar) && (gameCarKept || ENTITY::GET_ENTITY_SPEED(gameCar) < 1));
        if (f300) {
            if (gameEnemies.on) gameFoeTick(now);
            if (gameGuardCount.v > 0) gameGuardTick(now);
        }
        if (gameChaos.v > 0) gameLuckTick(now, s);
    }
    const std::string line = gameLine + (gameLine.empty() || gameLuckLine.empty() ? "" : " · ") + gameLuckLine;
    if (line != shown) hud(shown = line);
}
const Deed gameDeeds[] = {{"bowling", gameBowling}, {"zombies", gameZombies}, {"bombcar", gameBomb}, {"lava", gameLava}, {"fight", gameFightStart},
    {"stopgame", [] { if (gameNow.kind) gameOver(); else note("No game is running"); }}};
const Tick gameTicks(gameTick);
const Calm gameCalm([] { gameEnd(); gameBodies.clear(); });
