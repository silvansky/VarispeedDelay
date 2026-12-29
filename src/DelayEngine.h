#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>

#include "Voice.h"

namespace vspd
{

inline constexpr int    kNumGenBuffers   = 6;
inline constexpr int    kMaxVoices       = 5;
inline constexpr double kMaxRepSeconds   = 20.0;
inline constexpr double kMinTimeParamMs  = 0.1;   // knob floor; the engine clamps to one buffer
inline constexpr double kMaxDelayMs      = 20000.0;
inline constexpr double kMinSpeed        = 0.25;
inline constexpr double kMaxSpeed        = 4.0;
inline constexpr double kOverlapFactor   = 4.0;
inline constexpr float  kClipThreshold   = 0.5f;   // engine default; the knob's -6 dB is 0.5012
inline constexpr float  kClipThreshMinDb = -36.0f;
inline constexpr float  kClipThreshMaxDb = -1.0f;
inline constexpr float  kClipThreshDefDb = -6.0f;
inline constexpr float  kClipCeiling     = 1.0f;
inline constexpr float  kSafetyClamp     = 8.0f;
inline constexpr double kSpeedGlideMs    = 20.0;
inline constexpr double kTimeGlideMs     = 50.0;
inline constexpr double kBendDown        = 3.0;
inline constexpr double kBendUp          = 0.75;
inline constexpr double kXfadePct        = 0.05;
inline constexpr double kXfadeMinMs      = 0.25;
inline constexpr double kXfadeMaxMs      = 8.0;
inline constexpr double kTailGenerations = 10.0;
inline constexpr double kUnityEpsilon    = 1.0e-4;
inline constexpr double kClipHoldMs      = 120.0;   // so a 30 Hz UI cannot miss a hit
inline constexpr double kResetDeclickMs  = 2.0;    // ramp of the killed tail, output only
inline constexpr int    kMaxChainReps    = 12;     // repetitions one chain will ever play
inline constexpr int    kMaxChains       = 2 * kMaxChainReps + 2;  // every one down to 0.5x
                                                   // Stable, plus two kept free for fades
inline constexpr double kChainRingSec    = 60.0;   // input history CHAIN replays its windows from
inline constexpr double kMinChainRepMs   = 5.0;    // a shorter repetition is not worth sounding,
                                                   // unless the window itself is that short
inline constexpr double kChainGainFloor  = 0.001;  // nor a quieter one, -60 dB
inline constexpr float  kChainSilence    = 1.0e-5f; // a window below -100 dB launches no chain

static_assert (kMaxChainReps <= kNumEqStages, "every repetition needs its own EQ stage");

inline constexpr int    kMaxUiTaps       = kMaxChains > kMaxVoices ? kMaxChains : kMaxVoices;

enum class TimeMode { Regrid = 0, Bend };
enum class Spacing  { Grid = 0, Tape, Chain };

struct Division { const char* name; double quarters; bool isBar; };
int numDivisions();
const Division& division (int index);

float softClip (float x, bool on, float threshold = kClipThreshold) noexcept;

class DelayEngine
{
public:
    struct Settings
    {
        double   timeMs   = 500.0;
        bool     sync     = false;
        int      divIndex = 8;
        TimeMode timeMode = TimeMode::Regrid;
        double   speed    = 1.0;
        float    feedback = 0.5f;
        FbType   fbType   = FbType::Raw;
        bool     clip     = true;
        float    clipThresh = kClipThreshold;   // linear, not dB
        Spacing  spacing  = Spacing::Grid;
        Direction direction = Direction::Forward;
        bool     eqOn     = false;
        float    eqDb[kNumEqBands] {};
        float    dry      = 1.0f;
        float    wet      = 0.5f;
    };

    struct Transport
    {
        bool   valid   = false;
        bool   playing = false;   // playing *and* carrying a ppq the sync grid can use
        bool   running = false;   // the host's transport, whether or not it has a ppq
        double bpm     = 120.0;
        double ppq     = 0.0;
        int    tsNum   = 4;
        int    tsDen   = 4;
        double timeSec = 0.0;     // timeline position of this block's first sample
        bool   timeValid = false;
    };

    struct VoiceInfo { float elapsed = 0.0f, duration = 0.0f, env = 0.0f; };

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();

    void setSettings (const Settings& s) noexcept { settings = s; }
    void setTransport (const Transport& t) noexcept { transport = t; }
    void setFallbackBpm (double b) noexcept { fallbackBpm = b; }

    void process (juce::AudioBuffer<float>& buffer);

    double getTailSeconds()  const noexcept { return tailSeconds.load (std::memory_order_relaxed); }
    /** The period the engine is actually running: in TAPE the previous repetition's
        duration, not the time knob, and never shorter than one buffer. */
    double getPeriodMs()     const noexcept { return uiPeriodMs.load (std::memory_order_relaxed); }
    double getEffectiveTimeMs() const noexcept { return uiEffTimeMs.load (std::memory_order_relaxed); }
    double getRepetitionMs() const noexcept { return uiRepMs.load (std::memory_order_relaxed); }
    /** The tempo the sync grid is using: the host's when it has one, else the tapped fallback. */
    double getBpm()          const noexcept { return uiBpm.load (std::memory_order_relaxed); }
    int    getActiveVoices() const noexcept { return uiVoices.load (std::memory_order_relaxed); }
    bool   isClipping()      const noexcept { return uiClipping.load (std::memory_order_relaxed); }
    int    getVoiceSnapshot (VoiceInfo* dest, int maxCount) const;

    /** Shortest period the engine will run — the host's buffer size. */
    int    getMinPeriodSamples() const noexcept { return minPeriod; }
    double getMinPeriodMs() const noexcept { return minPeriod / sr * 1000.0; }

    // test hooks
    bool isGenCleared (int slot) const noexcept { return gens[slot].buf.hasBeenCleared(); }
    int  getGenWritten (int slot) const noexcept { return gens[slot].written; }
    const Voice& getVoice (int i) const noexcept { return voices[i]; }
    double getEffectiveTimeSamples() const noexcept { return tEff; }
    int    getPeriodSamples() const noexcept { return periodLen; }
    double getBendFactor() const noexcept { return lastBend; }
    float  getClipThreshold() const noexcept { return clipSm.getCurrentValue(); }
    bool   readOverrun() const noexcept { return overrun; }
    int    maxConcurrentVoices() const noexcept { return peakVoices; }

private:
    struct Gen
    {
        juce::AudioBuffer<float> buf;
        int inputLen   = 0;
        int written    = 0;
        int writer     = -1;
        int inputTaper = 0;   // crossfade into the recycled-only tail, 0 when there is none
        void resetState() noexcept { inputLen = 0; written = 0; writer = -1; inputTaper = 0; }
    };

    /** One recorded window replaying itself faster and faster. CHAIN gives every window its
        own, so nothing is recycled, the grid never runs away, and a chain ends by itself. */
    struct Chain
    {
        bool   active   = false;
        bool   retiring = false;
        bool   reverse  = false;   // latched per repetition, so a direction flip lands on a fade
        int    start    = 0;       // ring index of the window's first sample
        int    len      = 0;       // window length in samples
        int    rep      = 1;       // 1-based, and the exponent the rate is raised to
        int    order    = 0;       // launch sequence, for stealing
        juce::int64 launch = 0;    // ring clock at launch, for window expiry
        double pos      = 0.0;     // read offset into the window, 0 .. len
        double gain     = 1.0;     // fb^rep, latched per repetition
        double xfade    = 1.0;
        double elapsed  = 0.0;     // output samples since this repetition started
        bool   lastRep  = false;   // the chain ends with this repetition
        bool   alignPrev = true;   // the window before was as long as this one, or silent
        bool   alignNext = false;  // likewise the window after, once it has closed
        int    prevLen  = 0;       // the window before, 0 when there was none to hand over from
        bool   seamIn   = false;   // this repetition starts where the previous window's ended
        double retireLeft = 0.0, retireEnv = 1.0;
        float  env      = 0.0f;
        EqState eqState;
    };

    bool   transportRestarted (int numSamples);
    void   updateTiming (int numSamples);
    void   openGeneration (double rEff);
    void   retireVoice (int index);
    void   deactivateVoice (int index);
    int    allocVoice();
    double sourceLength (int slot) const;
    float  readInterp (int slot, double pos, int ch) const;
    float  readAt (int slot, int idx, int ch) const;
    void   updateTail();
    void   publishUi();

    void   processChain (juce::AudioBuffer<float>& buffer, int nch, int ns);
    void   closeWindow (int len, double rEff, float fb);
    int    launchChain (int len, double rEff, float fb, bool alignPrev, int prevLen);
    void   startChainRep (int index, int rep, double gain, double rEff, float fb);
    void   retireChain (int index);
    int    allocChain();
    float  ringRead (int start, double offset, int ch) const noexcept;
    double chainXfade (double dur) const noexcept;
    double chainMinRep (int len) const noexcept;
    int    periodFloor() const noexcept;
    double chainTailSeconds() const;

    Settings  settings;
    Transport transport;
    GraphicEQ eq;

    Gen   gens[kNumGenBuffers];
    Voice voices[kMaxVoices];

    juce::AudioBuffer<float> ring;   // CHAIN only: the dry input, continuously recorded
    Chain chains[kMaxChains];
    int   ringLen = 0, ringWrite = 0, chainOrder = 0;
    juce::int64 ringClock = 0;
    juce::int64 dirChangeClock = 0;
    juce::int64 nonUnityClock = 0;
    int   prevWindowLen = 0, prevChain = -1, prevChainOrder = 0;   // 0: nothing to hand over from
    float windowPeak = 0.0f;
    int   windowEnd = 0;   // the open window's length once it is too close to closing to move
    double ratePow[kMaxChainReps + 1] {};

    double sr = 44100.0;
    int    numChannels = 2;
    int    maxLen = 0;
    int    minPeriod = 1;

    int    genCounter = 0;
    int    curSlot = 0;
    int    n = 0;
    int    periodLen = 1;
    int    spawnOrder = 0;

    double tLatched = 0.0, tTarget = 0.0, tEff = 0.0;
    double lastBend = 1.0;
    double fallbackBpm = 120.0;

    int    forceFadeCounter = 0;
    bool   nonUnitySeen = false;
    bool   lastSpawnFadedOut = false;
    bool   timeChangedSeen = false;
    bool   tapeAnchor = true;
    bool   forceBoundary = false;
    Spacing lastSpacing = Spacing::Grid;
    bool   dirChangedSeen = false;
    Direction lastDirection = Direction::Forward;

    bool   syncActive = false;
    double divPpq = 1.0, lastDivPpq = 1.0;
    double ppqPerSample = 0.0, ppqBlockStart = 0.0, expectedPpq = 0.0, nextBoundaryPpq = 0.0;

    bool   wasRunning = false;
    bool   posValid = false;
    double expectedTimeSec = 0.0;
    float  lastWetOut[2] {};
    float  declickVal[2] {};
    int    declickLeft = 0, declickLen = 0;

    int    clipHold = 0;
    bool   overrun = false;
    int    peakVoices = 0;

    juce::SmoothedValue<double, juce::ValueSmoothingTypes::Multiplicative> speedSm { 1.0 };
    juce::SmoothedValue<double> bendGoal { 0.0 };
    juce::SmoothedValue<float>  fbSm { 0.5f }, drySm { 1.0f }, wetSm { 0.5f };
    juce::SmoothedValue<float>  clipSm { kClipThreshold };

    std::atomic<double> tailSeconds { 1.0 };
    std::atomic<double> uiPeriodMs { 500.0 };
    std::atomic<double> uiEffTimeMs { 500.0 };
    std::atomic<double> uiRepMs { 500.0 };
    std::atomic<double> uiBpm { 120.0 };
    std::atomic<int>    uiVoices { 0 };
    std::atomic<bool>   uiClipping { false };
    std::atomic<float>  uiVoiceElapsed[kMaxUiTaps] {};
    std::atomic<float>  uiVoiceDuration[kMaxUiTaps] {};
    std::atomic<float>  uiVoiceEnv[kMaxUiTaps] {};
};

} // namespace vspd
