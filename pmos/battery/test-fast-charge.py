import importlib.machinery, importlib.util, itertools, random, sys
l = importlib.machinery.SourceFileLoader('fc', 'fast-charge'); sp = importlib.util.spec_from_loader('fc', l); fc = importlib.util.module_from_spec(sp); sys.dont_write_bytecode = True; l.exec_module(fc)
class Sim(fc.Phone):
    def __init__(s, **k):
        s.t = 0; s.plug = 0; s.kind = 'pd'; s.mod = 0; s.t_load = 0; s.cut = 7; s.ua = 2000000; s.temp = 255; s.health = 'Good'; s.over = 0; s.fail = {}; s.logs = []; s.contract = 1; s.__dict__.update(k)
    now = lambda s: s.t
    def sleep(s, d): s.t += d
    def log(s, *a): s.logs.append((round(s.t, 1), ' '.join(map(str, a))))
    def bad(s, what):
        if s.fail.get(what, 0): s.fail[what] -= 1; raise OSError('sim ' + what)
    def mv(s):
        if not s.plug: return 0
        if s.mod:
            d = s.t - s.t_load
            if d < 2: return 0            # port reset
            if s.kind == 'pd' and s.contract and d > 4: return 9000 + s.over
        return 5000
    def state(s):
        s.bad('state'); v = s.mv()
        return dict(online=int(v > 4000), mv=v, lim={'pc': 500, 'pd': 1300 if v > 8000 else 3000, 'dumb': 3000}[s.kind], temp=s.temp, health=s.health)
    def online(s): return int(s.mv() > 4000)
    def loaded(s): return bool(s.mod)
    def load(s): s.bad('load'); s.mod = 1; s.t_load = s.t
    def unload(s): assert s.cut == 7, 'unload with switch open'; s.mod = 0
    def charge_ua(s, ua=None):
        if ua is not None: s.bad('ua'); s.ua = ua
        return s.ua
    def normal_ua(s): return 2000000
    def switch(s, w): s.bad('switch'); s.cut = 1 if w else 7
def run(events, secs=120, **k):
    s = Sim(**k); f = fc.FastCharge(s); f.start(); ev = sorted(events); seen = []
    lag = 0; opened = 0
    while s.t < secs:
        while ev and ev[0][0] <= s.t: s.__dict__.update(ev.pop(0)[1])
        before = s.t; s.sleep(f.guarded_step())
        unsafe = s.cut == 1 and (s.mv() < 8000 or s.health != 'Good' or s.mv() > 9600 or not 130 <= s.temp <= 420)
        lag = lag + (s.t - before) if unsafe else 0; assert lag <= 7, ('open too long', s.t, s.logs)
        opened |= s.cut == 1
    return s, f, opened
def ok(name, c): print('ok ' if c else 'FAIL', name); bad.append(name) if not c else None
bad = []
s, f, o = run([(5, {'plug': 1})]); ok('9 V reached', o and s.ua == 2800000 and s.mod)
s, f, o = run([(5, {'plug': 1}), (60, {'plug': 0})]); ok('unplug restores and unloads', o and not s.mod and s.cut == 7 and s.ua == 2000000)
s, f, o = run([(5, {'plug': 1}), (40, {'plug': 0}), (43, {'plug': 1})]); ok('quick replug', s.cut == 1)
s, f, o = run([(5, {'plug': 1}), (40, {'plug': 0}), (60, {'plug': 1})]); ok('replug', s.cut == 1)
s, f, o = run([(5, {'plug': 1})], kind='pc'); ok('PC port left alone', not o and not s.mod and s.ua == 2000000)
s, f, o = run([(5, {'plug': 1})], kind='dumb'); ok('5 V charger stays normal', not o and s.ua == 2000000)
for n, e in (('overheat fault', {'health': 'Overheat'}), ('hot battery', {'temp': 430}), ('cold battery', {'temp': 100}), ('input too high', {'over': 900})):
    s, f, o = run([(5, {'plug': 1}), (50, e), (80, {'health': 'Good', 'temp': 255, 'over': 0})]); ok(n + ' closes and stays closed', o and s.cut == 7 and s.ua == 2000000)
s, f, o = run([(5, {'plug': 1}), (50, {'temp': 430}), (60, {'plug': 0, 'temp': 255}), (80, {'plug': 1})]); ok('works again after replug', s.cut == 1)
s, f, o = run([(5, {'plug': 1})], temp=120); ok('cold start refused', not s.mod and not o)
s, f, o = run([(5, {'plug': 1}), (40, {'contract': 0}), (70, {'contract': 1})]); ok('contract lost and back', s.cut == 1)
for w, n in itertools.product(('state', 'load', 'ua', 'switch'), (1, 2, 4)):
    s, f, o = run([(5, {'plug': 1, 'fail': {w: n}}), (70, {'plug': 0})], 140); ok(f'{w} fails {n}x, clean at the end', s.cut == 7 and s.ua == 2000000 and not s.mod)
for w in ('state', 'ua', 'switch'):
    s, f, o = run([(5, {'plug': 1}), (40, {'fail': {w: 3}}), (41, {'plug': 0})], 140); ok(f'{w} fails while closing', s.cut == 7 and s.ua == 2000000 and not s.mod)
s = Sim(plug=1, mod=1, cut=1, ua=2800000, t_load=-9); f = fc.FastCharge(s); f.start(); ok('restart after a crash restores first', s.cut == 7 and s.ua == 2000000)
s, f, o = run([(5, {'plug': 1})], 40); f.stop(); ok('service stop', s.cut == 7 and not s.mod and s.ua == 2000000)
R = random.Random(1)
for i in range(3000):
    ev = [(5, {'plug': 1})] + [(R.uniform(6, 150), R.choice([{'plug': 0}, {'plug': 1}, {'temp': R.randint(50, 480)}, {'over': 800}, {'over': 0}, {'health': 'Overheat'}, {'health': 'Good'}, {'contract': 0}, {'contract': 1}, {'fail': {R.choice(['state', 'load', 'ua', 'switch']): R.randint(1, 3)}}])) for _ in range(R.randint(1, 9))] + [(160, {'plug': 0, 'fail': {}})]
    s, f, o = run(ev, 185); 
    if not (s.cut == 7 and not s.mod and s.ua == 2000000): bad.append(('random', i, s.logs[-5:]))
print('failures', len(bad), bad[:3]); sys.exit(bool(bad))
