#include "DelayEngine.h"

#include <algorithm>
#include <cmath>

namespace vspd
{

namespace
{
constexpr Division kDivs[] = {
    { "1/32",   0.125,     false },
    { "1/16T",  1.0 / 6.0, false },
    { "1/16",   0.25,      false },
    { "1/16D",  0.375,     false },
    { "1/8T",   1.0 / 3.0, false },
    { "1/8",    0.5,       false },
    { "1/8D",   0.75,      false },
    { "1/4T",   2.0 / 3.0, false },
    { "1/4",    1.0,       false },
    { "1/4D",   1.5,       false },
    { "1/2T",   4.0 / 3.0, false },
    { "1/2",    2.0,       false },
    { "1/2D",   3.0,       false },
    { "1 bar",  4.0,       true  },
    { "2 bars", 8.0,       true  },
};

inline double raisedCos (double x) noexcept
{
    x = juce::jlimit (0.0, 1.0, x);
    return 0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * x);
}
} // namespace

int numDivisions() { return (int) (sizeof (kDivs) / sizeof (kDivs[0])); }
const Division& division (int i) { return kDivs[juce::jlimit (0, numDivisions() - 1, i)]; }

float softClip (float x, bool on, float threshold) noexcept
{
    if (on)
    {
        // a threshold at the ceiling would divide by zero, so pin it just below
        const float t = juce::jlimit (0.0f, kClipCeiling - 1.0e-3f, threshold);
        const float a = std::abs (x);
        if (a > t)
        {
            constexpr float c = kClipCeiling;
            x = std::copysign (t + (c - t) * std::tanh ((a - t) / (c - t)), x);
        }
    }
    return juce::jlimit (-kSafetyClamp, kSafetyClamp, x);
}

//==============================================================================
void DelayEngine::prepare (double sampleRate, int maxBlockSize, int nch)
{
    sr = sampleRate;
    numChannels = juce::jlimit (1, 2, nch);
    maxLen = (int) std::ceil (kMaxRepSeconds * sr);
    // A period shorter than one block would open several generations inside a single
    // process call, so the floor is the host's buffer size.
    minPeriod = juce::jmax (1, maxBlockSize);

    for (auto& g : gens)
        g.buf.setSize (numChannels, maxLen, false, true, false);

    // CHAIN replays windows of dry input, so it needs history rather than generations. The
    // ring is the whole memory budget: it decides how far back a chain can still read, and
    // so how many can sound at once at long delay times.
    ringLen = (int) std::ceil (kChainRingSec * sr);
    ring.setSize (numChannels, ringLen, false, true, false);
    ringWrite = 0;
    ringClock = 0;

    eq.prepare (sr);
    speedSm.reset (sr, kSpeedGlideMs * 0.001);
    bendGoal.reset (sr, kTimeGlideMs * 0.001);
    fbSm.reset (sr, 0.02);
    clipSm.reset (sr, 0.02);
    drySm.reset (sr, 0.02);
    wetSm.reset (sr, 0.02);

    wasRunning = false;
    posValid = false;
    expectedTimeSec = 0.0;

    reset();
}

void DelayEngine::reset()
{
    // Readers stop at written. A transport jump must not clear six 20-second buffers.
    for (auto& g : gens) g.resetState();
    for (auto& v : voices) v = Voice{};
    for (auto& c : chains) c = Chain{};
    chainOrder = 0;
    prevWindowLen = 0;
    prevChain = -1;
    windowEnd = 0;
    windowPeak = 0.0f;
    dirChangeClock = ringClock - (juce::int64) ringLen;
    nonUnityClock = dirChangeClock;

    genCounter = 0;
    curSlot = 0;
    n = 0;
    spawnOrder = 0;
    peakVoices = 0;
    clipHold = 0;
    overrun = false;
    declickLeft = 0;
    for (auto& v : lastWetOut) v = 0.0f;

    tLatched = juce::jlimit ((double) periodFloor(), (double) maxLen, settings.timeMs * 0.001 * sr);
    tTarget = tEff = tLatched;
    bendGoal.setCurrentAndTargetValue (tLatched);
    periodLen = juce::jmax (periodFloor(), (int) std::round (tEff));
    lastBend = 1.0;

    forceFadeCounter = 0;
    nonUnitySeen = false;
    lastSpawnFadedOut = false;
    timeChangedSeen = false;
    tapeAnchor = true;
    forceBoundary = false;
    dirChangedSeen = false;
    lastDirection = settings.direction;

    syncActive = false;
    divPpq = lastDivPpq = 1.0;
    ppqPerSample = ppqBlockStart = expectedPpq = nextBoundaryPpq = 0.0;

    speedSm.setCurrentAndTargetValue (juce::jlimit (kMinSpeed, kMaxSpeed, settings.speed));
    fbSm.setCurrentAndTargetValue (settings.feedback);
    clipSm.setCurrentAndTargetValue (settings.clipThresh);
    drySm.setCurrentAndTargetValue (settings.dry);
    wetSm.setCurrentAndTargetValue (settings.wet);

    updateTail();
    publishUi();
}

//==============================================================================
/** A host restart has to sound like a fresh start: stop/rewind/play and every pass of a
    cycle must replay identically, so the engine drops its buffers whenever the transport
    starts or the timeline jumps. Position is read in seconds, not ppq, so it works in
    hosts with no tempo and while sync is off. */
bool DelayEngine::transportRestarted (int numSamples)
{
    const bool running = transport.valid && transport.running;
    bool restart = false;

    if (running)
    {
        // one block start is never more than a few samples from where the last one ended
        const double tol = std::max (1.0e-4, 4.0 / sr);
        if (! wasRunning)
            restart = true;
        else if (posValid && transport.timeValid && std::abs (transport.timeSec - expectedTimeSec) > tol)
            restart = true;

        expectedTimeSec = transport.timeSec + numSamples / sr;
        posValid = transport.timeValid;
    }
    else
    {
        posValid = false;
    }

    wasRunning = running;
    return restart;
}

/** A chain is done when it runs out of repetitions, level or resolution, so its length is
    just the sum of what it will play - no recursion to bound. */
double DelayEngine::chainTailSeconds() const
{
    const double r = juce::jlimit (kMinSpeed, kMaxSpeed, settings.speed);
    const double minRep = chainMinRep ((int) tLatched);
    double total = 0.0, rate = 1.0, gain = 1.0;

    for (int j = 1; j <= kMaxChainReps; ++j)
    {
        rate = settings.fbType == FbType::Stable ? r : rate * r;
        if (j > 1) gain *= (double) settings.feedback;
        const double dur = tLatched / std::max (rate, 1.0e-6);
        if (dur < minRep || std::abs (gain) < kChainGainFloor) break;
        total += dur;
        if (total >= (double) ringLen) { total = (double) ringLen; break; }
    }
    // the last window is heard only once it has closed, a period after its input
    return (tLatched + total) / sr;
}

void DelayEngine::updateTail()
{
    if (settings.spacing == Spacing::Chain)
    {
        tailSeconds.store (chainTailSeconds(), std::memory_order_relaxed);
        return;
    }

    const double dmax = settings.spacing == Spacing::Tape
                          ? (double) maxLen
                          : std::min (kOverlapFactor * tLatched, (double) maxLen);
    tailSeconds.store (kTailGenerations * dmax / sr, std::memory_order_relaxed);
}

//==============================================================================
void DelayEngine::updateTiming (int numSamples)
{
    const bool wantSync = settings.sync;
    const bool transportRunning = transport.valid && transport.playing;
    const double bpm = (transport.valid && transport.bpm > 1.0) ? transport.bpm : fallbackBpm;
    uiBpm.store (bpm, std::memory_order_relaxed);

    const Division& d = division (settings.divIndex);
    double quarters = d.quarters;
    if (d.isBar)
    {
        const double barQuarters = 4.0 * (double) juce::jmax (1, transport.tsNum)
                                       / (double) juce::jmax (1, transport.tsDen);
        quarters = d.quarters * barQuarters / 4.0;
    }
    divPpq = juce::jmax (1.0e-6, quarters);

    double newT = wantSync ? (60.0 / bpm * quarters * sr) : (settings.timeMs * 0.001 * sr);
    newT = juce::jlimit ((double) periodFloor(), (double) maxLen, newT);

    // REGRID re-splices on every latch, so it needs the relative deadband; anything finer
    // than a sample is float noise, and a fixed millisecond floor would make sub-millisecond
    // periods unreachable. BEND glides instead of splicing, so it tracks the knob directly -
    // quantising its target to 0.5 % steps is what turns a drag into a staircase.
    const bool bendMode = settings.timeMode == TimeMode::Bend;
    const double deadband = bendMode ? 1.0 : std::max (0.005 * tLatched, 1.0);
    if (std::abs (newT - tLatched) >= deadband)
    {
        tLatched = newT;
        timeChangedSeen = true;
        tapeAnchor = true;
        updateTail();
    }
    tTarget = tLatched;
    // The knob arrives as one step per block. Ramping the goal spreads each step over the
    // interval it covers, so the bend factor follows the drag rate instead of pulsing to
    // the rate limit and back between blocks.
    if (bendMode) bendGoal.setTargetValue (tTarget);
    else          bendGoal.setCurrentAndTargetValue (tTarget);

    const bool nowSync = wantSync && transportRunning;
    if (nowSync)
    {
        ppqPerSample = bpm / 60.0 / sr;
        const double ppqStart = transport.ppq;
        const bool relock = ! syncActive || std::abs (divPpq - lastDivPpq) > 0.0;
        const bool jumped = syncActive && ! relock
                            && std::abs (ppqStart - expectedPpq) > std::max (1.0e-4, ppqPerSample * 4.0);

        if (relock)
        {
            nextBoundaryPpq = std::ceil (ppqStart / divPpq - 1.0e-9) * divPpq;
            tapeAnchor = true;
        }
        else if (jumped)
        {
            nextBoundaryPpq = std::ceil (ppqStart / divPpq - 1.0e-9) * divPpq;
            forceBoundary = true;
            tapeAnchor = true;
        }

        ppqBlockStart = ppqStart;
        expectedPpq = ppqStart + numSamples * ppqPerSample;
    }
    else if (syncActive)
    {
        tapeAnchor = true;   // re-anchor when the transport comes back
    }

    lastDivPpq = divPpq;
    syncActive = nowSync;
}

//==============================================================================
double DelayEngine::sourceLength (int slot) const
{
    const Gen& g = gens[slot];
    double len = std::max ((double) g.written, (double) g.inputLen);

    if (g.writer >= 0)
    {
        const Voice& wv = voices[g.writer];
        if (wv.active && wv.writing)
            len = std::max (len, wv.predWriteEnd);
    }
    return len;
}

float DelayEngine::readInterp (int slot, double pos, int ch) const
{
    const Gen& g = gens[slot];
    if (g.written <= 0) return 0.0f;

    const float* d = g.buf.getReadPointer (ch);
    const int last = g.written - 1;
    if (pos <= 0.0) return d[0];
    const int i0 = (int) pos;
    if (i0 >= last) return d[last];
    return d[i0] + (float) (pos - i0) * (d[i0 + 1] - d[i0]);
}

float DelayEngine::readAt (int slot, int idx, int ch) const
{
    const Gen& g = gens[slot];
    if (idx < 0 || idx >= g.written) return 0.0f;
    return g.buf.getReadPointer (ch)[idx];
}

//==============================================================================
int DelayEngine::allocVoice()
{
    for (int i = 0; i < kMaxVoices; ++i)
        if (! voices[i].active) return i;

    int best = 0;
    for (int i = 1; i < kMaxVoices; ++i)
    {
        const Voice& a = voices[best];
        const Voice& b = voices[i];
        if (a.retiring != b.retiring) { if (b.retiring) best = i; }
        else if (b.order < a.order) best = i;
    }
    deactivateVoice (best);
    return best;
}

void DelayEngine::retireVoice (int index)
{
    Voice& v = voices[index];
    v.retiring = true;
    v.retireEnv = v.env;
    v.retireLeft = v.xfade;
    if (v.writing)
    {
        v.writing = false;
        if (gens[v.dst].writer == index) gens[v.dst].writer = -1;
    }
}

void DelayEngine::deactivateVoice (int index)
{
    Voice& v = voices[index];
    if (v.writing && gens[v.dst].writer == index) gens[v.dst].writer = -1;
    v.active = false;
    v.writing = false;
    v.env = 0.0f;
}

void DelayEngine::openGeneration (double rEff)
{
    const int newGen = genCounter + 1;
    const int slot = newGen % kNumGenBuffers;
    const int srcSlot = (newGen - 1) % kNumGenBuffers;

    // Voices never outlive their source: retire everything touching the recycled slot.
    for (int i = 0; i < kMaxVoices; ++i)
    {
        Voice& v = voices[i];
        if (v.active && ! v.retiring && (v.src == slot || v.dst == slot))
        {
            retireVoice (i);
            if (v.src == slot) v.sourceLost = true;
        }
    }

    const bool dirChanged = dirChangedSeen;
    if (nonUnitySeen || timeChangedSeen || dirChangedSeen) forceFadeCounter = 2;
    else if (forceFadeCounter > 0)                         --forceFadeCounter;
    nonUnitySeen = false;
    timeChangedSeen = false;
    dirChangedSeen = false;

    const Direction dir = settings.direction;

    // A repetition inside the unity bypass has no shoulder: its content ends exactly on the
    // boundary, at full level, and its successor now fades in. The block-level arming only
    // reaches voices that still have a shoulder to spend, so ramp the rest out over the seam.
    if (dirChanged && std::abs (rEff - 1.0) < kUnityEpsilon)
        for (int i = 0; i < kMaxVoices; ++i)
        {
            Voice& v = voices[i];
            if (v.active && ! v.retiring && ! v.fadeOut && v.dir != dir) retireVoice (i);
        }

    // A reverse read wants the last sample first, so it can only use what is actually
    // written - exactly one period at every boundary. sourceLength's extra term is the
    // recycled tail a slow voice is still writing, which reverse never reaches.
    const double srcLen = dir == Direction::Forward ? sourceLength (srcSlot)
                                                    : (double) gens[srcSlot].written;

    genCounter = newGen;
    curSlot = slot;
    n = 0;
    gens[slot].resetState();

    bool spawned = false;
    int spawnedIndex = -1;
    double spawnDur = 0.0, spawnWriteEnd = 0.0, spawnXfade = 0.0;

    if (srcLen > 0.5)
    {
        const int vi = allocVoice();
        Voice& v = voices[vi];
        v = Voice{};
        v.active = true;
        v.writing = true;
        v.src = srcSlot;
        v.dst = slot;
        v.fbType = settings.fbType;
        v.dir = dir;
        v.srcEnd = srcLen;
        v.pOut = dir == Direction::Forward ? 0.0 : srcLen - 1.0;
        v.order = ++spawnOrder;
        // The 4x factor exists to bound how many repetitions can sound at once, which only
        // happens in GRID. TAPE repetitions are back to back, so capping them at 4T buys
        // nothing and truncates the runaway long before the buffer is full: at 0.5x it would
        // record 8 s windows and replay only the first 4 s of each.
        v.dmax = settings.spacing == Spacing::Tape
                   ? (double) maxLen
                   : std::min (kOverlapFactor * tEff, (double) maxLen);

        const double dEst = srcLen / std::max (rEff, 1.0e-6);
        v.predDur = std::min (dEst, v.dmax);
        // Raw recycles the varispeed tap, so the write ends with the audible tap.
        // Stable recycles a unity copy, which is exactly as long as its source.
        v.predWriteEnd = v.fbType == FbType::Raw ? v.predDur : std::min (srcLen, v.dmax);

        const double xf = juce::jlimit (kXfadeMinMs * 0.001 * sr,
                                        kXfadeMaxMs * 0.001 * sr,
                                        kXfadePct * std::min (tEff, dEst));
        v.xfade = std::max (1.0, std::min (xf, dEst * 0.5));

        gens[slot].writer = vi;
        spawnedIndex = vi;
        spawned = true;
        spawnDur = v.predDur;
        spawnWriteEnd = v.predWriteEnd;
        spawnXfade = v.xfade;
    }

    if (settings.spacing == Spacing::Tape && spawned && ! tapeAnchor)
        periodLen = (int) juce::jlimit ((double) minPeriod, (double) maxLen, std::round (spawnDur));
    else
        periodLen = (int) juce::jlimit ((double) minPeriod, (double) maxLen, std::round (tEff));

    // A generation records input for one period, but its writing voice keeps recycling
   // past that whenever the repetition outlasts the period (any rate below 1). That leaves
   // a butt join at index periodLen which no voice envelope covers, so crossfade the
   // recorded input out into the recycled-only tail. At rate 1 and above there is no join
   // and no taper, which keeps unity sample-exact.
    if (spawned && spawnWriteEnd > (double) periodLen + 1.0)
        gens[slot].inputTaper = (int) std::max (1.0, std::min ((double) periodLen * 0.5, spawnXfade));

    // The unity bypass assumes this repetition tiles the grid: that it starts where the
    // previous one ended. That only holds when the source is exactly one period long.
    // A source left over from a slower setting is longer, so the voice is mid-buffer when
    // its successor starts a fresh one and the join is a real splice — fade it.
    if (spawnedIndex >= 0)
    {
        Voice& v = voices[spawnedIndex];
        v.contiguous = srcLen <= (double) periodLen + 1.0;

        // Fade policy has to agree across a join: if the outgoing repetition fades out and
        // the incoming one does not fade in, the seam is a cliff rather than a dip. So a
        // voice inherits a fade-in from its predecessor's fade-out, and the bypass
        // re-engages one generation after everything is clean again.
        // A reversed repetition hands src[0] over to dst[srcEnd-1], which is never
        // continuous, so both of its ends are splices.
        v.fadeOut = forceFadeCounter > 0 || ! v.contiguous || v.dir != Direction::Forward;
        v.fadeIn = v.fadeOut || lastSpawnFadedOut;
        lastSpawnFadedOut = v.fadeOut;
    }

    tapeAnchor = false;
}

//==============================================================================
float DelayEngine::ringRead (int start, double offset, int ch) const noexcept
{
    if (ringLen <= 0) return 0.0f;

    const double o = offset > 0.0 ? offset : 0.0;
    const int i0 = (int) o;
    const float f = (float) (o - (double) i0);

    int a = start + i0;
    if (a >= ringLen) a -= ringLen;
    const int b = a + 1 >= ringLen ? 0 : a + 1;

    const float* d = ring.getReadPointer (ch);
    return d[a] + f * (d[b] - d[a]);
}

double DelayEngine::chainXfade (double dur) const noexcept
{
    const double xf = juce::jlimit (kXfadeMinMs * 0.001 * sr, kXfadeMaxMs * 0.001 * sr,
                                    kXfadePct * std::min (tEff, dur));
    return std::max (1.0, std::min (xf, dur * 0.5));
}

double DelayEngine::chainMinRep (int len) const noexcept
{
    return std::min (kMinChainRepMs * 0.001 * sr, 0.5 * (double) len);
}

/** CHAIN launches at most one window per sample and never opens a generation, so the host's
    buffer size is no floor for it. */
int DelayEngine::periodFloor() const noexcept
{
    return settings.spacing == Spacing::Chain ? 1 : minPeriod;
}

void DelayEngine::retireChain (int index)
{
    Chain& c = chains[index];
    if (! c.active || c.retiring) return;
    c.retiring = true;
    c.retireEnv = c.env;
    c.retireLeft = c.xfade;
    // the read holds still through the fade, so it never runs off into a newer window
    c.pos = juce::jlimit (0.0, std::max (0.0, (double) c.len - 1.0), c.pos);
}

/** Two slots are kept clear of sounding chains so a launch always has somewhere to go and
    the chain it displaces - the quietest - can still fade out. */
int DelayEngine::allocChain()
{
    int sounding = 0;
    for (const auto& c : chains) if (c.active && ! c.retiring) ++sounding;

    if (sounding >= kMaxChains - 2)
    {
        int quietest = -1;
        double quietestLevel = 0.0;
        for (int i = 0; i < kMaxChains; ++i)
        {
            const Chain& c = chains[i];
            if (! c.active || c.retiring) continue;
            const double level = std::abs (c.gain) * (double) c.env;
            if (quietest < 0 || level < quietestLevel)
            {
                quietest = i;
                quietestLevel = level;
            }
        }
        if (quietest >= 0) retireChain (quietest);
    }

    for (int i = 0; i < kMaxChains; ++i)
        if (! chains[i].active) return i;

    int best = 0;
    for (int i = 1; i < kMaxChains; ++i)
        if (chains[i].order < chains[best].order) best = i;
    return best;
}

/** Latches everything one repetition needs, including whether another one follows it: that
    is what decides if its end is a splice the next repetition covers or a real truncation. */
void DelayEngine::startChainRep (int index, int rep, double gain, double rEff, float fb)
{
    Chain& c = chains[index];
    const bool stable = settings.fbType == FbType::Stable;

    c.rep = rep;
    c.gain = gain;
    c.elapsed = 0.0;
    c.reverse = settings.direction == Direction::Reverse
                || (settings.direction == Direction::Alternate && (rep % 2) == 0);
    c.eqState.reset();

    const double rate = stable ? rEff : std::pow (rEff, (double) rep);
    c.xfade = chainXfade ((double) c.len / std::max (rate, 1.0e-6));

    // at rate 1 the previous window's chain ends its repetition `rep` right here, and the
    // two only meet sample-exactly if they run the same way and are equally long
    c.seamIn = ! c.reverse && c.alignPrev && ringClock - dirChangeClock > c.prevLen
               && nonUnityClock < c.launch - c.prevLen;

    const int next = rep + 1;
    const double nextRate = stable ? rEff : std::pow (rEff, (double) next);
    c.lastRep = next > kMaxChainReps
                || (double) c.len / std::max (nextRate, 1.0e-6) < chainMinRep (c.len)
                || std::abs (gain * (double) fb) < kChainGainFloor;
}

int DelayEngine::launchChain (int len, double rEff, float fb, bool alignPrev, int prevLen)
{
    if (len <= 0 || ringLen <= 0) return -1;

    const int ci = allocChain();
    Chain& c = chains[ci];
    c = Chain{};
    c.active = true;
    c.len = juce::jmin (len, ringLen);
    c.start = ringWrite - c.len;
    if (c.start < 0) c.start += ringLen;
    c.order = ++chainOrder;
    c.launch = ringClock;
    c.alignPrev = alignPrev;
    c.prevLen = prevLen;

    // feedback is the recycle gain, so the first repetition comes back at full level -
    // repetition j carries fb^(j-1), exactly as the generation ring's first tap does
    startChainRep (ci, 1, 1.0, rEff, fb);
    return ci;
}

/** Windows are contiguous, so at rate 1 a chain's repetition j ends exactly where the next
    window's starts - but only if both windows are equally long. A silent window launches
    nothing, and what it would have played is the silence either side of it expects anyway. */
void DelayEngine::closeWindow (int len, double rEff, float fb)
{
    const bool silent = windowPeak < kChainSilence;
    windowPeak = 0.0f;

    const int clamped = juce::jmin (len, ringLen);
    if (prevChain >= 0 && chains[prevChain].order == prevChainOrder)
        chains[prevChain].alignNext = silent || chains[prevChain].len == clamped;

    const bool alignPrev = prevWindowLen == 0 || prevWindowLen == clamped;
    prevChain = silent ? -1 : launchChain (len, rEff, fb, alignPrev, prevWindowLen);
    prevChainOrder = chainOrder;
    prevWindowLen = silent ? 0 : clamped;
}

/** CHAIN: the input grid stays at T and every window that closes on it starts a chain of its
    own, each repetition the whole window replayed r times faster than the one before. Nothing
    is recycled, so there is no runaway to clamp and no gate - a chain ends by itself. */
void DelayEngine::processChain (juce::AudioBuffer<float>& buffer, int nch, int ns)
{
    float* out[2] { buffer.getWritePointer (0), nch > 1 ? buffer.getWritePointer (1) : nullptr };

    const bool eqOn = settings.eqOn;
    const bool clipOn = settings.clip;
    const bool bend = settings.timeMode == TimeMode::Bend;
    const bool stable = settings.fbType == FbType::Stable;
    const bool syncGrid = syncActive;
    const int lockMargin = (int) std::ceil (kXfadeMaxMs * 0.001 * sr) + 1;

    for (int i = 0; i < ns; ++i)
    {
        const double r = speedSm.getNextValue();
        double m = 1.0;
        if (bend)
        {
            const double dT = juce::jlimit (-kBendDown, kBendUp, bendGoal.getNextValue() - tEff);
            tEff += dT;
            m = 1.0 - dT;
        }
        else
        {
            tEff = tTarget;
        }
        lastBend = m;

        const double rEff = juce::jlimit (0.01, 64.0, r * m);
        if (std::abs (rEff - 1.0) > 0.0) nonUnityClock = ringClock;
        ratePow[0] = 1.0;
        for (int j = 1; j <= kMaxChainReps; ++j) ratePow[j] = ratePow[j - 1] * rEff;

        periodLen = juce::jmax (1, (int) std::round (tEff));

        const double ppqNow = syncGrid ? ppqBlockStart + i * ppqPerSample : 0.0;
        bool boundary = forceBoundary;
        forceBoundary = false;

        // a seam that has started to skip its fade is counting on this window closing on
        // time, so a time change that late moves the next window instead
        if (! syncGrid && windowEnd == 0 && periodLen - n <= lockMargin) windowEnd = juce::jmax (periodLen, n);

        if (syncGrid) { if (ppqNow >= nextBoundaryPpq - 1.0e-12) boundary = true; }
        else          { if (n >= (windowEnd > 0 ? windowEnd : periodLen)) boundary = true; }

        float x[2] { 0.0f, 0.0f };
        for (int ch = 0; ch < nch; ++ch) x[ch] = out[ch][i];

        const float fb = fbSm.getNextValue();
        const float clipThresh = clipSm.getNextValue();
        const float dryG = drySm.getNextValue();
        const float wetG = wetSm.getNextValue();

        if (boundary)
        {
            if (syncGrid)
                nextBoundaryPpq = (std::floor (ppqNow / divPpq + 1.0e-9) + 1.0) * divPpq;
            closeWindow (n, rEff, fb);
            n = 0;
            windowEnd = 0;
        }

        // how long the window being recorded will be, which decides the newest chain's seams
        const int openWindowLen = syncGrid
            ? n + juce::jmax (1, (int) std::ceil ((nextBoundaryPpq - 1.0e-12 - ppqNow) / ppqPerSample))
            : windowEnd > 0 ? windowEnd : juce::jmax (periodLen, n + 1);

        float wetSum[2] { 0.0f, 0.0f };
        int live = 0;
        bool clipped = false;

        for (int ci = 0; ci < kMaxChains; ++ci)
        {
            Chain& c = chains[ci];
            if (! c.active) continue;

            // a window is gone once the recorder has lapped it
            if (! c.retiring && ringClock - c.launch > (juce::int64) (ringLen - c.len))
                retireChain (ci);

            const double rate = stable ? rEff : ratePow[juce::jmin (c.rep, kMaxChainReps)];

            double envd;
            if (c.retiring)
            {
                envd = raisedCos (c.retireLeft / c.xfade) * c.retireEnv;
                c.retireLeft -= 1.0;
            }
            else
            {
                // At rate 1 a repetition can be handed over sample-exactly: the next window's
                // chain starts its own on the very next recorded sample at the same gain. That
                // holds for a forward seam between equally long windows and nowhere else.
                // Returning to 1x does not realign a chain that has already changed speed.
                const bool unity = std::abs (rate - 1.0) < kUnityEpsilon
                                   && nonUnityClock < c.launch;
                const bool alignNext = ci == prevChain ? openWindowLen == c.len : c.alignNext;
                const bool seamOut = unity && ! c.reverse && alignNext
                                     && ringClock - dirChangeClock > (juce::int64) c.elapsed;
                double a = (double) maxLen;
                if (! seamOut)
                    a = std::min (a, ((double) c.len - c.pos) / std::max (rate, 1.0e-6));
                if (! unity || ! c.seamIn)
                    a = std::min (a, c.elapsed);
                envd = raisedCos (a / c.xfade);
            }

            c.env = (float) envd;
            ++live;

            const double off = c.reverse ? (double) (c.len - 1) - c.pos : c.pos;

            // the clip belongs to the recycle path, so the first repetition - which has not
            // been through it - is passed through exactly as the generation ring leaves it
            const bool recycled = c.rep > 1;

            for (int ch = 0; ch < nch; ++ch)
            {
                float sm = ringRead (c.start, off, ch);
                if (eqOn) sm = eq.process (c.eqState, sm, ch, c.rep - 1);
                const float pre = sm * (float) c.gain;
                clipped = clipped || (recycled && std::abs (pre) > clipThresh);
                wetSum[ch] += softClip (pre, clipOn && recycled, clipThresh) * (float) envd;
            }

            if (c.retiring)
            {
                if (c.retireLeft <= 0.0) { c.active = false; c.env = 0.0f; }
                continue;
            }

            c.pos += rate;
            c.elapsed += 1.0;

            while (c.pos >= (double) c.len)
            {
                // A live speed/mode change can invalidate the limit latched at rep start.
                // Short windows can also cross more than one repetition in a sample.
                const double nextRate = stable ? rEff : ratePow[juce::jmin (c.rep + 1, kMaxChainReps)];
                if (c.lastRep || (double) c.len / std::max (nextRate, 1.0e-6) < chainMinRep (c.len))
                {
                    c.active = false;
                    c.env = 0.0f;
                    break;
                }
                c.pos -= (double) c.len;
                startChainRep (ci, c.rep + 1, c.gain * (double) fb, rEff, fb);
            }
        }

        if (live > peakVoices) peakVoices = live;

        if (clipped && clipOn) clipHold = (int) (kClipHoldMs * 0.001 * sr);
        else if (clipHold > 0) --clipHold;

        if (ringLen > 0)
        {
            for (int ch = 0; ch < nch; ++ch)
            {
                ring.getWritePointer (ch)[ringWrite] = x[ch];
                windowPeak = std::max (windowPeak, std::abs (x[ch]));
            }
            if (++ringWrite >= ringLen) ringWrite = 0;
            ++ringClock;
        }

        for (int ch = 0; ch < nch; ++ch)
        {
            lastWetOut[ch] = wetSum[ch] * wetG;
            out[ch][i] = x[ch] * dryG + lastWetOut[ch];
        }

        if (declickLeft > 0)
        {
            const float g = (float) raisedCos ((double) declickLeft / declickLen);
            for (int ch = 0; ch < nch; ++ch) out[ch][i] += declickVal[ch] * g;
            --declickLeft;
        }

        ++n;
    }

    updateTail();
    publishUi();
}

//==============================================================================
void DelayEngine::process (juce::AudioBuffer<float>& buffer)
{
    const int ns = buffer.getNumSamples();
    if (ns <= 0) return;
    const int nch = juce::jmin (numChannels, buffer.getNumChannels());
    if (nch <= 0) return;

    if (transportRestarted (ns))
    {
        // The ramp is added to the output only, never to a generation buffer, so the delay
        // content after a restart is identical every pass.
        float held[2] { lastWetOut[0], lastWetOut[1] };
        reset();
        declickLen = juce::jmax (1, (int) (kResetDeclickMs * 0.001 * sr));
        declickLeft = declickLen;
        for (int ch = 0; ch < 2; ++ch) declickVal[ch] = held[ch];
    }

    // CHAIN and the generation ring share no state, so crossing between them restarts the
    // delay. The declick ramp is the same one a transport restart uses.
    if ((settings.spacing == Spacing::Chain) != (lastSpacing == Spacing::Chain))
    {
        float held[2] { lastWetOut[0], lastWetOut[1] };
        reset();
        declickLen = juce::jmax (1, (int) (kResetDeclickMs * 0.001 * sr));
        declickLeft = declickLen;
        for (int ch = 0; ch < 2; ++ch) declickVal[ch] = held[ch];
    }
    lastSpacing = settings.spacing;

    updateTiming (ns);

    if (settings.direction != lastDirection)
    {
        // The outgoing repetition latched its fade policy before the switch, and at unity
        // that policy is a butt join into a repetition that now fades in. Fades are
        // positional, so arming one mid-flight is safe; a voice already inside its final
        // shoulder would step, so leave those alone.
        for (auto& v : voices)
            if (v.active && ! v.retiring && ! v.fadeOut && v.predDur - v.elapsed > v.xfade)
                v.fadeOut = true;

        dirChangedSeen = true;
        dirChangeClock = ringClock;
        lastDirection = settings.direction;
    }

    for (int b = 0; b < kNumEqBands; ++b) eq.setGainDb (b, settings.eqDb[b]);
    eq.updateCoefficients();

    speedSm.setTargetValue (juce::jlimit (kMinSpeed, kMaxSpeed, settings.speed));
    fbSm.setTargetValue (settings.feedback);
    clipSm.setTargetValue (settings.clipThresh);
    drySm.setTargetValue (settings.dry);
    wetSm.setTargetValue (settings.wet);

    if (settings.spacing == Spacing::Chain) { processChain (buffer, nch, ns); return; }

    const bool eqOn = settings.eqOn;
    const bool clipOn = settings.clip;
    const bool bend = settings.timeMode == TimeMode::Bend;
    const bool syncGrid = syncActive && settings.spacing == Spacing::Grid;

    float* out[2] { buffer.getWritePointer (0), nch > 1 ? buffer.getWritePointer (1) : nullptr };

    for (int i = 0; i < ns; ++i)
    {
        const double r = speedSm.getNextValue();
        double m = 1.0;
        if (bend)
        {
            const double dT = juce::jlimit (-kBendDown, kBendUp, bendGoal.getNextValue() - tEff);
            tEff += dT;
            m = 1.0 - dT;
        }
        else
        {
            tEff = tTarget;
        }
        lastBend = m;

        const double rEff = juce::jlimit (0.01, 64.0, r * m);
        if (std::abs (rEff - 1.0) >= kUnityEpsilon) nonUnitySeen = true;

        // The period always ends at the *current* effective T, so a big shrink reacts
        // within one new period instead of latching to the old boundary. Only TAPE, whose
        // period is the previous repetition's duration, keeps its latched length.
        auto effPeriod = [&]
        {
            return (settings.spacing == Spacing::Tape && ! tapeAnchor)
                     ? periodLen
                     : juce::jmax (minPeriod, (int) std::round (tEff));
        };

        bool boundary = forceBoundary;
        forceBoundary = false;
        const double ppqNow = syncGrid ? ppqBlockStart + i * ppqPerSample : 0.0;

        if (syncGrid) { if (ppqNow >= nextBoundaryPpq - 1.0e-12) boundary = true; }
        else          { if (n >= effPeriod()) boundary = true; }

        if (boundary)
        {
            if (syncGrid)
                nextBoundaryPpq = (std::floor (ppqNow / divPpq + 1.0e-9) + 1.0) * divPpq;
            openGeneration (rEff);
        }

        const double samplesToBoundary = syncGrid
            ? (ppqPerSample > 0.0 ? (nextBoundaryPpq - ppqNow) / ppqPerSample : (double) maxLen)
            : (double) (effPeriod() - n);

        float x[2] { 0.0f, 0.0f };
        for (int ch = 0; ch < nch; ++ch) x[ch] = out[ch][i];

        const float fb = fbSm.getNextValue();
        const float clipThresh = clipSm.getNextValue();
        const float dryG = drySm.getNextValue();
        const float wetG = wetSm.getNextValue();

        float wetSum[2] { 0.0f, 0.0f };
        int live = 0;
        bool clipped = false;

        for (int vi = 0; vi < kMaxVoices; ++vi)
        {
            Voice& v = voices[vi];
            if (! v.active) continue;

            Gen& gs = gens[v.src];
            const bool srcOpen = (gs.writer >= 0) || (v.src == curSlot);
            if (v.dir == Direction::Forward && ! v.retiring && srcOpen && gs.written > 0
                && v.pOut > (double) gs.written - 1.0)
            {
                v.pOut = (double) gs.written - 1.0;   // chasing read: ride the writer's edge
                overrun = true;
            }

            double envd = 0.0;
            bool retireDone = false;

            if (v.retiring)
            {
                envd = raisedCos (v.retireLeft / v.xfade) * v.retireEnv;
                v.retireLeft -= 1.0;
                if (v.retireLeft <= 0.0) retireDone = true;
            }
            else if (! v.silent)
            {
                const double toContent = v.dir == Direction::Forward
                                           ? (sourceLength (v.src) - v.pOut) / rEff
                                           : (v.pOut + 1.0) / rEff;
                const double toCap = v.dmax - v.elapsed;

                if (toContent <= 0.0 || toCap <= 0.0)
                {
                    // Stable's unity copy outlives its audible tap at rates above 1
                    if (v.fbType == FbType::Stable && v.writing) v.silent = true;
                    else { deactivateVoice (vi); continue; }
                }
                else
                {
                    // At unity a repetition can butt-join its neighbours sample-exactly, so
                    // only the sides that are genuine splices get an envelope. The Dmax cap
                    // is always a truncation and always fades.
                    const bool unity = std::abs (rEff - 1.0) < kUnityEpsilon;
                    double a = toCap;
                    if (v.fadeOut || ! unity) a = std::min (a, toContent);
                    if (v.fadeIn  || ! unity) a = std::min (a, v.elapsed);
                    envd = raisedCos (a / v.xfade);
                }
            }

            v.env = (float) envd;

            if (v.silent && ! v.writing) { deactivateVoice (vi); continue; }

            ++live;

            for (int ch = 0; ch < nch; ++ch)
            {
                if (! v.silent)
                {
                    float s;
                    if (v.sourceLost)
                    {
                        s = v.last[ch];
                    }
                    else
                    {
                        s = readInterp (v.src, v.pOut, ch);
                        if (eqOn) s = eq.process (v.eqOut, s, ch);
                        v.last[ch] = s;
                    }

                    const float audible = s * (float) envd;
                    wetSum[ch] += audible;

                    if (v.writing && v.fbType == FbType::Raw)
                    {
                        // Reverse leaves dst in the input's orientation by recycling the
                        // mirror of what it plays, which is the forward read a Forward
                        // voice makes. Its envelope is symmetric, so it is the same one.
                        float rec = audible;
                        if (v.dir == Direction::Reverse)
                        {
                            rec = readInterp (v.src, v.srcEnd - 1.0 - v.pOut, ch);
                            if (eqOn) rec = eq.process (v.eqRec, rec, ch);
                            rec *= (float) envd;
                        }

                        const float pre = rec * fb;
                        clipped = clipped || std::abs (pre) > clipThresh;
                        gens[v.dst].buf.getWritePointer (ch)[v.w] = softClip (pre, clipOn, clipThresh);
                    }
                }

                if (v.writing && v.fbType == FbType::Stable)
                {
                    const float u = readAt (v.src, v.dir == Direction::Alternate
                                                      ? (int) v.srcEnd - 1 - v.w : v.w, ch);
                    const float rec = eqOn ? eq.process (v.eqRec, u, ch) : u;
                    const float pre = rec * fb;
                    clipped = clipped || std::abs (pre) > clipThresh;
                    gens[v.dst].buf.getWritePointer (ch)[v.w] = softClip (pre, clipOn, clipThresh);
                }
            }

            if (v.writing)
            {
                Gen& gd = gens[v.dst];
                ++v.w;
                if (v.w > gd.written) gd.written = v.w;

                // Raw writes for as long as it sounds; Stable's copy ends with its source
                if (v.w >= maxLen
                    || (v.fbType == FbType::Stable && (double) v.w >= v.predWriteEnd))
                {
                    v.writing = false;
                    if (gd.writer == vi) gd.writer = -1;
                }
            }

            if (! v.silent)
            {
                v.pOut += v.dir == Direction::Forward ? rEff : -rEff;
                v.elapsed += 1.0;
            }

            if (retireDone) deactivateVoice (vi);
        }

        if (live > peakVoices) peakVoices = live;

        if (clipped && clipOn) clipHold = (int) (kClipHoldMs * 0.001 * sr);
        else if (clipHold > 0) --clipHold;

        if (n < maxLen)
        {
            Gen& cg = gens[curSlot];
            float inGain = 1.0f;
            if (cg.inputTaper > 0 && samplesToBoundary < (double) cg.inputTaper)
                inGain = (float) raisedCos (std::max (0.0, samplesToBoundary) / cg.inputTaper);

            const bool add = cg.written > n;
            for (int ch = 0; ch < nch; ++ch)
            {
                float* d = cg.buf.getWritePointer (ch);
                if (add) d[n] += x[ch] * inGain;
                else     d[n]  = x[ch] * inGain;
            }
            if (! add) cg.written = n + 1;
            cg.inputLen = n + 1;
        }

        for (int ch = 0; ch < nch; ++ch)
        {
            lastWetOut[ch] = wetSum[ch] * wetG;
            out[ch][i] = x[ch] * dryG + lastWetOut[ch];
        }

        if (declickLeft > 0)
        {
            const float g = (float) raisedCos ((double) declickLeft / declickLen);
            for (int ch = 0; ch < nch; ++ch) out[ch][i] += declickVal[ch] * g;
            --declickLeft;
        }

        ++n;
    }

    publishUi();
}

//==============================================================================
void DelayEngine::publishUi()
{
    if (settings.spacing == Spacing::Chain)
    {
        const bool stable = settings.fbType == FbType::Stable;
        const double r = juce::jlimit (kMinSpeed, kMaxSpeed, settings.speed);
        int chainCount = 0;
        double longest = 0.0;

        for (const auto& c : chains)
        {
            if (! c.active) continue;
            const double rate = stable ? r : std::pow (r, (double) c.rep);
            const double durMs = (double) c.len / std::max (rate, 1.0e-6) / sr * 1000.0;

            if (chainCount < kMaxUiTaps)
            {
                uiVoiceElapsed[chainCount].store ((float) (c.elapsed / sr * 1000.0), std::memory_order_relaxed);
                uiVoiceDuration[chainCount].store ((float) durMs, std::memory_order_relaxed);
                uiVoiceEnv[chainCount].store (c.env, std::memory_order_relaxed);
            }
            longest = std::max (longest, durMs);
            ++chainCount;
        }

        uiVoices.store (chainCount, std::memory_order_relaxed);
        uiClipping.store (clipHold > 0, std::memory_order_relaxed);
        uiPeriodMs.store (periodLen / sr * 1000.0, std::memory_order_relaxed);
        uiEffTimeMs.store (tEff / sr * 1000.0, std::memory_order_relaxed);
        if (longest > 0.0) uiRepMs.store (longest, std::memory_order_relaxed);
        return;
    }

    int count = 0;
    double repMs = 0.0;
    for (int i = 0; i < kMaxVoices; ++i)
    {
        const Voice& v = voices[i];
        if (v.active)
        {
            uiVoiceElapsed[count].store ((float) (v.elapsed / sr * 1000.0), std::memory_order_relaxed);
            uiVoiceDuration[count].store ((float) (v.predDur / sr * 1000.0), std::memory_order_relaxed);
            uiVoiceEnv[count].store (v.env, std::memory_order_relaxed);
            repMs = std::max (repMs, v.predDur / sr * 1000.0);
            ++count;
        }
    }
    uiVoices.store (count, std::memory_order_relaxed);
    uiClipping.store (clipHold > 0, std::memory_order_relaxed);
    uiPeriodMs.store (periodLen / sr * 1000.0, std::memory_order_relaxed);
    uiEffTimeMs.store (tEff / sr * 1000.0, std::memory_order_relaxed);
    if (repMs > 0.0) uiRepMs.store (repMs, std::memory_order_relaxed);
}

int DelayEngine::getVoiceSnapshot (VoiceInfo* dest, int maxCount) const
{
    const int count = juce::jmin (maxCount, uiVoices.load (std::memory_order_relaxed));
    for (int i = 0; i < count; ++i)
    {
        dest[i].elapsed  = uiVoiceElapsed[i].load (std::memory_order_relaxed);
        dest[i].duration = uiVoiceDuration[i].load (std::memory_order_relaxed);
        dest[i].env      = uiVoiceEnv[i].load (std::memory_order_relaxed);
    }
    return count;
}

} // namespace vspd
