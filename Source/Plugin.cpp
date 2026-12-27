#include <juce_audio_utils/juce_audio_utils.h>
#include "BinaryData.h"

using Float = juce::AudioParameterFloat;

class BreakIt : public juce::AudioProcessor
{
public:
    juce::AudioParameterBool *stutter, *tape;
    juce::AudioParameterChoice* division;
    Float *length, *sat, *wobble, *pitch, *filter, *width, *mix, *flDepth, *flRate;
    std::atomic<int> trigger { -1 };
    juce::AudioBuffer<float> sample;
    juce::SpinLock lock;
    juce::String samplePath;
    double sampleRateOfFile = 44100.0;

    void load (const juce::File& file)
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        if (reader == nullptr) return;
        const int n = (int) juce::jmin (reader->lengthInSamples, (juce::int64) (reader->sampleRate * 60));
        juce::AudioBuffer<float> data (2, n);
        reader->read (&data, 0, n, 0, true, true);
        const juce::SpinLock::ScopedLockType sl (lock);
        sample = std::move (data);
        sampleRateOfFile = reader->sampleRate;
        samplePath = file.getFullPathName();
        playPos = playEnd = 0.0;
    }
    std::atomic<int> steps { 0x4489 }, current { -1 };   // pas 1, 4, 8, 11, 15

    BreakIt() : AudioProcessor (BusesProperties()
        .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
        addParameter (stutter = new juce::AudioParameterBool (juce::ParameterID { "stutter", 1 }, "Stutter", true));
        addParameter (tape = new juce::AudioParameterBool (juce::ParameterID { "tape", 1 }, "Tape", true));
        addParameter (division = new juce::AudioParameterChoice (juce::ParameterID { "division", 1 }, "Rate",
                                                                 juce::StringArray { "1/8", "1/16", "1/32" }, 1));
        auto add = [this] (const char* id, float lo, float hi, float def)
        {
            auto* p = new Float (juce::ParameterID { id, 1 }, id, lo, hi, def);
            addParameter (p);
            return p;
        };
        length = add ("length", 0.1f, 1.0f, 1.0f);
        sat    = add ("sat",    0.0f, 1.0f, 0.3f);
        wobble = add ("wobble", 0.0f, 1.0f, 0.4f);
        pitch  = add ("pitch",  -12.0f, 12.0f, 0.0f);
        filter = add ("filter", 0.0f, 1.0f, 1.0f);
        width  = add ("width",  0.0f, 2.0f, 1.0f);
        mix    = add ("mix",    0.0f, 1.0f, 1.0f);
        flDepth = add ("flutterDepth", 0.0f, 1.0f, 0.3f);
        flRate  = add ("flutterRate", 4.0f, 20.0f, 9.0f);
    }

    void prepareToPlay (double sampleRate, int) override
    {
        rate = sampleRate;
        ring.setSize (2, (int) (rate * 4));
        wow.setSize (2, (int) (rate * 0.05));
        ring.clear(); wow.clear();
        write = wowWrite = slice = 0;
        phase = t1 = t2 = t3 = 0.0;
        low[0] = low[1] = 0.0f;
    }
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& l) const override
    {
        return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
            && l.getMainInputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        double bpm = 120.0, ppq = 0.0;
        bool playing = false;
        if (auto* head = getPlayHead())
            if (auto info = head->getPosition())
            {
                bpm = info->getBpm().orFallback (120.0);
                ppq = info->getPpqPosition().orFallback (0.0);
                playing = info->getIsPlaying();
            }

        // lecture de la tranche cliquée dans la forme d'onde
        {
            const juce::SpinLock::ScopedTryLockType sl (lock);
            if (sl.isLocked() && sample.getNumSamples() > 0)
            {
                const int slot = trigger.exchange (-1), len = sample.getNumSamples() / 16;
                if (slot >= 0) { playPos = slot * len; playEnd = playPos + len; }
                for (int i = 0; i < buffer.getNumSamples() && playPos < playEnd; ++i, playPos += sampleRateOfFile / rate)
                    for (int ch = 0; ch < 2; ++ch)
                        buffer.addSample (ch, i, sample.getSample (ch, (int) playPos));
            }
        }

        const int size = ring.getNumSamples(), wowSize = wow.getNumSamples();
        const int divisions[] = { 8, 16, 32 };
        const int wanted = juce::jlimit (128, size, (int) (rate * 240.0 / bpm / divisions[division->getIndex()]));
        const double speed = std::pow (2.0, pitch->get() / 12.0);
        const float drive = 1.0f + 5.0f * sat->get();
        const float coeff = 1.0f - std::exp (-juce::MathConstants<float>::twoPi
                              * 200.0f * std::pow (80.0f, filter->get()) / (float) rate);
        const int pattern = steps.load();

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const int step = playing ? (((int) std::floor ((ppq + i * bpm / (60.0 * rate)) * 4.0) % 16) + 16) % 16 : -1;
            const bool active = stutter->get() && step >= 0 && ((pattern >> step) & 1) != 0;
            float dry[2], wet[2];
            for (int ch = 0; ch < 2; ++ch)
                dry[ch] = wet[ch] = buffer.getSample (ch, i);

            if (active)
            {
                if (slice != wanted) { slice = wanted; phase = 0.0; }
                const int pos = (int) phase, end = (int) (slice * length->get());
                const int read = (write - slice + pos + size) % size;
                const float gain = juce::jlimit (0.0f, 1.0f, (float) juce::jmin (pos, end - pos) / 64.0f);
                for (int ch = 0; ch < 2; ++ch)
                    wet[ch] = ring.getSample (ch, read) * gain;
                phase = std::fmod (phase + speed, (double) slice);
            }
            else
            {
                slice = 0;
                for (int ch = 0; ch < 2; ++ch)
                    ring.setSample (ch, write, dry[ch]);
                write = (write + 1) % size;
            }

            // Tape : pleurage lent + tremblement rapide, puis saturation
            t1 = std::fmod (t1 + 0.7 / rate, 1.0);
            t2 = std::fmod (t2 + 6.3 / rate, 1.0);
            const double depth = wobble->get() * 0.003 * rate;
            t3 = std::fmod (t3 + flRate->get() / rate, 1.0);
            const double delay = depth * (1.3 + std::sin (t1 * 6.2831853) + 0.25 * std::sin (t2 * 6.2831853))
                               + flDepth->get() * 0.0006 * rate * (1.0 + std::sin (t3 * 6.2831853));
            double at = wowWrite - delay;
            if (at < 0) at += wowSize;
            const int a = (int) at % wowSize, b = (a + 1) % wowSize;
            const float frac = (float) (at - std::floor (at));

            for (int ch = 0; ch < 2; ++ch)
            {
                wow.setSample (ch, wowWrite, wet[ch]);
                if (tape->get())
                {
                    wet[ch] = wow.getSample (ch, a) * (1.0f - frac) + wow.getSample (ch, b) * frac;
                    wet[ch] = std::tanh (wet[ch] * drive) / std::tanh (drive);
                }
                low[ch] += coeff * (wet[ch] - low[ch]);
                if (filter->get() < 0.999f) wet[ch] = low[ch];
            }
            wowWrite = (wowWrite + 1) % wowSize;

            const float mid = 0.5f * (wet[0] + wet[1]), side = 0.5f * (wet[0] - wet[1]) * width->get();
            wet[0] = mid + side;
            wet[1] = mid - side;
            for (int ch = 0; ch < 2; ++ch)
                buffer.setSample (ch, i, dry[ch] + (wet[ch] - dry[ch]) * mix->get());
            current = step;
        }
    }

    juce::AudioProcessorEditor* createEditor() override;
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
        juce::MemoryOutputStream out (data, false);
        out.writeInt (steps.load());
        for (auto* p : getParameters()) out.writeFloat (p->getValue());
        out.writeString (samplePath);
    }
    void setStateInformation (const void* data, int bytes) override
    {
        juce::MemoryInputStream in (data, (size_t) bytes, false);
        steps = in.readInt();
        for (auto* p : getParameters())
            if (! in.isExhausted()) p->setValueNotifyingHost (in.readFloat());
        const auto path = in.readString();
        if (juce::File::isAbsolutePath (path)) load (juce::File (path));
    }

private:
    juce::AudioBuffer<float> ring, wow;
    double rate = 44100.0, phase = 0.0, t1 = 0.0, t2 = 0.0, t3 = 0.0, playPos = 0.0, playEnd = 0.0;
    float low[2] {};
    int write = 0, wowWrite = 0, slice = 0;
};

struct Knobs : juce::LookAndFeel_V4
{
    juce::Image skin;
    // fait tourner le capuchon du potard, découpé dans l'image
    void drawRotarySlider (juce::Graphics& g, int, int, int w, int h, float value,
                           float, float, juce::Slider& s) override
    {
        juce::Graphics::ScopedSaveState state (g);
        juce::Path cap;
        cap.addEllipse (0.0f, 0.0f, (float) w, (float) h);
        g.reduceClipRegion (cap);
        g.addTransform (juce::AffineTransform::rotation (juce::degreesToRadians (value * 270.0f - 160.0f),
                                                         w * 0.5f, h * 0.5f));
        g.drawImage (skin, juce::Rectangle<float> ((float) -s.getX(), (float) -s.getY(), 951.0f, 531.0f));
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (BreakIt& p) : AudioProcessorEditor (p), proc (p)
    {
        look.skin = juce::ImageCache::getFromMemory (BinaryData::skin_jpg, BinaryData::skin_jpgSize);
        knob (*p.length, 159, 374, 22); knob (*p.sat, 303, 370, 24);    knob (*p.wobble, 433, 370, 24);
        knob (*p.flDepth, 529, 374, 18); knob (*p.flRate, 598, 374, 18);
        knob (*p.width, 442, 486, 21);  knob (*p.pitch, 675, 486, 18);  knob (*p.mix, 822, 486, 18);

        rateBox.addItemList (p.division->choices, 1);
        rateBox.setBounds (54, 356, 59, 35);
        addAndMakeVisible (rateBox);
        rateLink = std::make_unique<juce::ComboBoxParameterAttachment> (*p.division, rateBox);

        filterBox.addItemList ({ "Ouvert", "Doux", "Sombre", "Etouffe" }, 1);
        filterBox.setTextWhenNothingSelected ("Filtre");
        filterBox.setBounds (221, 469, 107, 36);
        filterBox.onChange = [this]
        {
            const float values[] = { 1.0f, 0.75f, 0.5f, 0.25f };
            proc.filter->setValueNotifyingHost (values[juce::jlimit (0, 3, filterBox.getSelectedId() - 1)]);
        };
        addAndMakeVisible (filterBox);

        setSize (951, 531);
        startTimerHz (30);
    }
    ~Editor() override { for (auto* s : sliders) s->setLookAndFeel (nullptr); }

    void paint (juce::Graphics& g) override
    {
        g.drawImage (look.skin, getLocalBounds().toFloat());

        if (proc.sample.getNumSamples() > 0)
        {
            g.setColour (juce::Colour (0xff3b3938));
            g.fillRect (wave);
            g.setColour (juce::Colour (0xffc6eb32));
            const int n = proc.sample.getNumSamples() / wave.getWidth();
            for (int x = 0; x < wave.getWidth() && n > 0; ++x)
            {
                const float v = juce::jmin (1.0f, proc.sample.getMagnitude (x * n, n)) * 48.0f;
                g.fillRect ((float) (wave.getX() + x), wave.getCentreY() - v, 1.0f, v * 2.0f + 1.0f);
            }
            g.setColour (juce::Colours::white.withAlpha (0.5f));
            for (int i = 1; i < 16; ++i)
                g.fillRect (wave.getX() + i * wave.getWidth() / 16, wave.getY(), 1, wave.getHeight());
        }

        for (int i = 0; i < 16; ++i)
        {
            const bool on = ((proc.steps.load() >> i) & 1) != 0;
            g.setColour (juce::Colour (on ? 0xffc6eb32 : 0xff3a3735));
            g.fillRoundedRectangle (step (i).getX() + 10.0f, 213.0f, 32.0f, 5.0f, 2.5f);
            if (i == proc.current.load())
            {
                g.setColour (juce::Colours::white);
                g.drawRoundedRectangle (step (i), 5.0f, 2.0f);
            }
        }
        led (g, stutterLed, proc.stutter->get());
        led (g, tapeLed, proc.tape->get());
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        for (int i = 0; i < 16; ++i)
            if (step (i).contains (e.position)) proc.steps ^= (1 << i);
        if (stutterLed.expanded (8).contains (e.getPosition())) flip (*proc.stutter);
        if (tapeLed.expanded (8).contains (e.getPosition()))    flip (*proc.tape);
        if (e.position.getDistanceFrom ({ 798.0f, 364.0f }) < 66.0f)   // CHAOS
            proc.steps = juce::Random::getSystemRandom().nextInt (0x10000);
        if (wave.contains (e.getPosition()))
            proc.trigger = (e.x - wave.getX()) * 16 / wave.getWidth();
        if (juce::Rectangle<int> (793, 71, 90, 80).contains (e.getPosition())) browse();
        repaint();
    }

private:
    static juce::Rectangle<float> step (int i) { return { (38.0f + i * 100.0f) * 0.56675f, 210.0f, 52.0f, 52.0f }; }
    static void flip (juce::AudioParameterBool& b) { b.setValueNotifyingHost (b.get() ? 0.0f : 1.0f); }
    static void led (juce::Graphics& g, juce::Rectangle<int> r, bool on)
    {
        g.setColour (juce::Colour (on ? 0xffc6eb32 : 0xff45433f));
        g.fillRoundedRectangle (r.toFloat(), 3.0f);
    }
    void browse()
    {
        chooser = std::make_unique<juce::FileChooser> ("Charger un son", juce::File(), "*.wav;*.aif;*.aiff;*.mp3;*.flac");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& c)
                              {
                                  if (c.getResult().existsAsFile()) proc.load (c.getResult());
                                  repaint();
                              });
    }
    void knob (juce::RangedAudioParameter& p, int cx, int cy, int radius)
    {
        auto* s = sliders.add (new juce::Slider (juce::Slider::RotaryVerticalDrag, juce::Slider::NoTextBox));
        s->setLookAndFeel (&look);
        s->setBounds (cx - radius, cy - radius, radius * 2, radius * 2);
        addAndMakeVisible (s);
        links.add (new juce::SliderParameterAttachment (p, *s));
    }
    void timerCallback() override { repaint(); }

    BreakIt& proc;
    Knobs look;
    juce::OwnedArray<juce::Slider> sliders;
    juce::OwnedArray<juce::SliderParameterAttachment> links;
    juce::ComboBox rateBox, filterBox;
    std::unique_ptr<juce::ComboBoxParameterAttachment> rateLink;
    std::unique_ptr<juce::FileChooser> chooser;
    const juce::Rectangle<int> wave { 266, 45, 515, 101 }, stutterLed { 172, 309, 11, 11 }, tapeLed { 255, 306, 15, 15 };
};

juce::AudioProcessorEditor* BreakIt::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BreakIt(); }
