#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_dsp/juce_dsp.h>

class StutterAudioProcessor : public juce::AudioProcessor
{
public:
    StutterAudioProcessor();
    ~StutterAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "StutterLab"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState apvts;

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void trigger (int divIndex, double beatSamples);

    double sr = 44100.0;
    int ringSize = 0, writePos = 0;
    std::vector<float> ring[2], frozen[2];

    int sliceBase = 0;          // length of the captured slice (samples)
    float readPos = 0.f;        // playback position inside the slice
    double heldSamples = 0.0;   // time since trigger (for Accel ramp)
    double sinceCapture = 0.0;

    int heldNotes = 0, noteDiv = -1;
    bool wasActive = false, needTrigger = false;

    juce::SmoothedValue<float> activeGain;
    juce::dsp::StateVariableTPTFilter<float> filter;

    std::atomic<float> *pMode, *pRate, *pNoteRate, *pMix, *pGate, *pPitch,
                       *pReverse, *pFade, *pAccel, *pRamp, *pFilter, *pBits;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StutterAudioProcessor)
};
