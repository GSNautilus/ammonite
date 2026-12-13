"""Ammonite Desktop's MIDI input through its CLAP wrapper, as a DAW (or our
standalone host) sends it: by default (every channel Played by the
Conductor) a key plays nothing; with the first channel set to Keyboard in
the plugin's state (as a project restores it), CLAP MIDI events play it
while the transport is stopped, note-off releases it, and the setting comes
back in the state the plugin saves.

    python desktop\\test\\tests\\test_plugin_midi.py"""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from clap_host import ClapHost, VARIANTS, check, clap_path, dominant_hz, done, rms  # noqa: E402

path = clap_path("ammonite")
if not os.path.exists(path):
    print(f"skip: {path} not built (.\\desktop\\desktop.ps1 build)")
    raise SystemExit(0)
_, plugin_id, _ = VARIANTS["ammonite"]
print(f"== {path}")

host = ClapHost(path)
a = host.create(plugin_id)
check(a.activate(48000.0, 512), "activated at 48 kHz")
STOPPED = (False, 120.0, 0.0, 4)

L, _ = a.render(0.3, host=STOPPED)
quiet = rms(L[-4800:])
check(quiet < 1e-4, f"transport stopped, no keys: silence (rms {quiet:.2e})")
a.midi(0x90, 69, 127)
L, _ = a.render(0.4, host=STOPPED)
check(rms(L) < 1e-4, f"by default (Conductor) a key plays nothing (rms {rms(L):.2e})")
a.midi(0x80, 69, 0)
a.render(0.1, host=STOPPED)

# the first channel Played by the Keyboard: the value in the plugin's "routes" state (not a host parameter)
PLAY_ID = 64 + 93
ok, state = a.save()
chunk = b"routes\x00ammonite-desktop 4\n"
check(ok and chunk in state, "the plugin's state holds the routes chunk")
check(a.load(state.replace(chunk, chunk + b"%d 1\n" % PLAY_ID)), "state with channel 1 Played by Keyboard loads")
ok, back = a.save()
check(b"\n%d 1\n" % PLAY_ID in back, "... and the plugin saves it again")

a.midi(0x90, 69, 127)  # A4
L, _ = a.render(0.6, host=STOPPED)
tail = L[-12000:]
f0 = dominant_hz(tail, 48000)
k = round(f0 / 440.0)
check(rms(tail) > 0.01, f"a MIDI note-on plays (rms {rms(tail):.4f})")
check(k >= 1 and abs(f0 - 440.0 * k) < 3 * k, f"at A4: the strongest partial {f0:.1f} Hz = {k} x 440")

a.midi(0x80, 69, 0)
L, _ = a.render(3.0, host=STOPPED)
end = rms(L[-4800:])
check(end < 0.01 * rms(tail), f"note-off: it releases (rms {end:.2e}, from {rms(tail):.4f})")

a.destroy()
host.deinit()
done()
