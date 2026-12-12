#include "PluginProcessor.h"

namespace
{
    // slice length in beats (quarter notes) for each rate choice
    const float kBeats[] = { 1.f, 0.5f, 1.f / 3.f, 0.25f, 1.f / 6.f, 0.125f, 1.f / 12.f, 0.0625f };
}

juce::AudioProcessorValueTreeState::ParameterLayout StutterAudioProcessor::createLayout()
{
    using namespace juce;
    AudioProcessorValueTreeState::ParameterLayout l;

    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "mode", 1 }, "Mode",
           StringArray { "MIDI Trigger", "Always On" }, 0));
    l.add (std::make_unique<AudioParameterChoice> (ParameterID { "rate", 1 }, "Rate",
           StringArray { "1/4", "1/8", "1/8T", "1/16", "1/16T", "1/32", "1/32T", "1/64" }, 3));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "noteRate", 1 },
           "MIDI Note Selects Rate (C1-G1)", true));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "mix", 1 }, "Mix",
           NormalisableRange<float> (0.f, 1.f), 1.f));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "gate", 1 }, "Gate",
           NormalisableRange<float> (0.05f, 1.f), 0.85f));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "pitch", 1 }, "Pitch (st)",
           NormalisableRange<float> (-12.f, 12.f, 0.01f), 0.f));
    l.add (std::make_unique<AudioParameterBool> (ParameterID { "reverse", 1 }, "Reverse", false));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "fade", 1 }, "Fade (ms)",
           NormalisableRange<float> (1.f, 50.f, 0.1f, 0.5f), 3.f));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "accel", 1 }, "Accelerate",
           NormalisableRange<float> (0.f, 1.f), 0.f));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "ramp", 1 }, "Ramp Time (beats)",
           NormalisableRange<float> (1.f, 16.f, 0.1f), 4.f));
    l.add (std::make_unique<AudioParameterFloat> (ParameterID { "filter", 1 }, "Filter (LP < 0 > HP)",
           NormalisableRange<float> (-1.f, 1.f, 0.001f), 0.f));
    l.add (std::make_unique<AudioParameterInt> (ParameterID { "bits", 1 }, "Bit Depth", 4, 16, 16));
    return l;
}

StutterAudioProcessor::StutterAudioProcessor()
    : AudioProcessor (BusesProperties()
                        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STATE", createLayout())
{
    pMode     = apvts.getRawParameterValue ("mode");
    pRate     = apvts.getRawParameterValue ("rate");
    pNoteRate = apvts.getRawParameterValue ("noteRate");
    pMix      = apvts.getRawParameterValue ("mix");
    pGate     = apvts.getRawParameterValue ("gate");
    pPitch    = apvts.getRawParameterValue ("pitch");
    pReverse  = apvts.getRawParameterValue ("reverse");
    pFade     = apvts.getRawParameterValue ("fade");
    pAccel    = apvts.getRawParameterValue ("accel");
    pRamp     = apvts.getRawParameterValue ("ramp");
    pFilter   = apvts.getRawParameterValue ("filter");
    pBits     = apvts.getRawParameterValue ("bits");
}

bool StutterAudioProcessor::isBusesLayoutSupported (const BusesLayout& l) const
{
    auto out = l.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::stereo() || out == juce::AudioChannelSet::mono())
           && out == l.getMainInputChannelSet();
}

void StutterAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sr = sampleRate;
    ringSize = (int) (sr * 4.0) + 8;
    for (int c = 0; c < 2; ++c)
    {
        ring[c].assign ((size_t) ringSize, 0.f);
        frozen[c].assign ((size_t) ringSize, 0.f);
    }
    writePos = 0; sliceBase = 0; readPos = 0.f;
    heldNotes = 0; noteDiv = -1; wasActive = false; needTrigger = false;
    activeGain.reset (sr, 0.005);
    activeGain.setCurrentAndTargetValue (0.f);

    juce::dsp::ProcessSpec spec { sr, (juce::uint32) samplesPerBlock, 2 };
    filter.prepare (spec);
    filter.reset();
}

// Copy the last slice of input audio into the "frozen" buffer and restart playback.
void StutterAudioProcessor::trigger (int divIndex, double beatSamples)
{
    int len = (int) (kBeats[juce::jlimit (0, 7, divIndex)] * beatSamples);
    len = juce::jlimit (32, ringSize - 2, len);

    for (int c = 0; c < 2; ++c)
        for (int k = 0; k < len; ++k)
            frozen[c][(size_t) k] = ring[c][(size_t) ((writePos - len + k + ringSize) % ringSize)];

    sliceBase = len;
    readPos = 0.f;
    heldSamples = 0.0;
    sinceCapture = 0.0;
}

void StutterAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const int numCh = juce::jmin (buffer.getNumChannels(), 2);
    const int n = buffer.getNumSamples();

    // --- tempo ---
    double bpm = 120.0;
    if (auto* ph = getPlayHead())
        if (auto pos = ph->getPosition())
            if (auto b = pos->getBpm())
                bpm = *b;
    bpm = juce::jlimit (30.0, 300.0, bpm);
    const double beatSamples = 60.0 / bpm * sr;

    // --- parameters (block-rate) ---
    const bool always   = pMode->load() > 0.5f;
    const bool useNote  = pNoteRate->load() > 0.5f;
    const float mix     = pMix->load();
    const float gate    = pGate->load();
    const float speed   = std::pow (2.f, pPitch->load() / 12.f);
    const bool reverse  = pReverse->load() > 0.5f;
    const float fadeS   = juce::jmax (1.f, pFade->load() * 0.001f * (float) sr);
    const float accel   = pAccel->load();
    const double rampS  = juce::jmax (1.0, (double) pRamp->load() * beatSamples);
    const float fil     = pFilter->load();
    const int bits      = (int) pBits->load();
    const float crush   = bits >= 16 ? 0.f : (float) (1 << (bits - 1));

    const bool filOn = std::abs (fil) > 0.01f;
    if (filOn)
    {
        if (fil < 0.f)
        {
            filter.setType (juce::dsp::StateVariableTPTFilterType::lowpass);
            filter.setCutoffFrequency (20000.f * std::pow (200.f / 20000.f, -fil));
        }
        else
        {
            filter.setType (juce::dsp::StateVariableTPTFilterType::highpass);
            filter.setCutoffFrequency (20.f * std::pow (8000.f / 20.f, fil));
        }
    }

    auto mi = midi.begin();
    const auto miEnd = midi.end();

    for (int i = 0; i < n; ++i)
    {
        // --- MIDI events at this sample ---
        while (mi != miEnd && (*mi).samplePosition <= i)
        {
            auto m = (*mi).getMessage();
            if (m.isNoteOn())
            {
                ++heldNotes;
                needTrigger = true;
                const int d = m.getNoteNumber() - 36;
                noteDiv = (useNote && d >= 0 && d < 8) ? d : -1;
            }
            else if (m.isNoteOff())
                heldNotes = juce::jmax (0, heldNotes - 1);
            else if (m.isAllNotesOff() || m.isAllSoundOff())
                heldNotes = 0;
            ++mi;
        }

        const bool want = always || heldNotes > 0;
        const int div = noteDiv >= 0 ? noteDiv : (int) pRate->load();

        if (want && (! wasActive || needTrigger || (always && sinceCapture >= 4.0 * beatSamples)))
            trigger (div, beatSamples);
        needTrigger = false;
        wasActive = want;
        activeGain.setTargetValue (want ? 1.f : 0.f);
        const float act = activeGain.getNextValue();

        // --- slice geometry (Accel shortens the loop over time) ---
        float wet[2] = { 0.f, 0.f };
        if (sliceBase >= 32)
        {
            const float prog = (float) juce::jmin (1.0, heldSamples / rampS);
            const float L = juce::jmax (32.f, (float) sliceBase * (1.f - accel * 0.875f * prog));
            const float start = (float) sliceBase - L;
            while (readPos >= L) readPos -= L;

            const float endPt = gate * L;
            const float f = juce::jmax (1.f, juce::jmin (fadeS, endPt * 0.5f));
            const float env = readPos >= endPt ? 0.f
                              : juce::jmin (1.f, readPos / f) * juce::jmin (1.f, (endPt - readPos) / f);

            const float idx = reverse ? start + (L - 1.f - readPos) : start + readPos;
            const int i0 = juce::jlimit (0, sliceBase - 1, (int) idx);
            const int i1 = juce::jmin (i0 + 1, sliceBase - 1);
            const float fr = idx - (float) i0;

            for (int c = 0; c < numCh; ++c)
            {
                float s = frozen[c][(size_t) i0] * (1.f - fr) + frozen[c][(size_t) i1] * fr;
                if (filOn) s = filter.processSample (c, s);
                if (crush > 0.f) s = std::round (s * crush) / crush;
                wet[c] = s * env;
            }
            readPos += speed;
            heldSamples += 1.0;
            sinceCapture += 1.0;
        }

        // --- write dry input to ring, then mix output ---
        const float m = mix * act;
        for (int c = 0; c < numCh; ++c)
        {
            float* d = buffer.getWritePointer (c);
            const float dry = d[i];
            ring[c][(size_t) writePos] = dry;
            d[i] = dry * (1.f - m) + wet[c] * m;
        }
        if (++writePos >= ringSize) writePos = 0;
    }
}

juce::AudioProcessorEditor* StutterAudioProcessor::createEditor()
{
    return new juce::GenericAudioProcessorEditor (*this);
}

void StutterAudioProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    if (auto xml = apvts.copyState().createXml())
        copyXmlToBinary (*xml, dest);
}

void StutterAudioProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        if (xml->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new StutterAudioProcessor(); }
