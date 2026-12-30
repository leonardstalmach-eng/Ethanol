"""Ethanol's own emotes. Each is a pose for every moment of a loop of so many beats."""
import math
from rig import DEFAULT, mirror, mix
S = lambda b, per=1., ph=0.: math.sin(2 * math.pi * (b / per + ph))
def ease(x): x = min(1, max(0, x)); return x * x * x * (x * (6 * x - 15) + 10)
def bump(b, at, w): x = (b - at) / w; return math.exp(-x * x * 4) if abs(x) < 2 else 0.
def steps(b, n, keys, d):
    """Holds each pose and gets to the next in the last d beats before it. keys: {beat: pose}."""
    k = sorted(keys); b %= n; i = max([j for j, x in enumerate(k) if x <= b], default=len(k) - 1); a = k[i]; z = k[(i + 1) % len(k)] + (n if i == len(k) - 1 else 0); t = b if b >= a else b + n
    return mix(keys[a], keys[k[(i + 1) % len(k)]], ease((t - (z - min(d, z - a))) / min(d, z - a)))
def num(b, n, keys, d):
    k = sorted(keys); b %= n; i = max([j for j, x in enumerate(k) if x <= b], default=len(k) - 1); a = k[i]; z = k[(i + 1) % len(k)] + (n if i == len(k) - 1 else 0); t = b if b >= a else b + n
    w = ease((t - (z - min(d, z - a))) / min(d, z - a)); return keys[a] * (1 - w) + keys[k[(i + 1) % len(k)]] * w

flamingo_start = {}
def flamingo(b):   # one leg, wings, a pecking head; hops onto the other leg
    f = b % 8; hop = bump(f, 7.75, .55); flap = .5 - .5 * math.cos(2 * math.pi * f); up = ease((f - 4) / .5) * (1 - ease((f - 6.6) / .5)); peck = max(0, S(f, 1, .1)) ** 2
    z = -.035 + .02 * S(f, 1, .25) + .16 * hop
    p = dict(hip=(-.085, 0, z), hipr=(6, -5, 0), chest=(8 - 14 * up, 4, 7 * S(f, 4)), head=(4 + 12 * peck, 0, 14 * S(f, 4)), lf=(-.06, .02, .13 * hop, 4, 22 * hop), rf=(.05 + .1 * hop, .1, .40 - .3 * hop, -12, 40), rk=(.75, 1, 0),
             lh=(-.42 - .06 * flap, -.03, -.20 + .30 * flap + .16 * up), rh=(.42 + .06 * flap, -.03, -.20 + .30 * flap + .16 * up), le=(-.2, -1, .55 - flap), re=(.2, -1, .55 - flap), lw=(55, 34 - 62 * flap), rw=(-55, -34 + 62 * flap), shrug=(10 * flap, 10 * flap))
    p = mix(p, mirror(flamingo_start or p), ease((f - 7.35) / .6)) if f > 7.35 else p       # in the air it changes legs
    p['hip'] = (p['hip'][0], p['hip'][1], z)
    return p if b % 16 < 8 else mirror(p)

def palm(b):       # rooted feet, a trunk that bends, arms for leaves
    s = S(b, 4); c = S(b, 4, .25); g = S(b, 2, .1); w = S(b, 1, .2)
    return dict(hip=(.10 * s, .045 * c, -.05 - .015 * S(b, 1)), hipr=(2 * c, -9 * s, 5 * c), chest=(-6 + 5 * c, 24 * s, 6 * c), head=(-10, 12 * s, -8 * s), lf=(-.19, .02, 0, 14, 0), rf=(.19, .02, 0, -14, 0),
                lh=(-.20 + .10 * s, .05 + .05 * g, .46 - .05 * abs(s) + .02 * w), rh=(.20 + .10 * s, .05 - .05 * g, .46 - .05 * abs(s) + .02 * w), le=(-1, -.1, 0), re=(1, -.1, 0),
                lw=(70, 38 * S(b, 2, .30)), rw=(-70, 38 * S(b, 2, .30)), shrug=(20, 20))

def gator(b):      # long jaws that open slowly and snap on two and four, creeping sideways
    f = b % 2; o = ease(f / 1.35) * (1 - ease((f - 1.72) / .2)); snap = bump(f, 1.98, .28) + bump(f + 2, 1.98, .28) + bump(f - 2, 1.98, .28); x = num(b, 8, {0: 0, 2: .22, 4: .0, 6: -.22}, .9); mv = S(b, 2, -.1); d = 1 if b % 8 < 4 else -1
    L = .10 * max(0, math.sin(math.pi * ((b % 2) - 1.1) / .9)) if b % 2 > 1.1 else 0; right = (b % 8) < 2 or (b % 8) >= 6; tw = num(b, 8, {0: 0, 2: 24, 4: 0, 6: -24}, .9)
    return dict(hip=(x, -.05 - .03 * o, -.17 - .05 * o + .02 * snap), hipr=(10, 0, tw * .4), chest=(22 - 16 * o + 6 * snap, 0, tw * .6), head=(4 - 10 * o, 0, tw), lf=(-.24 + x, .02, 0 if right else L, 22, 0), rf=(.24 + x, .02, L if right else 0, -22, 0),
                lk=(-.7, 1, 0), rk=(.7, 1, 0), lh=(-.02, .47 - .10 * o, -.10 - .24 * o), rh=(.02, .47 - .14 * o, -.05 + .42 * o), le=(-.7, 0, -.7), re=(.8, 0, .3), lw=(95, 0), rw=(95, 0))

def lowrider(b):   # sitting low, one hand on the wheel, the whole car bouncing
    h = abs(S(b, 1, 0)) ** .7; side = S(b, 4); nod = max(0, S(b, 1, .2)); arm = num(b, 8, {0: 0, 4: 1}, .8); lift = num(b, 8, {2: 0, 3: 1, 3.5: 0, 6: 0, 7: 1, 7.5: 0}, .45); q = 26 * S(b, 2)
    p = dict(hip=(.05 * side, -.17, -.33 + .075 * h + .05 * lift), hipr=(-16, 9 * side, 0), chest=(-4 - 6 * lift, 7 * side, -12 * side), head=(6 + 9 * nod, 8 * side, 18 * S(b, 8)), lf=(-.27, .10, 0, 26, 0), rf=(.27, .10, 0, -26, 0), lk=(-1, 1, 0), rk=(1, 1, 0),
             lh=(-.13 + .10 * math.sin(math.radians(q)), .36, -.13 + .06 * S(b, 2)), rh=(.34, .16, -.30 + .04 * h), le=(-1, -.2, -.6), re=(1, -.6, -.1), lw=(20, -30), rw=(-60, 20))
    r = dict(p, lh=(-.34, .16, -.30 + .04 * h), le=(-1, -.6, -.1), lw=(60, -20), rh=(.13 + .10 * math.sin(math.radians(q)), .36, -.13 - .06 * S(b, 2)), re=(1, -.2, -.6), rw=(-20, 30))
    return mix(p, r, arm)

A = dict(lh=(-.36, .22, -.02), rh=(.36, .22, -.02))
def coinop(b):     # an arcade machine: square arms, hard stops, a coin at the end
    up = dict(le=(-1, 0, .1), re=(1, 0, .1)); st = dict(hip=(0, 0, -.05), lf=(-.15, .02, 0, 6, 0), rf=(.15, .02, 0, -6, 0))
    k = {0: dict(st, **up, lh=(-.40, .10, .22), rh=(.40, .10, -.24), chest=(0, 0, 22), head=(0, 0, -30)), 1: dict(st, **up, lh=(-.40, .10, -.24), rh=(.40, .10, .22), chest=(0, 0, -22), head=(0, 0, 30)),
         2: dict(st, **up, lh=(-.22, .38, .02), rh=(.22, .38, .02), chest=(14, 0, 0), head=(-6, 0, 0), hip=(0, -.05, -.10)), 2.5: dict(st, **up, lh=(-.40, .16, .02), rh=(.40, .16, .02), chest=(-8, 0, 0), head=(8, 0, 0), hip=(0, .03, -.03)),
         3: dict(st, **up, lh=(-.22, .38, .02), rh=(.22, .38, .02), chest=(14, 16, 0), head=(-6, -18, 0), hip=(.05, -.05, -.10)), 3.5: dict(st, **up, lh=(-.22, .38, .02), rh=(.22, .38, .02), chest=(14, -16, 0), head=(-6, 18, 0), hip=(-.05, -.05, -.10)),
         4: dict(st, le=(-1, 0, 0), re=(1, 0, 0), lh=(-.46, .02, .0), rh=(.46, .02, .0), hipr=(0, 0, 32), chest=(0, 0, 0), head=(0, 0, 32)), 5: dict(st, le=(-1, 0, 0), re=(1, 0, 0), lh=(-.46, .02, .0), rh=(.46, .02, .0), hipr=(0, 0, -32), head=(0, 0, -32)),
         6: dict(st, hipr=(24, 0, 0), chest=(26, 0, 0), head=(34, 0, 0), hip=(0, -.12, -.10), lh=(-.20, .10, -.46), rh=(.20, .10, -.46), le=(-1, -.3, 0), re=(1, -.3, 0)),
         7: dict(st, re=(1, -.2, -.6), le=(-1, -.4, -.2), rh=(.20, .30, .18), lh=(-.26, -.02, -.34), head=(-4, 8, -10), chest=(0, 0, 10))}
    p = steps(b, 8, k, .17); j = .5 * S(b, .125) * max(0, 1 - (b % 1) * 5); p['chest'] = (p['chest'][0] + 2 * j, p['chest'][1], p['chest'][2] + 2 * j); p['lw'] = (40, 0); p['rw'] = (-40, 0)
    return p

def jetski(b):     # standing on the pegs, leaning through the turns, a jump and a hard landing
    f = b % 8; s = num(b, 16, {0: 0, 1.2: 1, 3.2: -1, 5: 1, 6: 0, 9.2: -1, 11.2: 1, 13: -1, 14: 0}, 1.1); j = math.sin(math.pi * min(1, max(0, (f - 6.2) / 1.1))); land = bump(f, 7.5, .35) + bump(f + 8, 7.5, .35); crouch = bump(f, 6.0, .4); r = .022 * S(b, .5)
    z = -.24 + r - .10 * crouch - .13 * land + .40 * j; k = .34 * j
    return dict(hip=(.13 * s, -.20 - .06 * crouch, z), hipr=(26 - 14 * j, 17 * s, -8 * s), chest=(4 - 12 * j + 8 * land, 9 * s, -10 * s), head=(2 + 6 * land, 10 * s, -16 * s), lf=(-.17, .0, k, 8, 10 * j), rf=(.17, .0, k, -8, 10 * j), lk=(-.5, 1, 0), rk=(.5, 1, 0),
                lh=(-.27, .40 - .04 * s, -.14 + .05 * s + .05 * j), rh=(.27, .40 + .04 * s, -.14 - .05 * s + .05 * j), le=(-1, -.2, .0), re=(1, -.2, .0), lw=(80, 0), rw=(-80 - 22 * max(0, S(b, 1)), 0))

def crab(b):       # low and wide, pincers up, four quick steps one way and four back
    f = b % 8; go = f / 4 if f < 4 else 2 - f / 4; x = -.34 + .68 * (round(go * 8) / 8 * 0 + go); st = b % 1; a = max(0, math.sin(2 * math.pi * st)); c = max(0, -math.sin(2 * math.pi * st)); way = 1 if f < 4 else -1
    if way < 0: a, c = c, a
    pin = .5 + .5 * S(b, .5); sp = .035 * S(b, 1, .25)
    return dict(hip=(x, -.09, -.31 + .025 * abs(S(b, 1))), hipr=(8, 6 * S(b, 1), 0), chest=(6, -8 * S(b, 1), 10 * S(b, 4)), head=(0, 10 * S(b, 2), way * -20 * min(1, 2 * min(f % 4, 4 - f % 4))), lf=(-.31 + x - sp, .05, .09 * c, 32, 10 * c), rf=(.31 + x + sp, .05, .09 * a, -32, 10 * a),
                lk=(-1, .8, 0), rk=(1, .8, 0), lh=(-.33, .12, .24 + .05 * S(b, 1)), rh=(.33, .12, .24 - .05 * S(b, 1)), le=(-1, -.1, -.5), re=(1, -.1, -.5), lw=(20 + 70 * pin, -20 + 40 * pin), rw=(-20 - 70 * pin, 20 - 40 * pin), shrug=(12, 12))

def hurricane(b):  # winds up, spins twice with the arms out, stops dead and points up; then runs on the spot
    f = b % 16
    run = lambda t: dict(hip=(0, 0, -.05 + .035 * abs(S(t, 2, 0))), hipr=(9, 4 * S(t, 2), 8 * S(t, 2)), chest=(4, 0, -20 * S(t, 2)), head=(2, 0, 0), lf=(-.10, .02 + .06 * max(0, S(t, 2)), .34 * max(0, S(t, 2)), 2, 30 * max(0, S(t, 2))), rf=(.10, .02 + .06 * max(0, -S(t, 2)), .34 * max(0, -S(t, 2)), -2, 30 * max(0, -S(t, 2))),
                         lh=(-.22, .10 - .20 * S(t, 2), -.20 + .16 * max(0, -S(t, 2))), rh=(.22, .10 + .20 * S(t, 2), -.20 + .16 * max(0, S(t, 2))), le=(-.4, -1, -.3), re=(.4, -1, -.3), lw=(20, 0), rw=(-20, 0))
    wind = dict(hip=(-.03, 0, -.17), hipr=(8, 0, 30), chest=(10, 0, 34), head=(0, 0, 20), lf=(-.18, .02, 0, 12, 0), rf=(.18, .02, 0, -12, 14), lh=(-.34, -.14, -.12), rh=(.02, .36, -.08), le=(-1, -.4, 0), re=(1, 0, .2))
    out = dict(hip=(0, 0, .0), hipr=(0, 0, 0), chest=(-6, 5 * S(f, 1), 0), head=(-6, 0, 0), lf=(-.05, .0, 0, 0, 26), rf=(.07, .02, .10, -4, 34), lh=(-.50, .06, .06), rh=(.50, .06, .06), le=(-.2, -1, 0), re=(.2, -1, 0), lw=(60, 0), rw=(-60, 0))
    point = dict(hip=(.06, 0, -.10), hipr=(0, 8, 0), chest=(-10, 12, 0), head=(-26, -8, -16), lf=(-.24, .02, 0, 16, 0), rf=(.20, .06, 0, -26, 26), lh=(-.30, .02, -.26), rh=(.24, .10, .47), le=(-1, -.7, 0), re=(1, 0, 0), lw=(0, 0), rw=(-60, 0), shrug=(0, 22))
    if f < 7: p = run(f)
    elif f < 8: p = mix(run(f), wind, ease(f - 7))
    elif f < 9: p = mix(wind, out, ease((f - 8.35) / .55))
    elif f < 12: p = out
    elif f < 15: p = mix(out, point, ease((f - 12) / .35)); p['hip'] = (p['hip'][0], p['hip'][1], p['hip'][2] - .03 * abs(S(f, 1)) * min(1, f - 12))
    else: p = mix(point, run(f), ease(f - 15))
    t = min(1, max(0, (f - 8.35) / 3.75)); p['spin'] = -720 * (t * t * (3 - 2 * t)) if f < 12.2 else 0.
    return p

flamingo_start = flamingo(0.)
ALL = [('Flamingo', 'flamingo', flamingo, 16, 104), ('Palm Tree', 'palm-tree', palm, 8, 96), ('Gator Snap', 'gator-snap', gator, 8, 112), ('Low Rider', 'low-rider', lowrider, 8, 92),
       ('Coin-Op', 'coin-op', coinop, 8, 120), ('Jet Ski', 'jet-ski', jetski, 16, 136), ('Crab Walk', 'crab-walk', crab, 8, 124), ('Hurricane', 'hurricane', hurricane, 16, 128)]
