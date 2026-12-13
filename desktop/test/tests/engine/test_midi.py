"""A MIDI keyboard on the channels it plays (Keyboard mode, its generator Play):
live notes on each one's sound, while the transport is stopped and beside its
pattern; velocity, chords, the sustain pedal, all-notes-off, several channels
layered, one that stops listening or is removed (its notes end), Conductor
(keys ignored, the default) and Keyboard (the pattern rests), a drum channel,
an event placed inside a block, and the telemetry (keys, midiKeys, hits,
voices)."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from engine_api import *  # noqa: E402,F403

print(f"== {DLL_PATH}")

STOPPED = (False, 120.0, 0.0)  # a host clock with its transport stopped: the generators play nothing


def keyboard(slot=0, sus=1.0, rel=0.1):
    """Slot `slot` alone, a sine with a held sustain, the host clock stopped, the keyboard on it (Keyboard, Play)."""
    e = Engine()
    e.solo_arp(slot, "Up", "1/8", pool="Root", sus=sus, dec=0.3, att=0.0, gate=0.5)
    e.set("sync", 0)  # the host's clock
    e.set("amp_r", rel, slot)
    e.play_by(slot, "Keyboard")
    e.keys(slot, kgen="Play")
    e.warm(0.1, STOPPED)
    return e


def play(e, seconds, clock=STOPPED):
    L, R, fr = e.render(seconds, clock, collect=True)
    return L, fr


# ---- stopped: nothing until a key; a key is its note on the channel's sound, held while it is down
e = keyboard()
L, fr = play(e, 0.2)
check(rms(L) < 1e-5, f"transport stopped, no keys: silence (rms {rms(L):.2e})")
check(fr and fr[-1].midiKeys == 0 and fr[-1].ch[0].keys == 0, "no keys held")
e.note_on(69, 127)
L, fr = play(e, 0.6)
f0 = peak_freq(L[4800:], 100, 2000)
check(abs(f0 - 440) < 2, f"A4 (69) plays 440 Hz: {f0:.1f}")
check(any(f.ch[0].hit for f in fr[:2]), "the note is a hit in the channel's telemetry")
check(fr[-1].midiKeys == 1 and fr[-1].ch[0].keys == 1 and fr[-1].ch[0].voices == 1 and abs(fr[-1].ch[0].voiceNote[0] - 69) < 0.01,
      f"held: midiKeys {fr[-1].midiKeys}, voices {fr[-1].ch[0].voices}, note {fr[-1].ch[0].voiceNote[0]:.1f}")
held = rms(L[-4800:])
check(held > 0.01, f"it rings while held (rms {held:.4f} after 0.5 s)")
e.note_off(69)
L, fr = play(e, 1.0)
check(rms(L[-4800:]) < 1e-4 and fr[-1].midiKeys == 0, f"let go: it releases to silence (rms {rms(L[-4800:]):.2e}), no keys held")
e.close()

# ---- velocity: 127 against 32, the gain 0.25 + 0.75 * vel
lv = {}
for vel in (127, 32):
    e = keyboard()
    e.note_on(69, vel)
    L, _ = play(e, 0.5)
    lv[vel] = rms(L[-4800:])
    e.close()
want = 1.0 / (0.25 + 0.75 * 32 / 127)
check(abs(lv[127] / lv[32] - want) < 0.15 * want, f"velocity: 127 / 32 = {lv[127] / lv[32]:.2f} (want {want:.2f})")

# ---- a chord: three voices, each note in the spectrum
e = keyboard()
for n in (60, 64, 67):
    e.note_on(n, 100)
L, fr = play(e, 0.5)
notes = sorted(round(x) for x in list(fr[-1].ch[0].voiceNote)[:fr[-1].ch[0].voices])
check(notes == [60, 64, 67] and fr[-1].midiKeys == 3, f"C E G held: voices {notes}, midiKeys {fr[-1].midiKeys}")
seg = L[-24000:]
lev = [band_level(seg, midi_hz(n)) for n in (60, 64, 67)]
off = band_level(seg, midi_hz(62))
check(min(lev) > 10 * off, f"each note sounds: {[round(x, 4) for x in lev]} against D {off:.5f}")
e.note_off(64)
L, fr = play(e, 0.6)
seg = L[-12000:]
check(fr[-1].midiKeys == 2 and band_level(seg, midi_hz(64)) < 0.05 * band_level(seg, midi_hz(60)),
      "E let go: it ends, C and G ring on")
e.close()

# ---- more keys than voices: the oldest is taken, the newest all sound
e = keyboard()
for n in range(60, 68):
    e.note_on(n, 100)
L, fr = play(e, 0.3)
check(fr[-1].ch[0].voices <= 6 and sorted(round(x) for x in list(fr[-1].ch[0].voiceNote)[:fr[-1].ch[0].voices]) == list(range(62, 68)),
      f"8 keys on 6 voices: the last 6 sound ({sorted(round(x) for x in list(fr[-1].ch[0].voiceNote)[:fr[-1].ch[0].voices])})")
e.close()

# ---- the sustain pedal holds a released key until it comes up
e = keyboard()
e.midi(0xB0, 64, 127)
e.note_on(69, 100)
play(e, 0.2)
e.note_off(69)
L, fr = play(e, 0.6)
check(rms(L[-4800:]) > 0.01 and fr[-1].midiKeys == 1, f"pedal down, key up: it rings on (rms {rms(L[-4800:]):.4f}), held 1")
e.midi(0xB0, 64, 0)
L, fr = play(e, 1.0)
check(rms(L[-4800:]) < 1e-4 and fr[-1].midiKeys == 0, "pedal up: it releases")
e.close()

# ---- all notes off (CC 123), on any MIDI channel
e = keyboard()
e.note_on(60, 100)
e.note_on(67, 100)
play(e, 0.2)
e.midi(0xB5, 123, 0)
L, fr = play(e, 1.0)
check(rms(L[-4800:]) < 1e-4 and fr[-1].midiKeys == 0, "CC 123 (MIDI channel 6): every note released")
e.close()

# ---- layered: every channel the keyboard plays sounds the key; Conductor ones do not; one that stops listening
# or is removed lets its keys go
e = keyboard()
for sl in (1, 2):
    e.set("gen", 1, sl)  # two more channels, a held sound
    e.set("amp_s", 1.0, sl)
e.play_by(1, "Keyboard")  # slot 2 stays Conductor (the default)
e.keys(1, kgen="Play")
play(e, 0.1)
e.note_on(69, 100)
L, fr = play(e, 0.3)
ks = [fr[-1].ch[sl].keys for sl in range(3)]
check(ks == [1, 1, 0] and fr[-1].midiKeys == 2 and fr[-1].ch[2].voices == 0, f"two Keyboard channels play the key, the Conductor one not: keys {ks}")
lv = [fr[-1].ch[sl].rms for sl in range(3)]
check(lv[0] > 0.01 and lv[1] > 0.01 and lv[2] < 1e-5, f"each sounds on its own channel (levels {[round(x, 4) for x in lv]})")
e.play_by(1, "Conductor")
L, fr = play(e, 2.0)  # its release (the default patch's, 0.6) rings out
check(fr[-1].ch[1].keys == 0 and fr[-1].ch[1].voices == 0 and fr[-1].ch[0].keys == 1, "slot 2 set to Conductor: its held key ends, slot 1's rings on")
e.set("gen", 0, 0)  # slot 1 removed
L, fr = play(e, 1.0)
check(fr[-1].ch[0].keys == 0 and rms(L[-4800:]) < 1e-4 and fr[-1].midiKeys == 0, "slot 1 removed: its held key ends")
e.note_off(69)
play(e, 0.2)
e.close()

# ---- Played by: Conductor (the default: the keyboard does nothing) or Keyboard (the Conductor's pattern rests)
def play_id(slot):
    return GLOBAL_IDS + SLOT_STRIDE * slot + PLAY_PARAM


e = Engine()
check(e.get_id(play_id(0)) == 0, "Played by defaults to Conductor")
e.close()
e = keyboard(sus=0.0)
pi = info_id(play_id(0))
check(pi is not None and pi.steps == 2, "Played by: Conductor or Keyboard")
check(all(not p.symbol.decode().endswith("_play") for p in INFOS), "... but not a host parameter (the host's list keeps its order)")
e.set("amp_s", 1.0, 0)
e.set("arp_gate", 0.2, 0)
running = (True, 120.0, 0.0)
e.set_id(play_id(0), 1)  # Keyboard
L, fr = play(e, 1.0, running)
check(rms(L) < 1e-5, f"Keyboard: the pattern rests while the clock runs (rms {rms(L):.2e})")
e.note_on(81, 100)
L, fr = play(e, 0.5, (True, 120.0, 2.0))
check(band_level(L, 880) > 0.01 and fr[-1].midiKeys == 1, "Keyboard: the keys play")
e.set_id(play_id(0), 0)  # Conductor: the held key ends, the pattern comes back
L, fr = play(e, 1.0, (True, 120.0, 3.0))
tail = L[-24000:]
check(fr[-1].midiKeys == 0 and band_level(tail, 880) < 0.05 * band_level(tail, 220), "Conductor: the held key is let go")
check(rms(L) > 0.005, f"... and the pattern plays again (rms {rms(L):.4f})")
e.note_on(69, 100)
L, fr = play(e, 0.5, (True, 120.0, 5.0))
check(fr[-1].midiKeys == 0 and band_level(L, 440) < 0.05 * band_level(L, 220), "Conductor: a key does nothing")
e.set_id(play_id(0), 1)
txt = e.save()
check(any(line.split() and line.split()[0] == str(play_id(0)) for line in txt.splitlines()[1:]), "Played by is saved with the patch")
e2 = Engine()
e2.load(txt)
check(e2.get_id(play_id(0)) == 1, "... and loaded back")
e2.close()
e.close()

# ---- a drum channel: a key hits the drum
e = keyboard()
e.set("inst", 1, 0)
play(e, 0.2)
e.note_on(60, 120)
L, fr = play(e, 0.3)
check(any(f.ch[0].hit for f in fr) and rms(L) > 0.005, f"drum: the key is a hit (rms {rms(L):.4f})")
e.close()

# ---- inside a block: a note at sample 300 of a 512-sample block starts there (plus the limiter's look-ahead)
e = keyboard()
e.set("amp_a", 0.0, 0)
lat = e.latency()
e.note_on(69, 127, frame=300)
L, _ = e.render(512 / SR, STOPPED, block=512)
L2, _ = e.render(512 / SR, STOPPED, block=512)
x = np.concatenate([L, L2])
first = int(np.argmax(np.abs(x) > 1e-4))
check(abs(first - (300 + lat)) <= 4, f"note at frame 300: sound from sample {first} (want {300 + lat}, {lat} the look-ahead)")
e.close()

done()
