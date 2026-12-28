#include "PluginProcessor.h"
#include "testing/Presets.h"

static void scenario(VarispeedDelayProcessor& p)
{
    kit::presetTests(p, juce::File::getCurrentWorkingDirectory().getChildFile("partial.xml"));
}

int main(int argc, char** argv)
{
    return kit::tests<VarispeedDelayProcessor>(argc, argv, scenario);
}
