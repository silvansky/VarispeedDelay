#include "PluginProcessor.h"
#include "testing/Presets.h"

static void checkMix (VarispeedDelayProcessor& p, int spacing)
{
    kit::set (p, pid::timeMs, 10.0f);
    kit::set (p, pid::spacing, static_cast<float> (spacing));
    kit::set (p, pid::feedback, 0.0f);
    kit::set (p, pid::dry, 0.25f);
    kit::set (p, pid::wet, 0.75f);
    kit::prepare (p, 48000, 512);

    // GRID and TAPE have a one-buffer floor. CHAIN keeps the requested 10 ms.
    const int delay = spacing == 2 ? 480 : 512;
    const auto input = [] (int ch, int i)
    {
        if (i < 0) return 0.0f;
        return (ch == 0 ? 1.0f : -0.5f) * static_cast<float> (1 + i % 23) / 64.0f;
    };

    juce::MidiBuffer midi;
    int offset = 0;
    for (int n : { 1, 127, 351, 1, 32, 1, 512, 64, 127, 512 })
    {
        juce::AudioBuffer<float> block (2, n);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
                block.setSample (ch, i, input (ch, offset + i));

        const auto activity = kit::measureHeap ([&] { p.processBlock (block, midi); });
        const auto where = "Spacing " + juce::String (spacing) + " block at " + juce::String (offset);
        kit::checkHeap (activity, where);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < n; ++i)
            {
                const int t = offset + i;
                const float expected = 0.25f * input (ch, t) + 0.75f * input (ch, t - delay);
                if (! (std::abs (block.getSample (ch, i) - expected) < 1.0e-5f))
                    kit::check (false, where + " mix ch=" + juce::String (ch) + " sample=" + juce::String (i)
                                + " got=" + juce::String (block.getSample (ch, i)) + " expected=" + juce::String (expected));
            }
        offset += n;
    }
    p.releaseResources();
}

static void scenario(VarispeedDelayProcessor& p)
{
    kit::presetTests(p, juce::File::getCurrentWorkingDirectory().getChildFile("partial.xml"));
    for (int spacing : { 1, 2, 0 })
        checkMix (p, spacing);
    auto& engine = p.getEngine();
    kit::check (engine.getGenWritten (0) > 0, "Empty reset fixture");
    engine.reset();
    kit::check (engine.getGenWritten (0) == 0 && ! engine.isGenCleared (0),
                "Restart must invalidate generations without clearing 20-second buffers");
}

int main(int argc, char** argv)
{
    return kit::tests<VarispeedDelayProcessor>(argc, argv, scenario);
}
