/** The Keyboard Arp: a channel's generator in Keyboard mode. The keys held
 *  are its notes; nothing of the Conductor's is involved but the master
 *  tempo and swing. The first key starts it at that key's sample (step 0
 *  there), on a clock of its own; the last key let go (no latch) stops it
 *  and ends its notes.
 *
 *  One key: that note repeats at the DIVISION. More keys: the ORDER runs over
 *  them (and RANGE's octaves, along the OCTAVE PATH), each note REPEAT times.
 *  A key let go leaves at the next step. A key added (NEW KEYS): Join, from
 *  the next step, the order carrying on; Join at once, sounding now as well;
 *  Restart, the next step starting the order again from its first note;
 *  Retrigger, the arp starting again at the key's sample (step 0 there, the
 *  first note). A new latched chord starts the order again. The steps that play
 *  are LENGTH / DENSITY / ROTATE's Euclidean rhythm (the Conductor arp's
 *  StepGrid); RATCHET splits a step into 2-4 hits; GATE is each note's length
 *  in its step. The notes come out as live-voice actions (Channel). */
#pragma once

#include "Clock.hpp"
#include "Dsp.hpp"
#include "Steps.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ammo {

constexpr int kKeysMax = 8; // keys the arp takes (the lowest)

enum KeyOrder
{
    kKoUp = 0,
    kKoDown,
    kKoPingPong,     // C E G E C E ...
    kKoPingPongEnds, // C E G G E C C E ...
    kKoDownUp,       // G E C E G E ...
    kKoRandom,
    kKoWalk,         // a random step up or down from the last note
    kKoPlayed,       // the order the keys were pressed
    kKoConverge,     // outside in: C G E
    kKoDiverge,      // inside out: E G C
    kKoChord,        // every note together, each step
    kNumKeyOrders
};
enum KeyChange
{
    kKcJoin = 0,   // from the next step, the order carrying on
    kKcJoinNow,    // ... and sounding at once
    kKcRestart,    // the next step starts the order again from its first note
    kKcRetrigger   // the arp starts again at the key's sample
};
enum KeyVelocity
{
    kKvPlayed = 0, // the key's own velocity
    kKvAccent,     // the first note of each LENGTH cycle louder
    kKvFixed
};

struct KeyArpParams
{
    int   order = kKoUp, range = 1, octPath = 0, div = kDiv8, repeat = 1, length = 8, rotate = 0;
    int   velocity = kKvPlayed, octave = 0, change = 0; // change: NEW KEYS (KeyChange)
    float gate = 0.5f, density = 1.f, ratchet = 0.f;
};

/** A key the arp plays: its note and velocity (0..1). */
struct KeyNote
{
    int   note = 60;
    float vel  = 1.f;
};

/** What the arp asks a live voice to do, at an offset in the block. */
struct KeyHit
{
    int   at = 0, voice = 0;
    bool  on = false;
    float note = 60.f, vel = 1.f;
};

class KeyArp
{
  public:
    static constexpr int kVoices = 6;
    static constexpr int kMaxHits = 64;

    void Init(uint32_t seed)
    {
        rng_     = Rng(seed);
        running_ = false;
        nOff_    = 0;
        pos_ = len_ = 0;
        vNext_      = 0;
    }

    bool Running() const { return running_; }
    int  StepPos() const { return pos_; }
    int  StepLen() const { return len_; }

    /** Stop now: every note still sounding ends at the block's first sample. */
    int Stop(KeyHit* out, int cap)
    {
        int no = 0;
        for(int i = 0; i < nOff_ && no < cap; i++)
            out[no++] = KeyHit{0, off_[i].voice, false, 0.f, 0.f};
        nOff_    = 0;
        running_ = false;
        return no;
    }

    /** One block of `n` samples. `asc`: the keys held, lowest first; `played`: the same in the order pressed; `start`:
     *  the sample the first key came at (after none: the arp starts there), -1 none; `added` (`nAdded`): the samples
     *  and notes of keys added while it ran (NEW KEYS); `newSet`: a new latched chord (the order starts again). Writes
     *  the voice actions (time order) into `out`; returns how many. */
    int Process(int n, double bpm, double sr, double swing, const KeyArpParams& p, const KeyNote* asc, const KeyNote* played,
                int nk, int start, const KeyHit* added, int nAdded, bool newSet, KeyHit* out)
    {
        int        no  = 0;
        const auto put = [&](const KeyHit& h) {
            if(no < kMaxHits)
                out[no++] = h;
        };
        if(nk == 0)
        {
            if(running_)
                no += Stop(out + no, kMaxHits - no); // let go: the notes end
            Sort(out, no);
            return no;
        }
        const double bps = (bpm > 1.0 ? bpm : 120.0) / 60.0 / sr;
        if(running_ && start < 0 && nAdded > 0 && p.change == kKcRetrigger)
            start = added[0].at; // Retrigger: as if the arp had just been started by this key
        if(start >= 0 || !running_)
        {
            running_ = true;
            beat_    = -(double)(start >= 0 ? start : 0) * bps; // step 0 at the key's sample
            next_    = 0.0;
            step_    = 0;
            count_   = 0;
            cycleC_  = 0;
            walk_    = 0;
            accented_ = -1;
        }
        else
        {
            if(newSet || (nAdded > 0 && p.change == kKcRestart))
            {
                // the order from its first note at the next step; the cycle's count so its notes show right
                const int len  = p.length < 1 ? 1 : (p.length > 16 ? 16 : p.length);
                const int hits = (int)(Clamp01(p.density) * (float)len + 0.5f);
                count_         = 0;
                walk_          = 0;
                cycleC_        = -StepGrid::HitsBefore((int)(step_ % len), hits, len, p.rotate);
            }
            if(p.change == kKcJoinNow)
                for(int i = 0; i < nAdded; i++) // a key added sounds now, for a step's gate
                {
                    const double stepSmp = StepBeats(step_, kArpDivBeats[Div(p)], swing) / bps;
                    Note(put, added[i].at, (int)added[i].note, added[i].vel, Gate(p, stepSmp, 1));
                }
        }

        const double d   = kArpDivBeats[Div(p)];
        const double end = beat_ + (double)n * bps;
        len_             = p.length < 1 ? 1 : (p.length > 16 ? 16 : p.length);
        const int hits   = (int)(Clamp01(p.density) * (float)len_ + 0.5f);
        while(next_ < end - 1e-9)
        {
            int at = (int)std::ceil((next_ - beat_) / bps - 1e-6);
            at     = at < 0 ? 0 : (at >= n ? n - 1 : at);
            const double sb      = StepBeats(step_, d, swing);
            const double stepSmp = sb / bps;
            pos_                 = (int)(step_ % len_);
            if(pos_ == 0)
                cycleC_ = count_;
            if(StepGrid::Plays(pos_, hits, len_, p.rotate))
            {
                const int r   = rng_.Uniform() < Clamp01(p.ratchet) ? 2 + (int)(rng_.Next() % 3u) : 1;
                const int gap = std::max(1, (int)(stepSmp / (double)r + 0.5));
                KeyNote   ns[kVoices];
                const int m = Pick(p, asc, played, nk, count_, ns, true);
                float     acc = 1.f;
                if(p.velocity == kKvAccent)
                {
                    const long long cyc = step_ / len_;
                    acc                 = cyc != accented_ ? 1.f : 0.7f;
                    accented_           = cyc;
                }
                for(int j = 0; j < r; j++)
                    for(int i = 0; i < m; i++)
                    {
                        const float vel = p.velocity == kKvPlayed ? ns[i].vel : (p.velocity == kKvFixed ? 0.8f : acc);
                        Note(put, at + j * gap, ns[i].note, vel, Gate(p, stepSmp, r));
                    }
                count_++;
            }
            step_++;
            next_ += sb;
        }
        beat_ = end;
        // the note-offs due in this block (counted from its start); the rest count on into the next
        int k = 0;
        for(int i = 0; i < nOff_; i++)
        {
            if(off_[i].left < n)
                put(KeyHit{off_[i].left, off_[i].voice, false, 0.f, 0.f});
            else
                off_[k++] = Off{off_[i].voice, off_[i].left - n};
        }
        nOff_ = k;
        Sort(out, no);
        return no;
    }

    /** The notes of the LENGTH cycle playing (Steps.hpp: kStepRest, kStepUnknown) from the keys held now. */
    void Predict(const KeyArpParams& p, const KeyNote* asc, const KeyNote* played, int nk, int8_t* out) const
    {
        const int len  = p.length < 1 ? 1 : (p.length > 16 ? 16 : p.length);
        const int hits = (int)(Clamp01(p.density) * (float)len + 0.5f);
        const bool rnd = p.order == kKoRandom || p.order == kKoWalk;
        for(int i = 0; i < kStepNotes; i++)
            out[i] = (int8_t)kStepRest;
        if(nk == 0 || !running_)
            return;
        for(int i = 0; i < len && i < kStepNotes; i++)
        {
            if(!StepGrid::Plays(i, hits, len, p.rotate))
                continue;
            if(rnd)
            {
                out[i] = (int8_t)kStepUnknown;
                continue;
            }
            KeyNote   ns[kVoices];
            const int c = cycleC_ + StepGrid::HitsBefore(i, hits, len, p.rotate);
            const int m = const_cast<KeyArp*>(this)->Pick(p, asc, played, nk, c, ns, false);
            out[i]      = m > 0 ? (int8_t)std::min(127, std::max(0, ns[0].note)) : (int8_t)kStepRest;
        }
    }

  private:
    struct Off
    {
        int voice = 0, left = 0;
    };

    static int Div(const KeyArpParams& p) { return p.div < 0 ? 0 : (p.div > 13 ? 13 : p.div); }
    static int Gate(const KeyArpParams& p, double stepSmp, int r)
    {
        return std::max(1, (int)((0.05f + 0.95f * Clamp01(p.gate)) * stepSmp / (double)r));
    }

    /** A note on the next voice (round robin; one still sounding is taken over, its pending off dropped) for `gate`
     *  samples from `at`. */
    template <class Put>
    void Note(Put& put, int at, int note, float vel, int gate)
    {
        const int v = vNext_;
        vNext_      = (vNext_ + 1) % kVoices;
        int k       = 0;
        for(int i = 0; i < nOff_; i++)
            if(off_[i].voice != v)
                off_[k++] = off_[i];
        nOff_ = k;
        put(KeyHit{at, v, true, (float)note, vel});
        const int offAt = at + gate;
        if(nOff_ < kVoices)
            off_[nOff_++] = Off{v, offAt}; // samples from this block's start; Process counts it down
    }

    /** The note(s) for count `c` (REPEAT: each note `repeat` times): one, or (Chord) all. `roll`: a random order may
     *  roll its dice (Predict passes false). */
    int Pick(const KeyArpParams& p, const KeyNote* asc, const KeyNote* played, int nk, int c, KeyNote* out, bool roll)
    {
        // the notes: the keys (pressed order for As played), across RANGE's octaves along the OCTAVE PATH
        const KeyNote* base = p.order == kKoPlayed ? played : asc;
        const int      rg   = p.range < 1 ? 1 : (p.range > 4 ? 4 : p.range);
        int            oct[8], no = 0;
        for(int o = 0; o < rg; o++)
            oct[no++] = o;
        if(p.octPath == 1)
            for(int o = rg - 2; o >= 1; o--)
                oct[no++] = o;
        KeyNote all[8 * kKeysMax];
        int     n = 0;
        for(int o = 0; o < no; o++)
            for(int i = 0; i < nk; i++)
                all[n++] = KeyNote{base[i].note + 12 * (oct[o] + p.octave), base[i].vel};
        if(n == 0)
            return 0;
        if(p.order == kKoChord)
        {
            const int m = std::min(n, kVoices);
            for(int i = 0; i < m; i++)
                out[i] = all[i];
            return m;
        }
        const int rep = p.repeat < 1 ? 1 : p.repeat;
        const int q   = c / rep; // the note's place in the order
        int       idx = 0;
        switch(p.order)
        {
            case kKoDown: idx = n - 1 - q % n; break;
            case kKoPingPong:
            case kKoDownUp:
            {
                const int per = n > 1 ? 2 * n - 2 : 1, m = q % per;
                idx           = m < n ? m : per - m;
                if(p.order == kKoDownUp)
                    idx = n - 1 - idx;
                break;
            }
            case kKoPingPongEnds:
            {
                const int m = q % (2 * n);
                idx         = m < n ? m : 2 * n - 1 - m;
                break;
            }
            case kKoRandom:
                if(roll && c % rep == 0)
                    pick_ = (int)(rng_.Next() % (uint32_t)n);
                idx = pick_ % n;
                break;
            case kKoWalk:
                if(roll && c % rep == 0 && c > 0)
                    walk_ += (rng_.Next() & 1u) ? 1 : -1;
                walk_ = walk_ < 0 ? 1 % n : (walk_ >= n ? std::max(0, n - 2) : walk_);
                idx   = walk_;
                break;
            case kKoConverge:
            case kKoDiverge:
            {
                int i = q % n;
                if(p.order == kKoDiverge)
                    i = n - 1 - i;
                idx = (i & 1) ? n - 1 - i / 2 : i / 2;
                break;
            }
            default: idx = q % n; break; // Up, As played
        }
        out[0] = all[idx];
        return 1;
    }

    static void Sort(KeyHit* h, int n)
    {
        std::stable_sort(h, h + n, [](const KeyHit& a, const KeyHit& b) { return a.at < b.at; });
    }

    Rng       rng_;
    bool      running_ = false;
    double    beat_ = 0.0, next_ = 0.0; // beats since the first key; the next step's start
    long long step_ = 0, accented_ = -1;
    int       count_ = 0, cycleC_ = 0, walk_ = 0, pick_ = 0;
    int       pos_ = 0, len_ = 0, vNext_ = 0;
    Off       off_[kVoices];
    int       nOff_ = 0;
};

} // namespace ammo
