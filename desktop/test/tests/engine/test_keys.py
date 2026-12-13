"""Keyboard mode, step 1: the channel's Keyboard profile, apart from its
Conductor one. Play: the keys as played. Arp (KeyArp.hpp): the keys held
are its notes; the first key starts it at that key's sample on the master
tempo, transport playing or stopped, nothing of the Conductor's involved;
one key repeats at the Division, keys added or let go change the notes from
the next step (or At once), all let go: it stops. Its orders, range and
octave path, repeat, the Euclidean rhythm (length, density, rotate), gate,
latch, velocity; modulation moves its gate / density / ratchet; the step
view shows its cycle; switching modes keeps both profiles."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from engine_api import *  # noqa: E402,F403

print(f"== {DLL_PATH}")

BPM = 120.0
STOPPED = (False, BPM, 0.0)
STEP = 0.25  # 1/8 at 120 BPM, in seconds


def run(e, seconds, clock=STOPPED):
    L, R, fr = e.render(seconds, clock, collect=True)
    return L, fr


def hits(fr, slot=0):
    return [round(f.ch[slot].note) for f in fr if f.ch[slot].hit]


def hit_times(fr, slot=0):
    t, out = 0, []
    for f in fr:
        if f.ch[slot].hit:
            out.append(t / SR)
        t += f.block
    return out


def fresh(gen="Arp", **kw):
    """Slot 0 alone in Keyboard mode, the Keyboard Arp (or Play), a held sound, the transport stopped."""
    e = Engine()
    e.solo_arp(0, "Up", "1/8", pool="Fifths", sus=0.6, dec=0.3, att=0.0, gate=0.5, bpm=BPM)
    e.set("sync", 0)  # the host's clock (its transport stopped in these runs)
    e.set("amp_r", 0.05, 0)
    e.play_by(0, "Keyboard")
    e.keys(0, kgen=gen, **kw)
    run(e, 0.1)
    return e


def chord(e, notes, vel=100):
    for n in notes:
        e.note_on(n, vel)


# ---- the defaults: Keyboard mode plays nothing until a key; the Conductor's generator rests
e = fresh()
L, fr = run(e, 1.0, (True, BPM, 0.0))
check(rms(L) < 1e-5, "Keyboard mode, transport running, no keys: silence (the Conductor pattern rests)")

# ---- one key, transport stopped: it starts at once and repeats at the Division
e.note_on(60, 100)
L, fr = run(e, 2.0)
h, t = hits(fr), hit_times(fr)
check(set(h) == {60} and len(h) == 8, f"one key C4, transport stopped: C repeated, 8 times in 2 s ({h})")
gaps = np.diff(t)
check(np.allclose(gaps, STEP, atol=0.012), f"... every 1/8 at the master tempo ({gaps.min():.3f}-{gaps.max():.3f} s)")
check(t[0] < 0.012, f"... the first at the press ({t[0] * 1000:.1f} ms)")

# ---- keys added while holding join from the next step; keys let go leave
e.note_on(67, 100)  # G
L, fr = run(e, 1.0)
check(hits(fr) == [60, 67, 60, 67], f"G added: C G C G ({hits(fr)})")
e.note_on(64, 100)  # E
L, fr = run(e, 1.5)
check(set(hits(fr)) == {60, 64, 67} and hits(fr)[:3] in ([60, 64, 67], [64, 67, 60], [67, 60, 64]), f"E added: up over C E G ({hits(fr)})")
e.note_off(67)
L, fr = run(e, 1.0)
check(set(hits(fr)) == {60, 64}, f"G let go: C E ({hits(fr)})")
e.note_off(60)
e.note_off(64)
L, fr = run(e, 1.0)
check(not hits(fr) and rms(L[-9600:]) < 1e-4 and fr[-1].ch[0].keys == 0, "all let go: it stops, its notes end")
e.close()

# ---- the first note sounds at the key's sample, transport stopped or running mid-beat
for clock, what in ((STOPPED, "stopped"), ((True, BPM, 1.37), "running mid-beat")):
    e = fresh()
    e.set("amp_a", 0.0, 0)
    lat = e.latency()
    e.note_on(57, 127, frame=300)
    L, _ = e.render(1024 / SR, clock, block=512)
    first = int(np.argmax(np.abs(L) > 1e-4))
    check(abs(first - (300 + lat)) <= 4, f"transport {what}: sound from sample {first} (key at 300, +{lat} look-ahead)")
    e.close()

# ---- the master tempo: 1/16 at 90 BPM = 0.1667 s
e = fresh(ka_div="1/16")
e.set("tempo", 90)
e.note_on(60, 100)
L, fr = run(e, 2.0, (False, 90.0, 0.0))
gap = np.median(np.diff(hit_times(fr)))
check(abs(gap - 1 / 6) < 0.006, f"1/16 at 90 BPM: every {gap:.4f} s (want 0.1667)")
e.close()

# ---- nothing of the Conductor's: its key, chord, progression, transport change nothing
seqs = []
for root, scale, prog, clock in ((9, 1, 0, STOPPED), (2, 0, 4, (True, BPM, 3.3))):
    e = fresh()
    e.set("root", root)
    e.set("scale", scale)
    e.set("prog", prog)
    chord(e, (62, 69))
    L, fr = run(e, 1.5, clock)
    seqs.append(hits(fr))
    e.close()
check(seqs[0] == seqs[1] and set(seqs[0]) == {62, 69}, f"Conductor key / chord / transport changed: the same notes ({seqs[0]})")

# ---- the orders, over C E G (60 64 67)
want = {"Up": [60, 64, 67, 60, 64, 67], "Down": [67, 64, 60, 67, 64, 60], "Ping-pong": [60, 64, 67, 64, 60, 64],
        "Ping-pong ends": [60, 64, 67, 67, 64, 60], "Down-up": [67, 64, 60, 64, 67, 64], "Converge": [60, 67, 64, 60, 67, 64],
        "Diverge": [64, 67, 60, 64, 67, 60]}
for order, w in want.items():
    e = fresh(ka_order=order)
    chord(e, (60, 64, 67))
    L, fr = run(e, 1.5)
    check(hits(fr)[:6] == w, f"{order}: {hits(fr)[:6]}")
    e.close()
e = fresh(ka_order="As played")
for n in (67, 60, 64):
    e.note_on(n, 100)
L, fr = run(e, 1.5)
check(hits(fr)[:6] == [67, 60, 64, 67, 60, 64], f"As played (G C E pressed): {hits(fr)[:6]}")
e.close()
e = fresh(ka_order="Chord")
chord(e, (60, 64, 67))
L, fr = run(e, 0.6)
vn = sorted(round(x) for x in list(fr[-1].ch[0].voiceNote)[:fr[-1].ch[0].voices])
check(vn == [60, 64, 67] and len(hits(fr)) >= 2, f"Chord: all three together each step ({vn})")
e.close()
e = fresh(ka_order="Random")
chord(e, (60, 64, 67))
L, fr = run(e, 4.0)
check(set(hits(fr)) == {60, 64, 67} and hits(fr)[:6] != want["Up"], f"Random: all three, not in order ({hits(fr)[:8]})")
e.close()

# ---- range and octave path, repeat
e = fresh(ka_range=2)
chord(e, (60, 67))
L, fr = run(e, 2.0)
check(hits(fr)[:5] == [60, 67, 72, 79, 60], f"Range 2, Wrap: C G C' G' C ({hits(fr)[:5]})")
e.close()
e = fresh(ka_range=3, ka_path="Ping-pong")
e.note_on(60, 100)
L, fr = run(e, 2.0)
check(hits(fr)[:5] == [60, 72, 84, 72, 60], f"Range 3, octave Ping-pong: C C' C'' C' C ({hits(fr)[:5]})")
e.close()
e = fresh(ka_repeat=2)
chord(e, (60, 64))
L, fr = run(e, 2.0)
check(hits(fr)[:6] == [60, 60, 64, 64, 60, 60], f"Repeat 2: C C E E C C ({hits(fr)[:6]})")
e.close()

# ---- the rhythm: Length 4, Density 50%: every other step plays; Rotate 1 moves it
e = fresh(ka_len=4, ka_density=0.5)
e.note_on(60, 100)
L, fr = run(e, 2.0)
gap = np.median(np.diff(hit_times(fr)))
check(abs(gap - 2 * STEP) < 0.012 and len(hits(fr)) == 4, f"Length 4, Density 50%: a hit every other step ({len(hits(fr))} in 2 s)")
check(fr[-1].ch[0].length == 4, "the step view: a cycle of 4")
sn = list(fr[-1].ch[0].stepNote)[:4]
check(sn.count(60) == 2 and sn.count(-1) == 2, f"... showing C on the steps that play ({sn})")
e.close()

# ---- gate: 25% of the step
e = fresh(ka_gate=0.25)
e.set("amp_r", 0.0, 0)
e.note_on(69, 127)
L, fr = run(e, 1.0)
env, _ = env_frames(L, ms=2)
on = np.mean(env > 0.3 * env.max())
check(0.2 < on < 0.4, f"Gate 25%: sounding {on * 100:.0f}% of the time")
e.close()

# ---- latch: it goes on after the keys are let go; the next keys replace them
e = fresh(latch=1)
chord(e, (62, 65))
run(e, 0.3)
e.note_off(62)
e.note_off(65)
L, fr = run(e, 1.5)
check(set(hits(fr)) == {62, 65} and fr[-1].ch[0].keys == 2, f"Latch: D F go on after they are let go ({hits(fr)[:4]})")
e.note_on(57, 100)
L, fr = run(e, 1.0)
check(set(hits(fr)[1:]) == {57}, f"the next key replaces them ({hits(fr)})")
e.close()

# ---- NEW KEYS: Join at once sounds an added key the moment it is pressed; Join (the default) waits for the next step
e = fresh(ka_change="Join at once", ka_div="1/4")
e.note_on(60, 100)
run(e, 0.1)  # the next step is 0.4 s away
e.note_on(67, 100)
L, fr = run(e, 0.2)
check(67 in hits(fr), f"Join at once: G sounds right away, before the next step ({hits(fr)})")
e.close()
e = fresh(ka_div="1/4")
e.note_on(60, 100)
run(e, 0.1)
e.note_on(67, 100)
L, fr = run(e, 0.2)
check(67 not in hits(fr), "Join (the default): G waits for the next step")
e.close()


def after_adding(change):
    """C E G held, Up at 1/8: C at 0, E at 0.25 s; B added at 0.3 s. The notes from then, and when the first came."""
    e = fresh(ka_change=change)
    chord(e, (60, 64, 67))
    run(e, 0.3)
    e.note_on(71, 100)
    L, fr = run(e, 1.0)
    out = hits(fr), hit_times(fr)
    e.close()
    return out


h, t = after_adding("Join")
check(h[:4] == [67, 71, 60, 64] and abs(t[0] - 0.2) < 0.012, f"Join: the order carries on, G B C E from the next step ({h[:4]})")
h, t = after_adding("Restart")
check(h[:4] == [60, 64, 67, 71] and abs(t[0] - 0.2) < 0.012, f"Restart: the next step starts again from C: C E G B ({h[:4]})")
h, t = after_adding("Retrigger")
check(h[:4] == [60, 64, 67, 71] and t[0] < 0.012, f"Retrigger: C at once, at the press ({t[0] * 1000:.0f} ms), then E G B ({h[:4]})")
check(np.allclose(np.diff(t[:4]), STEP, atol=0.012), f"... the steps counted from the press ({np.round(np.diff(t[:4]), 3)})")

# ---- a new latched chord starts its order from the first note (whatever NEW KEYS is)
e = fresh(latch=1)
chord(e, (60, 64, 67))
run(e, 0.3)  # C, E played
for n in (60, 64, 67):
    e.note_off(n)
run(e, 0.1)
chord(e, (57, 61, 64))  # a new chord after all were let go: A C# E
L, fr = run(e, 1.0)
check(hits(fr)[:3] == [57, 61, 64], f"Latch, a new chord: from its first note, A C# E ({hits(fr)[:3]})")
e.close()

# ---- velocity: as played
lv = []
for vel in (127, 30):
    e = fresh()
    e.note_on(69, vel)
    L, fr = run(e, 1.0)
    lv.append(rms(L))
    e.close()
check(lv[0] > 1.8 * lv[1], f"Velocity As played: a hard key louder than a soft one ({lv[0]:.4f} vs {lv[1]:.4f})")

# ---- modulation: a macro moves Density (0% plays nothing; the macro brings it to 100%)
e = fresh(ka_density=0.0)
e.note_on(60, 100)
L, fr = run(e, 1.0)
check(not hits(fr), "Density 0%: no hits")
dens = GLOBAL_IDS + KEY_PARAMS["ka_density"]
e.set_id(MACRO_ON_BASE + 4, 1)
e.set_id(macro_id(4), 1.0)
e.route(0, SRC_MACRO1 + 4, dens, 1.0, pol=0)
L, fr = run(e, 1.0)
check(len(hits(fr)) >= 3, f"a macro routed to Keys density brings the hits back ({len(hits(fr))})")
e.close()

# ---- Play: the keys as played, no pattern
e = fresh("Play")
e.note_on(69, 100)
L, fr = run(e, 1.0)
check(fr[-1].ch[0].voices == 1 and abs(peak_freq(L[4800:], 100, 2000) - 440) < 2 and len(hits(fr)) == 1,
      "Play: one key, one held note (A4, 440 Hz)")
e.close()

# ---- the two profiles stay apart: Conductor mode plays its own pattern again, keys do nothing there
e = fresh(ka_order="Down", ka_div="1/16")
e.play_by(0, "Conductor")
L, fr = run(e, 2.0, (True, BPM, 0.0))
c = hits(fr)
check(len(c) == 8, f"back in Conductor mode: its own 1/8 arp plays with the transport ({len(c)} in 2 s)")
e.note_on(90, 100)
L, fr = run(e, 1.0, (True, BPM, 4.0))
check(90 not in hits(fr) and fr[-1].ch[0].keys == 0, "... and a key does nothing there")
e.close()

done()
