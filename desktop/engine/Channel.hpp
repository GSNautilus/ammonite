/** One channel slot: generator -> instrument -> DRIVE -> pan -> CHORUS ->
 *  DELAY -> level / mute, plus what the telemetry needs (envelope, notes, a
 *  phase-aligned wave window, hits). Render runs the generator and the
 *  voices (mono); Mix runs the strip (stereo from the pan on, Fx.hpp).
 *
 *  Generators: Arp, Chord, Bass, Rhythm. Each turns the step that begins
 *  in a block into note events; the channel schedules them on its voices,
 *  carrying events that fall past the block (a strum, a ratchet, a roll)
 *  into the next. Instruments: the synth voice, kPoly of them (Arp, Bass
 *  and Rhythm play the first, a chord one voice per note), or the drum
 *  voice (every event retriggers it).
 *
 *  The telemetry also carries the notes of the pattern playing (stepNote),
 *  foreseen from the generator's settings and the chords to come, worked out
 *  again when a step begins or something they depend on changes; a note the
 *  Free dice pick cannot be foreseen, so such a step shows the note it last
 *  played.
 *
 *  Mute is a mixer mute: a gain that takes the output to 0 in kMuteSec and
 *  back, while the generator and the voices keep running (the pattern keeps
 *  its place, a tail is cut, not left to ring).
 *
 *  Live notes (a MIDI keyboard, Live()): voices of their own beside the
 *  generator's, kPoly of them, on the channel's sound; a note rings while its
 *  key is down (or the sustain pedal holds it), at its velocity, whether the
 *  transport runs or not, and the pattern plays on beside it. A drum channel
 *  hits its drum, pitched by the key (middle C: as tuned). */
#pragma once

#include "Arp.hpp"
#include "Bass.hpp"
#include "Chord.hpp"
#include "Conductor.hpp"
#include "DrumVoice.hpp"
#include "Dsp.hpp"
#include "Fx.hpp"
#include "KeyArp.hpp"
#include "Params.hpp"
#include "Rhythm.hpp"
#include "Steps.hpp"
#include "SynthVoice.hpp"
#include "api.h"

#include <cmath>
#include <algorithm>
#include <cstring>

namespace ammo {

enum GenType
{
    kGenOff = 0,
    kGenArp,
    kGenChord,
    kGenBass,
    kGenRhythm
};

enum InstType
{
    kInstSynth = 0,
    kInstDrum
};

struct ChannelParams
{
    int         gen = kGenOff, inst = 0;
    int          play   = kPlayConductor; // who plays it (Params.hpp PlayBy)
    int          keyGen = kKeyArp;        // Keyboard mode's generator (KeyGen)
    bool         latch  = false;          // Keyboard: the last keys go on after they are let go
    KeyArpParams ka;                      // the Keyboard Arp's settings (its own, not the Conductor arp's)
    float       level = 0.7f, pan = 0.f;
    bool        mute = false, show = true;
    ArpParams   arp; // the arp's, and the step grid every generator reads (division, length, density, gate, vary, ratchet, degree, octave)
    ChordParams chord;
    int          bassPattern = kBassRoot;
    RhythmParams rhythm;
    VoiceParams  voice;
    DrumParams   drum;
    FxParams     fx; // the inserts
};

static_assert(kStepNotes == AMMO_STEPS, "the telemetry holds a whole pattern");
static_assert(kNumKeyOrders == 11, "Params.hpp's Keys order names, one per KeyOrder");

/** A key event for a channel's live voices, at a sample offset in the block it arrives in. */
enum LiveType
{
    kLiveOn = 0,
    kLiveOff,
    kLivePedal, // the sustain pedal: down when vel >= 0.5
    kLiveAllOff // every live note released, the pedal up
};
struct LiveEvent
{
    int   at   = 0;
    int   type = kLiveOn;
    int   note = 60;
    float vel  = 1.f; // 0..1
};

class Channel
{
  public:
    static constexpr int kHist = 8192; // > one period of MIDI 24 (32.7 Hz) at 192 kHz (5870)

    void Init(float sampleRate, int index)
    {
        sr_    = sampleRate;
        index_ = index;
        for(int v = 0; v < kPoly; v++)
            voices_[v].Init(sampleRate, 0x1234567u + 7919u * (uint32_t)index + 104723u * (uint32_t)v);
        for(int v = 0; v < kPoly; v++)
        {
            live_[v].Init(sampleRate, 0x7654321u + 7919u * (uint32_t)index + 104723u * (uint32_t)v);
            lv_[v] = LiveVoice();
        }
        nLiveIn_ = 0;
        pedal_   = false;
        ClearKeys();
        keyArp_.Init(0x6B657973u + 104729u * (uint32_t)index);
        wasKArp_    = false;
        pressCount_ = 0;
        liveAge_ = 0;
        waveV_   = -1;
        arp_.Init(0xA5A5A5A5u + 104729u * (uint32_t)index);
        chord_.Init(sampleRate, 0xC3C3C3C3u + 104729u * (uint32_t)index);
        bass_.Init(0x5A5A5A5Au + 104729u * (uint32_t)index);
        rhythm_.Init(0x3C3C3C3Cu + 104729u * (uint32_t)index);
        drum_.Init(sampleRate, 0xD2D2D2D2u + 7919u * (uint32_t)index);
        lastInst_ = kInstSynth;
        level_.SetTime(0.02f, sampleRate, 1);
        pan_.SetTime(0.02f, sampleRate, 1);
        level_.Set(0.7f);
        pan_.Set(0.f);
        muteGain_ = 1.f;
        muteStep_ = 1.f / (kMuteSec * sampleRate);
        std::memset(hist_, 0, sizeof hist_);
        histPos_ = wrapPos_ = 0;
        wasOn_   = false;
        wasPlaying_ = true;
        lastGen_ = kGenOff;
        fresh_   = true;
        hitSeed_ = 0;
        noteSig_  = 0;
        std::memset(notes_, kStepRest, sizeof notes_);
        std::memset(played_, kStepUnknown, sizeof played_);
        nPending_ = 0;
        used_     = 1;
        std::memset(mono_, 0, sizeof mono_);
        drive_.Init(sampleRate);
        chorus_.Init(sampleRate);
        delay_.Init(sampleRate);
        silent_ = false;
        quiet_  = 0;
        ducker_.Init(sampleRate);
        duckAmt_.SetTime(0.02f, sampleRate, 1);
        revSend_.SetTime(0.02f, sampleRate, 1);
        duckAmt_.Set(0.f);
        revSend_.Set(0.f);
        wantEnv_ = false;
        std::memset(env_, 0, sizeof env_);
    }

    /** Smoothed-parameter targets come in already resolved per block. */
    void SetParams(const ChannelParams& p)
    {
        p_ = p;
        if(fresh_)
        {
            // the first block after Init: start on the values, no ramp from the table defaults
            level_.Set(p.level);
            pan_.Set(p.pan);
            muteGain_ = p.mute ? 0.f : 1.f;
            revSend_.Set(p.fx.revSend);
            fresh_    = false;
        }
        level_.Target(p.level);
        pan_.Target(p.pan);
        for(int v = 0; v < kPoly; v++)
            voices_[v].SetParams(p.voice);
        for(int v = 0; v < kPoly; v++)
            live_[v].SetParams(p.voice);
        drum_.SetParams(p.drum);
    }

    /** Playing: a generator is on (muted or not). */
    bool Active() const { return p_.gen != kGenOff; }

    /** Key events for the live voices, played in the next Render (in time order; offsets in that block). */
    void Live(const LiveEvent* e, int n)
    {
        for(int i = 0; i < n && nLiveIn_ < kMaxLiveIn; i++)
            liveIn_[nLiveIn_++] = e[i];
    }
    /** Every live note released (the keyboard moved to another channel). */
    void LiveAllOff()
    {
        LiveEvent e;
        e.type = kLiveAllOff;
        if(nLiveIn_ < kMaxLiveIn)
            liveIn_[nLiveIn_++] = e;
        else
            liveIn_[kMaxLiveIn - 1] = e;
    }
    /** The keyboard's notes the channel holds: its live voices' keys (down, or kept by the pedal), or (the
     *  Keyboard Arp) the keys it plays, latched ones too. */
    int  LiveHeld() const { return KeyArpOn() ? nKeys_ : VoicesHeld(); }
    bool KeyArpOn() const { return p_.play == kPlayKeyboard && p_.keyGen == kKeyArp && Active(); }
    int VoicesHeld() const
    {
        int k = 0;
        for(int v = 0; v < kPoly; v++)
            k += lv_[v].down || lv_[v].sus;
        return k;
    }

    /** Another channel ducks from this one: Render also keeps the amp
     *  envelope per sample (Env()). */
    void SetWantEnv(bool want) { wantEnv_ = want; }
    const float* Env() const { return env_; }

    /** The generator and the instrument: this block's mono voice output
     *  (mono_), the amp envelope when wanted (env_: the loudest voice's, 0
     *  while muted), and the telemetry that comes from them. */
    void Render(const Conductor& cond, int n, AmmoChannelFrame& tf)
    {
        silent_ = false;
        RenderVoices(cond, n, tf);
        if(wantEnv_ && (silent_ || p_.mute))
            std::memset(env_, 0, sizeof(float) * (size_t)n); // a muted source ducks nothing
    }

  private:
    void RenderVoices(const Conductor& cond, int n, AmmoChannelFrame& tf)
    {
        const bool on = Active();
        if(on && (!wasOn_ || p_.gen != lastGen_))
        {
            std::memset(played_, kStepUnknown, sizeof played_); // another pattern: nothing has played in it
            arp_.Rearm();
            chord_.Rearm();
            bass_.Rearm();
            rhythm_.Rearm();
            if(wasOn_)
                Release(0); // a new generator: the old one's notes end
        }
        wasOn_   = on;
        lastGen_ = p_.gen;
        // Keyboard mode: Play takes the keys onto the live voices, the Keyboard Arp (KeyArp) turns them into its
        // pattern; anything else lets go of what the keyboard held
        const bool kbd  = p_.play == kPlayKeyboard && on;
        const bool kArp = kbd && p_.keyGen == kKeyArp;
        if(!(kbd && p_.keyGen == kKeyPlay) && VoicesHeld() > 0)
            ReleaseLiveKeys();
        if(!kArp && wasKArp_)
            StopKeyArp();
        wasKArp_ = kArp;
        // the transport: stopped, the notes end (their releases and the effects ring out) and no new ones start;
        // Play arms the generators as when switched on (an arp waits for its next step, a held chord comes in).
        // Keyboard mode: the Conductor's generator rests
        const bool play = cond.clock().playing && p_.play == kPlayConductor;
        if(play != wasPlaying_)
        {
            if(play)
            {
                arp_.Rearm();
                chord_.Rearm();
                bass_.Rearm();
                rhythm_.Rearm();
            }
            else
                Release(0);
            wasPlaying_ = play;
        }
        const bool drum = p_.inst == kInstDrum;
        if(drum != (lastInst_ == kInstDrum))
        {
            Release(0); // a new instrument: the synth's notes end (the drum just rings out)
            for(int v = 0; v < kPoly; v++)
                if(live_[v].Active())
                    live_[v].NoteOff();
        }
        lastInst_ = p_.inst;

        tf.active = on ? 1 : 0;
        tf.muted  = p_.mute ? 1 : 0;
        tf.gen    = p_.gen;
        tf.hit    = 0;
        StepInfo(tf);
        if(!on)
        {
            noteSig_ = 0;
            std::memset(notes_, kStepRest, sizeof notes_);
            std::memset(played_, kStepUnknown, sizeof played_);
            std::memcpy(tf.stepNote, notes_, sizeof notes_);
            Release(0);
            if(!AnyActive() && nLiveIn_ == 0)
            {
                // nothing sounds: the voices are skipped; the effects may still ring (Mix)
                tf.env = tf.rms = tf.peak = 0.f;
                tf.note       = drum ? lastDrumNote_ : voices_[0].Note();
                tf.pitchClass = ((int)std::lround(tf.note) % 12 + 12) % 12;
                tf.voices     = 0;
                std::memset(tf.wave, 0, sizeof tf.wave);
                std::memset(mono_, 0, sizeof(float) * (size_t)n);
                silent_ = true;
                return;
            }
        }

        // the generator: this block's events, after the ones carried over
        NoteEvent ev[kMaxEvents];
        int       ne = 0;
        for(int i = 0; i < nPending_; i++)
            ev[ne++] = pending_[i];
        nPending_ = 0;
        if(on)
        {
            Harmony           scratch = cond.harmony();
            const StepContext cx      = cond.stepContext(&scratch);
            const int         ne0     = ne; // the generator's own events from here
            switch(play ? p_.gen : kGenOff)
            {
                case kGenArp:
                    if(p_.arp.mode != kArpOff)
                    {
                        ArpEvent a;
                        if(arp_.Step(cond.clock(), p_.arp, cx, scratch, a))
                            for(int j = 0; j < a.ratchets && ne < kMaxEvents; j++)
                                ev[ne++] = NoteEvent{a.at + j * (a.gap > 0 ? a.gap : 1), 0, a.note, a.gate};
                    }
                    used_ = 1;
                    break;
                case kGenChord:
                {
                    NoteEvent c[kPoly];
                    const int k = chord_.Step(cond.clock(), p_.arp, p_.chord, cx, scratch, c);
                    for(int j = 0; j < k && ne < kMaxEvents; j++)
                        ev[ne++] = c[j];
                    if(p_.chord.rhythm == kChordArp)
                        used_ = p_.chord.letRing ? ChordGen::Notes(p_.chord) : 1; // a rung chord as loud as a held one
                    else if(k > 0)
                    {
                        // fewer notes than the last chord: the extra voices end where the new chord starts
                        for(int v = k; v < kPoly && ne < kMaxEvents; v++)
                            ev[ne++] = NoteEvent{c[0].at, v, -1.f, 0};
                        used_ = k;
                    }
                    break;
                }
                case kGenBass:
                {
                    NoteEvent b[4];
                    const int k = bass_.Step(cond.clock(), p_.arp, p_.bassPattern, cx, scratch, b);
                    for(int j = 0; j < k && ne < kMaxEvents; j++)
                        ev[ne++] = b[j];
                    used_ = 1;
                    break;
                }
                case kGenRhythm:
                {
                    NoteEvent r[4];
                    const int k = rhythm_.Step(cond.clock(), p_.arp, p_.rhythm, cx, scratch, r);
                    for(int j = 0; j < k && ne < kMaxEvents; j++)
                        ev[ne++] = r[j];
                    used_ = 1;
                    break;
                }
                default: break;
            }
            if(drum)
                used_ = 1; // one drum voice, whatever plays it
            StepInfo(tf);
            if(ne > ne0 && ev[ne0].note >= 0.f && tf.step >= 0 && tf.step < kStepNotes)
            {
                played_[tf.step] = StepNote(ev[ne0].note); // a step's note as it played (a chord: its lowest)
                noteSig_         = 0;                      // into stepNote where it was not foreseen
            }
            PatternNotes(cond, cx);
        }
        std::memcpy(tf.stepNote, notes_, sizeof notes_);
        // events past this block wait for the next
        int now = 0;
        for(int i = 0; i < ne; i++)
        {
            if(ev[i].at >= n)
            {
                if(nPending_ < kMaxEvents)
                {
                    pending_[nPending_]    = ev[i];
                    pending_[nPending_].at -= n;
                    nPending_++;
                }
            }
            else
                ev[now++] = ev[i];
        }
        ne = now;

        // the keys played in this block: onto the live voices (a drum: its hits, with the generator's)
        LiveAct acts[kMaxLiveIn];
        const int na = kArp ? KeyArpActs(cond, n, acts, tf) : ScheduleLive(acts);
        if(drum)
            for(int a = 0; a < na && ne < kMaxEvents; a++)
                if(acts[a].on)
                    ev[ne++] = NoteEvent{acts[a].at, 0, acts[a].note, 1, acts[a].vel};

        // the drum takes every event, in time order (it runs every sample, sounding or not)
        if(drum)
        {
            int i = 0;
            for(;;)
            {
                int next = -1;
                for(int e = 0; e < ne; e++)
                    if(ev[e].voice >= 0 && ev[e].note >= 0.f && (next < 0 || ev[e].at < ev[next].at))
                        next = e;
                if(next < 0)
                    break;
                if(ev[next].at > i)
                {
                    drum_.Process(drumOut_ + i, ev[next].at - i, wantEnv_ ? drumEnv_ + i : nullptr);
                    i = ev[next].at;
                }
                drum_.Hit(ev[next].note, ev[next].vel);
                lastDrumNote_ = ev[next].note;
                tf.hit        = 1;
                hitSeed_      = hitSeed_ * 1664525u + 1013904223u;
                ev[next].voice = -1;
            }
            if(i < n)
                drum_.Process(drumOut_ + i, n - i, wantEnv_ ? drumEnv_ + i : nullptr);
            ne = 0; // the synth voices get none
        }

        // the synth voices, each split at its own events; the first writes, the others add
        for(int v = 0; v < kPoly; v++)
        {
            bool mine = false;
            for(int i = 0; i < ne && !mine; i++)
                mine = ev[i].voice == v;
            // a chord's voices run all the time, so a voice's phase never depends on where blocks
            // begin; other generators only use the first, and the rest only to finish a release
            if(v > 0 && p_.gen != kGenChord && !mine && !voices_[v].Active())
                continue;
            float* dst = v == 0 ? mono_ : tmp_;
            float* den = !wantEnv_ ? nullptr : (v == 0 ? env_ : envTmp_);
            int    i   = 0;
            for(int at = 0; at < n && mine;)
            {
                // this voice's next event at or after `at`
                int next = -1;
                for(int e = 0; e < ne; e++)
                    if(ev[e].voice == v && ev[e].at >= at && (next < 0 || ev[e].at < ev[next].at))
                        next = e;
                if(next < 0)
                    break;
                if(ev[next].at > i)
                {
                    voices_[v].Process(dst + i, ev[next].at - i, den ? den + i : nullptr);
                    i = ev[next].at;
                }
                if(ev[next].note < 0.f)
                    voices_[v].NoteOff();
                else
                {
                    voices_[v].NoteOn(ev[next].note, ev[next].gate);
                    tf.hit   = 1;
                    hitSeed_ = hitSeed_ * 1664525u + 1013904223u;
                }
                ev[next].voice = -1; // done
                at             = i;
            }
            if(i < n)
                voices_[v].Process(dst + i, n - i, den ? den + i : nullptr);
            if(v > 0)
            {
                for(int k = 0; k < n; k++)
                    mono_[k] += tmp_[k];
                if(den)
                    for(int k = 0; k < n; k++)
                        env_[k] = std::fmax(env_[k], envTmp_[k]);
            }
        }
        if(drum)
        {
            for(int k = 0; k < n; k++)
                mono_[k] += drumOut_[k];
            if(wantEnv_)
                std::memcpy(env_, drumEnv_, sizeof(float) * (size_t)n);
        }
        if(used_ > 1)
        {
            const float g = 1.f / std::sqrt((float)used_); // a chord as loud as one note, roughly
            for(int k = 0; k < n; k++)
                mono_[k] *= g;
        }
        if(!drum)
            RenderLive(acts, na, n, tf);

        // the voices' telemetry
        float env = voices_[0].Level();
        int   nv  = 0;
        for(int v = 0; v < kPoly; v++)
            if(voices_[v].Active() || v == 0)
            {
                if(v > 0 && voices_[v].Level() > env)
                    env = voices_[v].Level();
                if(voices_[v].Active() && nv < AMMO_POLY)
                    tf.voiceNote[nv++] = voices_[v].Target();
            }
        // the wave window and the note shown: the generator's first voice, or while it is silent the live note
        // played last (still sounding)
        waveV_ = -1;
        if(!drum)
        {
            unsigned newest = 0;
            for(int v = 0; v < kPoly; v++)
                if(live_[v].Active())
                {
                    if(live_[v].Level() > env)
                        env = live_[v].Level();
                    if(nv < AMMO_POLY)
                        tf.voiceNote[nv++] = live_[v].Target();
                    if(!voices_[0].Active() && lv_[v].age >= newest)
                    {
                        newest = lv_[v].age;
                        waveV_ = v;
                    }
                }
        }
        if(drum)
        {
            env = drum_.Level();
            nv  = drum_.Active() ? 1 : 0;
            tf.voiceNote[0] = lastDrumNote_;
        }
        tf.voices     = nv;
        tf.env        = env;
        tf.note       = drum ? lastDrumNote_ : waveV_ >= 0 ? live_[waveV_].Target() : voices_[0].Target();
        tf.pitchClass = ((int)std::lround(tf.note) % 12 + 12) % 12;
        tf.hitSeed    = hitSeed_;
    }

  public:
    /** The channel strip on Render's output: DRIVE -> pan -> CHORUS -> DELAY
     *  -> level, duck and mute, added into outL / outR, and the REVERB SEND
     *  from there into sendL / sendR; the history and the level telemetry.
     *  `duckEnv`: the DUCK source's amp envelope this block (Render of that
     *  channel), or null. A channel with nothing sounding is skipped once
     *  its effects have rung out. */
    void Mix(const Conductor& cond, float* outL, float* outR, float* sendL, float* sendR, int n, const float* duckEnv,
             AmmoChannelFrame& tf)
    {
        tf.duck = 0.f;
        if(silent_ && !Ringing())
        {
            tf.rms = tf.peak = 0.f;
            return;
        }
        const FxParams& fx = p_.fx;

        // level and pan, per sample; the history (the instrument's own wave, at the channel's level, before the
        // effects smear it and before the mute: a muted channel still shows its wave)
        for(int k = 0; k < n; k++)
        {
            const float lv = level_.Next();
            gain_[k]       = lv * lv; // audio taper
            panA_[k]       = (pan_.Next() + 1.f) * 0.25f * kPi;
        }
        if(!silent_)
            for(int k = 0; k < n; k++)
            {
                hist_[histPos_] = mono_[k] * gain_[k];
                histPos_        = (histPos_ + 1) & (kHist - 1);
            }

        drive_.Process(mono_, n, fx.drive, fx.tone);
        for(int k = 0; k < n; k++)
        {
            L_[k] = mono_[k] * std::cos(panA_[k]);
            R_[k] = mono_[k] * std::sin(panA_[k]);
        }
        chorus_.Process(L_, R_, n, fx.chorusOn, fx.chorusMode, fx.chorusRate, fx.chorusDepth, fx.chorusMix);
        const double bps = cond.clock().bps;
        delay_.Process(L_, R_, n, bps > 0.0 ? kDelayDivBeats[fx.delayDiv] / bps : 1.0, fx.delayFb, fx.delayDamp,
                       fx.delayPingPong, fx.delayMix);

        // level, duck, mute, out, send; how long the effects have been quiet (before the level), for Ringing()
        double      sumSq = 0.0;
        float       pk2 = 0.f, fxPk = 0.f, dkMax = 0.f;
        const float muteTo = p_.mute ? 0.f : 1.f;
        duckAmt_.Target(duckEnv ? fx.duckAmt : 0.f);
        revSend_.Target(fx.revSend);
        const bool ducking = duckEnv || ducker_.d > 1e-6f || !duckAmt_.Settled();
        const bool sending = fx.revSend > 0.f || revSend_.value > 0.f;
        for(int k = 0; k < n; k++)
        {
            if(muteGain_ != muteTo)
                muteGain_ = muteTo > muteGain_ ? std::fmin(muteTo, muteGain_ + muteStep_) : std::fmax(muteTo, muteGain_ - muteStep_);
            float g = gain_[k] * muteGain_;
            if(ducking)
            {
                const float dk = duckAmt_.Next() * std::fmin(1.f, ducker_.Next(duckEnv ? duckEnv[k] : 0.f));
                g *= 1.f - dk;
                if(dk > dkMax)
                    dkMax = dk;
            }
            const float l = L_[k] * g, r = R_[k] * g;
            outL[k] += l;
            outR[k] += r;
            if(sending)
            {
                const float s = revSend_.Next();
                if(s < 1e-6f && fx.revSend <= 0.f)
                    revSend_.value = 0.f;
                sendL[k] += l * s;
                sendR[k] += r * s;
            }
            const float e2 = l * l + r * r; // the mono level the pan law keeps
            sumSq += (double)e2;
            if(e2 > pk2)
                pk2 = e2;
            const float a = std::fmax(std::fabs(L_[k]), std::fabs(R_[k]));
            if(a > fxPk)
                fxPk = a;
        }
        quiet_ = silent_ && fxPk < 1e-6f ? quiet_ + n : 0;

        tf.rms  = (float)std::sqrt(sumSq / (n > 0 ? n : 1));
        tf.peak = std::sqrt(pk2);
        tf.duck = dkMax;
        if(silent_)
            return;
        // one period of the output ending at the most recent cycle start of
        // the first voice (the voice and the history count the same samples,
        // so its sample number is a history index)
        const bool drum   = p_.inst == kInstDrum;
        const bool live   = !drum && waveV_ >= 0;
        const int  period = (int)(drum ? drum_.PeriodSamples() : live ? live_[waveV_].PeriodSamples() : voices_[0].PeriodSamples());
        // a live voice counts only the samples it ran: liveBase_ maps its count onto the first voice's
        const uint32_t wrap = drum ? drum_.LastWrapSample()
                                   : live ? live_[waveV_].LastWrapSample() + lv_[waveV_].base : voices_[0].LastWrapSample();
        wrapPos_            = (int)(wrap & (uint32_t)(kHist - 1));
        for(int k = 0; k < AMMO_WAVE_LEN; k++)
        {
            const int idx = (wrapPos_ - period + (period * k) / AMMO_WAVE_LEN + kHist) & (kHist - 1);
            tf.wave[k]    = hist_[idx];
        }
    }

  private:
    static constexpr int   kMaxBlock  = 4096;
    static constexpr int   kMaxEvents = 32;
    static constexpr int   kMaxLiveIn = 64;
    static constexpr float kMuteSec   = 0.01f;

    /** A live voice's key: its note, down, held by the pedal; when it was taken (the oldest goes first). */
    struct LiveVoice
    {
        int      note = -1;
        bool     down = false, sus = false, busy = false;
        unsigned age  = 0;
        float    gain = 1.f;  // from its velocity
        uint32_t base = 0;    // the first voice's sample count minus its own (the wave window)
    };
    /** What a key does to a live voice, at an offset in the block. */
    struct LiveAct
    {
        int   at    = 0;
        int   voice = 0;
        bool  on    = false;
        float note  = 60.f, vel = 1.f;
    };

    /** The inserts still sound after the voices stopped: an engaged effect
     *  has not yet been quiet for longer than it can hold a sound. */
    bool Ringing() const
    {
        if(!drive_.Engaged() && !chorus_.Engaged() && !delay_.Engaged())
            return false;
        const int span = Drive::kLatency + 64 + (chorus_.Engaged() ? chorus_.Span() : 0) +
                         (delay_.Engaged() ? (int)delay_.Samples() + 4 : 0);
        return quiet_ <= span;
    }

    void StepInfo(AmmoChannelFrame& tf) const
    {
        switch(p_.gen)
        {
            case kGenChord:
                tf.step   = chord_.StepPos();
                tf.length = chord_.StepLen();
                break;
            case kGenBass:
                tf.step   = bass_.StepPos();
                tf.length = bass_.StepLen();
                break;
            case kGenRhythm:
                tf.step   = rhythm_.StepPos();
                tf.length = rhythm_.StepLen();
                break;
            default:
                tf.step   = arp_.StepPos();
                tf.length = arp_.StepLen();
                break;
        }
    }
    /** The notes of the pattern playing into notes_ (the generator's Predict), when a step has begun or anything
     *  they depend on changed since the last time: a signature of all of it. */
    void PatternNotes(const Conductor& cond, const StepContext& cx)
    {
        long long k   = 0;
        bool      any = false;
        switch(p_.gen)
        {
            case kGenArp: any = arp_.LastStep(k); break;
            case kGenChord: any = chord_.LastStep(k); break;
            case kGenBass: any = bass_.LastStep(k); break;
            case kGenRhythm: any = rhythm_.LastStep(k); break;
            default: break;
        }
        const ArpParams& a     = p_.arp;
        const double     swing = cond.clock().swing;
        uint32_t         h     = 2166136261u; // FNV-1a
        const auto       mix   = [&h](uint32_t x) {
            for(int b = 0; b < 4; b++, x >>= 8)
                h = (h ^ (x & 0xFFu)) * 16777619u;
        };
        float vary = a.vary > 0.f ? 1.f : 0.f; // only whether it varies: the note is then unknown, or seeded
        if(a.seed > 0)
            vary = a.vary;
        const int ints[] = {any ? 1 : 0, (int)k, (int)(k >> 32), p_.gen, a.mode, a.pool, a.range, a.div, a.length,
                            a.degree, a.octave, a.rotate, a.shift, a.count, a.seed, p_.chord.notes, p_.chord.voicing,
                            p_.chord.rhythm, p_.chord.smooth ? 1 : 0, p_.bassPattern, p_.rhythm.pitch, cx.key, cx.tonic,
                            cx.change, cx.manualChord, cx.restart, cx.masterOctave, cx.prog.n, p_.play, nKeys_};
        for(int x : ints)
            mix((uint32_t)x);
        for(int i = 0; i < cx.prog.n; i++)
            mix((uint32_t)cx.prog.deg[i]);
        uint32_t fb;
        const float fs[] = {a.density, vary, a.seed > 0 ? p_.rhythm.chance : 1.f, (float)swing};
        for(float f : fs)
        {
            std::memcpy(&fb, &f, 4);
            mix(fb);
        }
        h |= 1u; // never 0: 0 is "not worked out"
        if(h == noteSig_)
            return;
        noteSig_ = h;
        std::memset(notes_, kStepRest, sizeof notes_);
        if(!any)
            return;
        Harmony scratch = cond.harmony();
        switch(p_.gen)
        {
            case kGenArp:
                if(a.mode != kArpOff)
                    arp_.Predict(swing, a, cx, scratch, notes_);
                break;
            case kGenChord: chord_.Predict(swing, a, p_.chord, cx, scratch, notes_); break;
            case kGenBass: bass_.Predict(swing, a, p_.bassPattern, cx, scratch, notes_); break;
            case kGenRhythm: rhythm_.Predict(swing, a, p_.rhythm, cx, scratch, notes_); break;
            default: break;
        }
        for(int i = 0; i < kStepNotes; i++)
            if(notes_[i] == kStepUnknown)
                notes_[i] = played_[i]; // not foreseen: what it last played (kStepUnknown until it has)
    }

    /** Release voices from `from` up (and drop their pending notes). */
    void Release(int from)
    {
        for(int v = from; v < kPoly; v++)
            if(voices_[v].Active())
                voices_[v].NoteOff();
        int k = 0;
        for(int i = 0; i < nPending_; i++)
            if(pending_[i].voice < from)
                pending_[k++] = pending_[i];
        nPending_ = k;
    }
    bool AnyActive() const
    {
        if(p_.inst == kInstDrum && drum_.Active())
            return true;
        for(int v = 0; v < kPoly; v++)
            if(voices_[v].Active() || live_[v].Active())
                return true;
        return false;
    }

    /** What the keys do to the live voices in this block, in time order: the held state follows at once, each
     *  note-on gets a voice (the one on that note, else a free one, else the oldest released, else the oldest
     *  held), and the voice actions come back for RenderLive (or a drum's hits). */
    int ScheduleLive(LiveAct* acts)
    {
        int na = 0;
        for(int i = 0; i < nLiveIn_; i++)
        {
            const LiveEvent& e = liveIn_[i];
            switch(p_.play == kPlayConductor ? (int)kLiveAllOff : e.type)
            {
                case kLiveOn:
                {
                    int pick = -1;
                    for(int v = 0; v < kPoly && pick < 0; v++)
                        if(lv_[v].note == e.note && (lv_[v].down || lv_[v].sus || live_[v].Active()))
                            pick = v;
                    for(int v = 0; v < kPoly && pick < 0; v++)
                        if(!lv_[v].down && !lv_[v].sus && !live_[v].Active() && !lv_[v].busy)
                            pick = v;
                    for(int pass = 0; pass < 2 && pick < 0; pass++) // the oldest released, then the oldest held
                        for(int v = 0; v < kPoly; v++)
                            if((pass == 1 || (!lv_[v].down && !lv_[v].sus)) && (pick < 0 || lv_[v].age < lv_[pick].age))
                                pick = v;
                    LiveVoice& l = lv_[pick];
                    l.note       = e.note;
                    l.down       = true;
                    l.sus        = false;
                    l.busy       = true; // taken in this block (it may not sound until its offset)
                    l.age        = ++liveAge_;
                    acts[na++]   = LiveAct{e.at, pick, true, (float)e.note, e.vel};
                    break;
                }
                case kLiveOff:
                    for(int v = 0; v < kPoly; v++)
                        if(lv_[v].note == e.note && lv_[v].down)
                        {
                            lv_[v].down = false;
                            if(pedal_)
                                lv_[v].sus = true;
                            else
                                acts[na++] = LiveAct{e.at, v, false, 0.f, 0.f};
                        }
                    break;
                case kLivePedal:
                    pedal_ = e.vel >= 0.5f;
                    if(!pedal_)
                        for(int v = 0; v < kPoly; v++)
                            if(lv_[v].sus)
                            {
                                lv_[v].sus = false;
                                acts[na++] = LiveAct{e.at, v, false, 0.f, 0.f};
                            }
                    break;
                default: // all off
                    pedal_ = false;
                    for(int v = 0; v < kPoly; v++)
                        if(lv_[v].down || lv_[v].sus || live_[v].Active())
                        {
                            lv_[v].down = lv_[v].sus = false;
                            acts[na++] = LiveAct{e.at, v, false, 0.f, 0.f};
                        }
                    break;
            }
            if(na > kMaxLiveIn - kPoly) // room left for an all-off's releases
                break;
        }
        nLiveIn_ = 0;
        for(int v = 0; v < kPoly; v++)
            lv_[v].busy = false;
        return na;
    }

    /** The Keyboard Arp: a key event into the keys held (down, kept by the pedal, latched), with its velocity
     *  and when it was pressed. LATCH: the first key after all were let go starts a new set (returns true). */
    bool KeyEvent(const LiveEvent& e)
    {
        bool newSet = false;
        const int m = e.note & 127;
        switch(e.type)
        {
            case kLiveOn:
            {
                bool any = false;
                for(int k = 0; k < 128 && !any; k++)
                    any = kDown_[k];
                if(p_.latch && !any)
                {
                    newSet = true;
                    std::memset(kLatch_, 0, sizeof kLatch_);
                }
                kDown_[m]  = true;
                kSus_[m]   = false;
                kLatch_[m] = true;
                kVel_[m]   = e.vel;
                kOrd_[m]   = ++pressCount_;
                break;
            }
            case kLiveOff:
                if(kDown_[m])
                {
                    kDown_[m] = false;
                    if(pedal_)
                        kSus_[m] = true;
                }
                break;
            case kLivePedal:
                pedal_ = e.vel >= 0.5f;
                if(!pedal_)
                    std::memset(kSus_, 0, sizeof kSus_);
                break;
            default: ClearKeys(); break;
        }
        return newSet;
    }
    void ClearKeys()
    {
        std::memset(kDown_, 0, sizeof kDown_);
        std::memset(kSus_, 0, sizeof kSus_);
        std::memset(kLatch_, 0, sizeof kLatch_);
        nKeys_ = 0;
    }
    /** The Keyboard Arp: this block's key events into the keys held, then its notes as live-voice actions (time
     *  order); the step position and the cycle's notes into the telemetry. */
    int KeyArpActs(const Conductor& cond, int n, LiveAct* acts, AmmoChannelFrame& tf)
    {
        int    start = -1, nAdd = 0;
        bool   newSet = false;
        KeyHit added[16];
        for(int i = 0; i < nLiveIn_; i++)
        {
            const LiveEvent& e      = liveIn_[i];
            const bool       before = HeldCount() > 0;
            newSet                  = KeyEvent(e) || newSet;
            if(!before && HeldCount() > 0 && start < 0)
                start = e.at; // the first key after none: the arp starts here
            else if(before && start < 0 && e.type == kLiveOn && nAdd < 16)
                added[nAdd++] = KeyHit{e.at, 0, true, (float)e.note, e.vel};
        }
        nLiveIn_ = 0;
        KeysNow();
        KeyHit    hits[KeyArp::kMaxHits];
        const int nh = keyArp_.Process(n, cond.clock().bpm, (double)sr_, cond.clock().swing, p_.ka, asc_, pressed_, nKeys_,
                                       start, added, nAdd, newSet && start < 0, hits);
        int na = 0;
        for(int i = 0; i < nh && na < kMaxLiveIn; i++)
            acts[na++] = LiveAct{hits[i].at, hits[i].voice, hits[i].on, hits[i].note, hits[i].vel};
        tf.step   = keyArp_.StepPos();
        tf.length = p_.ka.length < 1 ? 1 : (p_.ka.length > 16 ? 16 : p_.ka.length);
        keyArp_.Predict(p_.ka, asc_, pressed_, nKeys_, tf.stepNote);
        return na;
    }
    /** Keys held now: down or kept by the pedal, or (LATCH) latched. */
    int HeldCount() const
    {
        int k = 0;
        for(int m = 0; m < 128; m++)
            k += p_.latch ? (kLatch_[m] || kDown_[m] || kSus_[m]) : (kDown_[m] || kSus_[m]);
        return k;
    }
    /** The keys the arp plays now (the lowest kKeysMax): latched, or held; ascending, and in the order pressed. */
    void KeysNow()
    {
        int n = 0;
        for(int m = 0; m < 128; m++)
        {
            const bool held = kDown_[m] || kSus_[m];
            if(!p_.latch)
                kLatch_[m] = held; // latch switched on later: it keeps what is held then
            if((p_.latch ? kLatch_[m] : held) && n < kKeysMax)
            {
                asc_[n]  = KeyNote{m, kVel_[m]};
                keys_[n] = m;
                n++;
            }
        }
        nKeys_ = n;
        std::copy(asc_, asc_ + n, pressed_);
        std::stable_sort(pressed_, pressed_ + n, [this](const KeyNote& a, const KeyNote& b) { return kOrd_[a.note] < kOrd_[b.note]; });
    }
    /** The Keyboard Arp stops (Keyboard mode left, another generator): its notes and keys let go. */
    void StopKeyArp()
    {
        KeyHit h[KeyArp::kMaxHits];
        keyArp_.Stop(h, KeyArp::kMaxHits);
        for(int v = 0; v < kPoly; v++)
            if(live_[v].Active())
                live_[v].NoteOff();
        ClearKeys();
    }
    /** The keys Keyboard Play's live voices hold are let go (the keyboard no longer plays them). */
    void ReleaseLiveKeys()
    {
        for(int v = 0; v < kPoly; v++)
            if(lv_[v].down || lv_[v].sus)
            {
                lv_[v].down = lv_[v].sus = false;
                if(live_[v].Active())
                    live_[v].NoteOff();
            }
    }

    /** The live voices into mono_ (after the generator's), each split at its actions, at its note's velocity;
     *  the amp envelope into env_ when wanted. A voice runs while it sounds or has an action. */
    void RenderLive(const LiveAct* acts, int na, int n, AmmoChannelFrame& tf)
    {
        // the first voice has just run this block: its count at the block start, the live voices' clock
        const uint32_t start = voices_[0].SamplesProcessed() - (uint32_t)n;
        for(int v = 0; v < kPoly; v++)
        {
            bool mine = false;
            for(int a = 0; a < na && !mine; a++)
                mine = acts[a].voice == v;
            if(!mine && !live_[v].Active())
                continue;
            lv_[v].base = start - live_[v].SamplesProcessed();
            float* den  = wantEnv_ ? envTmp_ : nullptr;
            int    i    = 0;
            for(int a = 0; a <= na; a++)
            {
                if(a < na && acts[a].voice != v)
                    continue;
                const int to = a < na ? acts[a].at : n;
                if(to > i)
                {
                    live_[v].Process(tmp_ + i, to - i, den ? den + i : nullptr);
                    const float g = lv_[v].gain;
                    for(int k = i; k < to; k++)
                        mono_[k] += tmp_[k] * g;
                    if(den)
                        for(int k = i; k < to; k++)
                            env_[k] = std::fmax(env_[k], envTmp_[k]);
                    i = to;
                }
                if(a == na)
                    break;
                if(acts[a].on)
                {
                    live_[v].NoteOn(acts[a].note, 0); // until its key is let go
                    lv_[v].gain = 0.25f + 0.75f * Clamp01(acts[a].vel);
                    tf.hit      = 1;
                    hitSeed_    = hitSeed_ * 1664525u + 1013904223u;
                }
                else
                    live_[v].NoteOff();
            }
        }
    }

    float         sr_ = 48000.f;
    int           index_ = 0;
    ChannelParams p_;
    SynthVoice    voices_[kPoly];
    SynthVoice    live_[kPoly]; // the keyboard's voices (Live)
    LiveVoice     lv_[kPoly];
    LiveEvent     liveIn_[kMaxLiveIn];
    int           nLiveIn_ = 0;
    bool          pedal_   = false;
    unsigned      liveAge_ = 0;
    int           waveV_   = -1; // the live voice the wave window follows (-1: the first generator voice)
    // the Keyboard Arp: the keys down, kept by the pedal, latched (each key's velocity, when it was pressed); the
    // ones it plays, ascending and in the order pressed
    KeyArp        keyArp_;
    bool          wasKArp_ = false;
    bool          kDown_[128] = {}, kSus_[128] = {}, kLatch_[128] = {};
    float         kVel_[128] = {};
    unsigned      kOrd_[128] = {}, pressCount_ = 0;
    int           keys_[kKeysMax] = {}, nKeys_ = 0;
    KeyNote       asc_[kKeysMax], pressed_[kKeysMax];
    Arp           arp_;
    ChordGen      chord_;
    BassGen       bass_;
    RhythmGen     rhythm_;
    DrumVoice     drum_;
    float         drumOut_[4096];
    float         lastDrumNote_ = 60.f;
    int           lastInst_ = kInstSynth;
    Smoother      level_, pan_;
    float         muteGain_ = 1.f, muteStep_ = 1.f / 480.f;
    float         mono_[kMaxBlock], tmp_[kMaxBlock];
    float         gain_[kMaxBlock], panA_[kMaxBlock], L_[kMaxBlock], R_[kMaxBlock]; // the strip, per sample
    Drive         drive_;
    Chorus        chorus_;
    Delay         delay_;
    bool          silent_ = false; // Render had nothing sounding (mono_ is 0)
    int           quiet_  = 0;     // samples the inserts have been silent since
    float         env_[kMaxBlock], envTmp_[kMaxBlock], drumEnv_[kMaxBlock]; // the amp envelope, for a ducked channel
    bool          wantEnv_ = false;
    Ducker        ducker_;
    Smoother      duckAmt_, revSend_;
    float         hist_[kHist];
    int           histPos_ = 0, wrapPos_ = 0;
    bool          wasOn_ = false, wasPlaying_ = true, fresh_ = true;
    int           lastGen_ = kGenOff, used_ = 1;
    NoteEvent     pending_[kMaxEvents];
    int           nPending_ = 0;
    uint32_t      hitSeed_ = 0;
    int8_t        notes_[kStepNotes];  // the pattern's notes (PatternNotes), for the telemetry
    int8_t        played_[kStepNotes]; // the note each step last played (kStepUnknown: none since the pattern began)
    uint32_t      noteSig_ = 0;       // what they were worked out from (0: not yet)
};

} // namespace ammo
