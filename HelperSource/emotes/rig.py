"""Solve the Ethanol emotes using limb lengths, offsets and axis conversions.

The calibration uses measurements in metres and parent-relative rotation
matrices. Each dance is generated from pose functions in moves.py.
"""
import math
import numpy as np

ROOT_OFFSET = np.array([-0.0018772102, 0.0269347408, -0.1251661537])
HEAD_AXES = np.array([[0.6578977068, 0.7512829743, -0.0523303853], [-0.752764542, 0.6580097231, -0.019417489], [0.0198316987, 0.0521214634, 0.9984426857]])
AXES = {
    'ROOT': np.array([[0.9997169647, 0.0044375151, -0.0232950417], [-0.0045315489, 0.9999656109, -0.0069561672], [0.0233549905, 0.0070061068, 0.9997044327]]),
    'SPINE1': np.array([[0.0076462282, 0.059072041, -0.9982198079], [0.0987546284, 0.9933336706, 0.0595444611], [0.9950777232, -0.0990785335, 0.0017832775]]),
    'SPINE4': np.array([[0.9900162993, -0.1346409111, 0.0415380866], [0.1308695662, 0.9878735574, 0.0835539369], [-0.052236188, -0.0772616008, 0.9956474643]]),
    'NECK0': np.array([[0.8689858096, -0.4904452662, 0.0649739199], [0.4876687678, 0.8712920513, 0.0559528373], [-0.0841492899, -0.0169666587, 0.9963107654]]),
    'L_THIGH': np.array([[-0.1714410731, -0.0951056671, 0.980589388], [0.4275760086, 0.8895108139, 0.1611013807], [-0.8876070978, 0.4468356984, -0.1117784955]]),
    'L_CALF': np.array([[0.8601623796, 0.5097971616, -0.0120636531], [-0.5100173128, 0.8599657175, -0.0205709538], [-0.0001623138, 0.0238574314, 0.9997154279]]),
    'L_FOOT': np.array([[0.372415925, -0.9267337519, -0.0492319389], [0.9250259477, 0.3665648112, 0.0998866231], [-0.0746422553, -0.0827538273, 0.9937843751]]),
    'R_THIGH': np.array([[-0.0925773301, -0.091879662, 0.9914476352], [0.0022431779, 0.99570432, 0.0926460512], [-0.9957115147, 0.0108222598, -0.0918977435]]),
    'R_CALF': np.array([[0.9052746578, 0.4246404341, -0.0135147714], [-0.4249107436, 0.9047277524, -0.030013697], [-0.0005066408, 0.0328950962, 0.9994553577]]),
    'R_FOOT': np.array([[0.0064418494, -0.9997694584, 0.0204380227], [0.9636457193, 0.0006736067, -0.2671931136], [0.2670099865, 0.0214227503, 0.9634536149]]),
    'L_UPPERARM': np.array([[0.1762700634, -0.5689397645, -0.8032890663], [-0.0883180392, 0.8036075762, -0.5885310616], [0.9803519151, 0.1748394401, 0.0913803102]]),
    'L_FOREARM': np.array([[0.8891995428, -0.4573651188, 0.0086764272], [0.4574934656, 0.8887049217, -0.0311088915], [0.0065615024, 0.0316923227, 0.9994769216]]),
    'L_HAND': np.array([[0.91659702, -0.1190156945, 0.3816950752], [0.2759289065, 0.8792829934, -0.3884318036], [-0.289377175, 0.4611865717, 0.8386937491]]),
    'R_UPPERARM': np.array([[0.274626025, -0.1817837153, 0.9441975063], [-0.0122741499, 0.9812457114, 0.1924540061], [-0.9614662763, -0.0643945299, 0.267263686]]),
    'R_FOREARM': np.array([[0.8004701165, -0.5991068435, 0.0186119768], [0.5993778916, 0.8000386335, -0.0256518394], [0.0006339149, 0.0317279802, 0.9994955875]]),
    'R_HAND': np.array([[0.9306999223, 0.153194574, -0.332154089], [-0.0027247672, 0.911028062, 0.4124868064], [0.3658659062, -0.382829454, 0.848210801]]),
    'L_CLAVICLE': np.array([[0.1106998745, -0.0001507408, -0.9938596095], [-0.3323686658, 0.9424166235, -0.0370610221], [0.9366276362, 0.334420824, 0.1043476132]]),
    'R_CLAVICLE': np.array([[0.0733296944, -0.0326521589, 0.9967741115], [-0.2952302384, 0.9539879003, 0.0530175764], [-0.9526067406, -0.2980768507, 0.0601987049]]),
}
OFFSET = {
    'SPINE1': np.array([0.000817276, 0.0098768697, 0.0627299085]),
    'SPINE4': np.array([0.1859215945, -0.0016368024, -0.0017460501]),
    'L_CLAVICLE': np.array([0.1387605947, 0.0646880348, 0.0214717494]),
    'R_CLAVICLE': np.array([0.1373609181, 0.0623204918, -0.0301208763]),
    'L_UPPERARM': np.array([0.1248668877, 1.26327e-05, -2.03943e-05]),
    'R_UPPERARM': np.array([0.125005603, 8.0426e-05, 2.22079e-05]),
    'L_THIGH': np.array([-0.0862195653, 0.0038296654, -0.0579385036]),
    'R_THIGH': np.array([0.0862620607, 0.0036588225, -0.0578497755]),
}
LENGTH = {
    'L_FOREARM': 0.2560399383,
    'R_FOREARM': 0.2561417771,
    'L_HAND': 0.2480034072,
    'R_HAND': 0.2479488052,
    'L_CALF': 0.3934451677,
    'R_CALF': 0.3935657632,
    'L_FOOT': 0.3906405125,
    'R_FOOT': 0.3905805551,
}

CHEST0 = {
    'SPINE1': np.array([[-0.0151954105, 0.0657111055, -0.9977207343], [0.091849538, 0.9937114383, 0.0641213273], [0.9956569499, -0.0906621644, -0.0210188424]]),
    'SPINE4': np.array([[0.0458021853, 0.1440909753, -0.9885108497], [0.2176201981, 0.9643434193, 0.1506121501], [0.9749582602, -0.2219900007, 0.0127389278]]),
}
rad = math.radians
def rx(d): c, s = math.cos(rad(d)), math.sin(rad(d)); return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])
def ry(d): c, s = math.cos(rad(d)), math.sin(rad(d)); return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
def rz(d): c, s = math.cos(rad(d)), math.sin(rad(d)); return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])
def turn(pry): return rz(pry[2]) @ rx(-pry[0]) @ ry(pry[1])   # lean forward, lean to the right, turn to the left
def unit(v): return v / max(1e-9, np.linalg.norm(v))
def frame(x, z): x = unit(x); z = unit(z - x * (z @ x)); return np.column_stack([x, np.cross(z, x), z])

BONES = ['ROOT', 'SPINE1', 'SPINE4', 'NECK0', 'L_THIGH', 'L_CALF', 'L_FOOT', 'R_THIGH', 'R_CALF', 'R_FOOT', 'L_UPPERARM', 'L_FOREARM', 'L_HAND',
         'R_UPPERARM', 'R_FOREARM', 'R_HAND', 'L_CLAVICLE', 'R_CLAVICLE']   # the first 15 matter most: other dancers get those
PARENT = {'SPINE1': 'ROOT', 'SPINE4': 'SPINE1', 'NECK0': 'SPINE4', 'L_THIGH': 'ROOT', 'R_THIGH': 'ROOT', 'L_CALF': 'L_THIGH', 'R_CALF': 'R_THIGH', 'L_FOOT': 'L_CALF',
          'R_FOOT': 'R_CALF', 'L_CLAVICLE': 'SPINE4', 'R_CLAVICLE': 'SPINE4', 'L_UPPERARM': 'L_CLAVICLE', 'R_UPPERARM': 'R_CLAVICLE', 'L_FOREARM': 'L_UPPERARM',
          'R_FOREARM': 'R_UPPERARM', 'L_HAND': 'L_FOREARM', 'R_HAND': 'R_FOREARM'}
ORDER = ['ROOT', 'SPINE1', 'SPINE4', 'NECK0', 'L_CLAVICLE', 'R_CLAVICLE', 'L_UPPERARM', 'L_FOREARM', 'L_HAND', 'R_UPPERARM', 'R_FOREARM', 'R_HAND', 'L_THIGH', 'L_CALF',
         'L_FOOT', 'R_THIGH', 'R_CALF', 'R_FOOT']
def seg(a, b): return LENGTH[b]
FLOOR = -.925                                   # height of a standing ankle
FOOT0 = np.column_stack([[0, .902, -.432], [0, .432, .902], [1, 0, 0]])
HEAD0 = np.column_stack([[0, 0, 1.], [0, 1., 0], [-1., 0, 0]])   # looking straight ahead

DEFAULT = dict(hip=(0, 0, 0), hipr=(0, 0, 0), chest=(0, 0, 0), head=(0, 0, 0), spin=0., lf=(-.13, .02, 0, 8, 0), rf=(.13, .02, 0, -8, 0), lk=(-.25, 1, 0), rk=(.25, 1, 0),
               lh=(-.24, .06, -.46), rh=(.24, .06, -.46), le=(-.5, -1, -.2), re=(.5, -1, -.2), lw=(0, 0), rw=(0, 0), shrug=(0, 0))
def mirror(p):
    q = dict(DEFAULT); q.update(p); m = lambda v: (-v[0],) + tuple(v[1:]); f = lambda v: (-v[0], v[1], v[2], -v[3], v[4]); r = lambda v: (v[0], -v[1], -v[2])
    return dict(hip=m(q['hip']), hipr=r(q['hipr']), chest=r(q['chest']), head=r(q['head']), spin=-q['spin'], lf=f(q['rf']), rf=f(q['lf']), lk=m(q['rk']), rk=m(q['lk']),
                lh=m(q['rh']), rh=m(q['lh']), le=m(q['re']), re=m(q['le']), lw=q['rw'], rw=q['lw'], shrug=q['shrug'][::-1])
def mix(a, b, w):
    a = dict(DEFAULT, **a); b = dict(DEFAULT, **b)
    return {k: tuple((1 - w) * np.array(a[k]) + w * np.array(b[k])) if k != 'spin' else (1 - w) * a[k] + w * b[k] for k in a}

def solve(p):
    """The world turn and place of every bone for a pose; what doesn't reach is stretched as far as it goes."""
    p = dict(DEFAULT, **p); S = rz(p['spin']); W = {}
    R = S @ turn(p['hipr']); pos = S @ np.array([p['hip'][0], p['hip'][1], 0.]) + np.array([0, 0, p['hip'][2]]) + ROOT_OFFSET
    W['ROOT'] = (pos, R @ np.eye(3))
    def rigid(n, par): P, Q = W[par]; return P + Q @ OFFSET[n], Q @ AXES[n]
    C = turn(p['chest']); half = turn([.5 * v for v in p['chest']])
    q, _ = rigid('SPINE1', 'ROOT'); W['SPINE1'] = (q, R @ half @ CHEST0['SPINE1'])
    q, _ = rigid('SPINE4', 'SPINE1'); W['SPINE4'] = (q, R @ C @ CHEST0['SPINE4']); CH = R @ C
    W['NECK0'] = (None, S @ turn(p['head']) @ HEAD0 @ HEAD_AXES.T)
    for s, sg in (('L_', -1), ('R_', 1)):
        q, r = rigid(s + 'CLAVICLE', 'SPINE4'); lift = p['shrug'][0 if sg < 0 else 1]; W[s + 'CLAVICLE'] = (q, CH @ ry(-sg * lift) @ CH.T @ r)
        sh, _ = rigid(s + 'UPPERARM', s + 'CLAVICLE'); a, b = seg(s + 'UPPERARM', s + 'FOREARM'), seg(s + 'FOREARM', s + 'HAND')
        h = p['lh' if sg < 0 else 'rh']; mid = W['SPINE4'][0] + CH @ np.array([0, -.02, .15]); T = mid + CH @ np.array(h); e = unit(CH @ np.array(p['le' if sg < 0 else 're'], float))
        el, d1, d2, z = two(sh, T, e, a, b, 1); W[s + 'UPPERARM'] = (sh, frame(d1, z)); W[s + 'FOREARM'] = (el, frame(d2, z))
        w = p['lw' if sg < 0 else 'rw']; W[s + 'HAND'] = (el + d2 * b, W[s + 'FOREARM'][1] @ rx(w[0]) @ ry(w[1]))
        f = p['lf' if sg < 0 else 'rf']; Q = S @ rz(f[3]) @ rx(-f[4]) @ FOOT0
        ball = np.array([0, .13, -.06]); up = rz(f[3]) @ (ball - rx(-f[4]) @ ball)       # the heel comes up over the ball of the foot
        T = S @ (np.array([f[0], f[1], 0.]) + np.array([up[0], up[1], 0])) + np.array([0, 0, FLOOR + f[2] + up[2]])
        hp, _ = rigid(s + 'THIGH', 'ROOT'); k = unit(S @ rz(f[3] * .6) @ np.array(p['lk' if sg < 0 else 'rk'], float)); a, b = seg(s + 'THIGH', s + 'CALF'), seg(s + 'CALF', s + 'FOOT')
        kn, d1, d2, z = two(hp, T, k, a, b, -1); W[s + 'THIGH'] = (hp, frame(d1, z)); W[s + 'CALF'] = (kn, frame(d2, z)); W[s + 'FOOT'] = (kn + d2 * b, Q)
        W[s + 'FOREARM_reach'] = np.linalg.norm(T - hp) / (a + b)
    return W
def two(o, T, e, a, b, sg):
    d = T - o; L = np.linalg.norm(d); u = unit(d); L = min(max(L, abs(a - b) + .02), (a + b) * .995); e = unit(e - u * (e @ u))
    c = (a * a + L * L - b * b) / (2 * a * L); m = o + u * a * c + e * a * math.sqrt(max(0, 1 - c * c)); t = o + u * L
    return m, unit(m - o), unit(t - m), sg * np.cross(e, u)
def quat(M):
    t = np.trace(M); q = np.zeros(4)
    if t > 0: s = math.sqrt(t + 1) * 2; q[:] = (.25 * s, (M[2, 1] - M[1, 2]) / s, (M[0, 2] - M[2, 0]) / s, (M[1, 0] - M[0, 1]) / s)
    else:
        i = int(np.argmax(np.diag(M))); j, k = (i + 1) % 3, (i + 2) % 3; s = math.sqrt(1 + M[i, i] - M[j, j] - M[k, k]) * 2
        q[0] = (M[k, j] - M[j, k]) / s; q[1 + i] = .25 * s; q[1 + j] = (M[j, i] + M[i, j]) / s; q[1 + k] = (M[k, i] + M[i, k]) / s
    return q / np.linalg.norm(q)
def turns(W):
    """Per bone the turn the game has to add (w x y z), and where the root goes, in metres."""
    o = {'ROOT': quat(AXES['ROOT'].T @ W['ROOT'][1])}
    for n in BONES[1:]:
        P = PARENT[n]; o[n] = quat(AXES[n].T @ W[P][1].T @ W[n][1])
    return o, W['ROOT'][0] - ROOT_OFFSET
