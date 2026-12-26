#include <juce_audio_utils/juce_audio_utils.h>

// Version 0.1 : un stutter calé sur le tempo d'Ableton
class BreakIt : public juce::AudioProcessor
{
public:
    BreakIt() : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
        addParameter (stutter = new juce::AudioParameterBool (juce::ParameterID { "stutter", 1 }, "Stutter", false));
        addParameter (division = new juce::AudioParameterChoice (juce::ParameterID { "division", 1 }, "Division",
                                                                 juce::StringArray { "1/8", "1/16", "1/32" }, 1));
    }

    void prepareToPlay (double sampleRate, int) override
    {
        rate = sampleRate;
        ring.setSize (2, (int) (sampleRate * 4));
        ring.clear();
        write = pos = length = 0;
    }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        auto out = l.getMainOutputChannelSet();
        return out == l.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        double bpm = 120.0;
        if (auto* head = getPlayHead())
            if (auto info = head->getPosition())
                bpm = info->getBpm().orFallback (120.0);

        const int size = ring.getNumSamples();
        const int divisions[] = { 8, 16, 32 };
        const int wanted = juce::jlimit (128, size, (int) (rate * 240.0 / bpm / divisions[division->getIndex()]));
        const bool on = stutter->get();
        const int channels = juce::jmin (2, buffer.getNumChannels());

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            if (on)
            {
                if (length != wanted) { length = wanted; pos = 0; }
                const int read = (write - length + pos + size) % size;
                // petit fondu aux bords pour éviter les clics
                const float gain = juce::jmin (1.0f, (float) juce::jmin (pos, length - 1 - pos) / 64.0f);
                for (int ch = 0; ch < channels; ++ch)
                    buffer.setSample (ch, i, ring.getSample (ch, read) * gain);
                pos = (pos + 1) % length;
            }
            else
            {
                length = 0;
                for (int ch = 0; ch < channels; ++ch)
                    ring.setSample (ch, write, buffer.getSample (ch, i));
                write = (write + 1) % size;
            }
        }
    }

    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor (*this); }
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "BREAK IT"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& data) override
    {
        juce::MemoryOutputStream (data, false).writeInt (division->getIndex());
    }
    void setStateInformation (const void* data, int bytes) override
    {
        juce::MemoryInputStream in (data, (size_t) bytes, false);
        *division = in.readInt();
    }

private:
    juce::AudioParameterBool* stutter;
    juce::AudioParameterChoice* division;
    juce::AudioBuffer<float> ring;
    double rate = 44100.0;
    int write = 0, pos = 0, length = 0;
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BreakIt(); }
