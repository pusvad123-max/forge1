#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;

struct Forge : AudioProcessor {
    static APVTS::ParameterLayout layout() {
        auto f = [](const char* id, const char* name, float lo, float hi, float def) {
            return std::make_unique<AudioParameterFloat>(ParameterID{id, 1}, name, lo, hi, def); };
        return { f("drive", "Drive", 0, 100, 25), f("tone", "Tone", 500, 20000, 20000),
                 f("mix", "Mix", 0, 100, 100), f("out", "Output", -24, 12, 0),
                 std::make_unique<AudioParameterChoice>(ParameterID{"mode", 1}, "Mode", StringArray{"SOFT", "HARD", "BIT"}, 0) };
    }
    APVTS state{*this, nullptr, "state", layout()};
    dsp::Oversampling<float> os{2, 2, dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, true};
    dsp::DryWetMixer<float> mixer{64};
    dsp::FirstOrderTPTFilter<float> tone;
    SmoothedValue<float> gain, level;
    std::atomic<float> scope[256]{};
    std::atomic<int> pos{0};
    int count = 0;

    Forge() : AudioProcessor(BusesProperties().withInput("In", AudioChannelSet::stereo())
                                              .withOutput("Out", AudioChannelSet::stereo())) {}
    float get(const char* id) { return state.getRawParameterValue(id)->load(); }

    void prepareToPlay(double sr, int block) override {
        dsp::ProcessSpec spec{sr, (uint32) block, 2};
        os.initProcessing((size_t) block); os.reset();
        mixer.prepare(spec); mixer.setWetLatency(os.getLatencyInSamples());
        tone.prepare(spec);
        setLatencySamples(roundToInt(os.getLatencyInSamples()));
        gain.reset(sr * 4, 0.02); level.reset(sr, 0.02);
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported(const BusesLayout& l) const override {
        return l.getMainOutputChannelSet() == AudioChannelSet::stereo()
            && l.getMainInputChannelSet() == AudioChannelSet::stereo(); }

    void processBlock(AudioBuffer<float>& buffer, MidiBuffer&) override {
        ScopedNoDenormals noDenormals;
        dsp::AudioBlock<float> block(buffer);
        mixer.setWetMixProportion(get("mix") / 100.0f);
        mixer.pushDrySamples(block);

        const int mode = (int) get("mode");
        const float amount = get("drive") / 100.0f;
        gain.setTargetValue(Decibels::decibelsToGain(amount * 30.0f));
        auto up = os.processSamplesUp(block);
        for (size_t i = 0; i < up.getNumSamples(); ++i) {
            const float g = gain.getNextValue();
            for (size_t c = 0; c < up.getNumChannels(); ++c) {
                float x = up.getSample((int) c, (int) i) * g;
                if (mode == 0) x = std::tanh(x);
                else if (mode == 1) x = jlimit(-0.8f, 0.8f, x);
                else {
                    const float steps = std::pow(2.0f, 11.0f - 9.0f * amount);
                    x = std::round(jlimit(-1.0f, 1.0f, x) * steps) / steps;
                }
                up.setSample((int) c, (int) i, x / std::sqrt(g)); // компенсация громкости
            }
        }
        os.processSamplesDown(block);

        tone.setCutoffFrequency(jmin(get("tone"), (float) getSampleRate() * 0.45f));
        tone.process(dsp::ProcessContextReplacing<float>(block));
        mixer.mixWetSamples(block);

        level.setTargetValue(Decibels::decibelsToGain(get("out")));
        level.applyGain(buffer, buffer.getNumSamples());

        for (int i = 0; i < buffer.getNumSamples(); ++i)
            if (++count >= 8) { count = 0; int p = pos.load(); scope[p] = buffer.getSample(0, i); pos = (p + 1) % 256; }
    }

    AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const String getName() const override { return "Forge"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const String getProgramName(int) override { return {}; }
    void changeProgramName(int, const String&) override {}
    void getStateInformation(MemoryBlock& d) override {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary(*xml, d); }
    void setStateInformation(const void* d, int n) override {
        if (auto xml = getXmlFromBinary(d, n)) state.replaceState(ValueTree::fromXml(*xml)); }
};

struct Editor : AudioProcessorEditor, Timer {
    Forge& p;
    Slider knobs[4];
    Label labels[4];
    std::unique_ptr<APVTS::SliderAttachment> links[4];
    ComboBox mode;
    std::unique_ptr<APVTS::ComboBoxAttachment> modeLink;

    Editor(Forge& f) : AudioProcessorEditor(f), p(f) {
        const char* ids[] = {"drive", "tone", "mix", "out"};
        const char* names[] = {"DRIVE", "TONE, Hz", "MIX, %", "OUTPUT, dB"};
        for (int i = 0; i < 4; ++i) {
            auto& k = knobs[i];
            k.setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle(Slider::TextBoxBelow, false, 80, 18);
            k.setColour(Slider::rotarySliderFillColourId, Colours::orange);
            addAndMakeVisible(k);
            links[i] = std::make_unique<APVTS::SliderAttachment>(p.state, ids[i], k);
            k.setNumDecimalPlacesToDisplay(i == 3 ? 1 : 0);
            labels[i].setText(names[i], dontSendNotification);
            labels[i].setJustificationType(Justification::centred);
            addAndMakeVisible(labels[i]);
        }
        mode.addItemList({"SOFT", "HARD", "BIT"}, 1);
        addAndMakeVisible(mode);
        modeLink = std::make_unique<APVTS::ComboBoxAttachment>(p.state, "mode", mode);
        setSize(560, 400);
        startTimerHz(30);
    }
    void timerCallback() override { repaint(); }
    void resized() override {
        mode.setBounds(430, 15, 110, 26);
        knobs[0].setBounds(30, 90, 200, 220); labels[0].setBounds(30, 310, 200, 20);
        for (int i = 1; i < 4; ++i) {
            int x = 250 + (i - 1) * 100;
            knobs[i].setBounds(x, 265, 90, 100); labels[i].setBounds(x, 365, 90, 20);
        }
    }
    void paint(Graphics& g) override {
        const float heat = (float) knobs[0].getValue() / 100.0f;
        g.fillAll(Colour(0xff161316));
        g.setGradientFill(ColourGradient(Colours::orangered.withAlpha(heat * 0.6f), 130, 200,
                                         Colours::transparentBlack, 420, 200, true));
        g.fillAll();
        g.setColour(Colours::white);
        g.setFont(FontOptions(30.0f, Font::bold));
        g.drawText("FORGE", 24, 12, 200, 32, Justification::left);
        Rectangle<float> screen(250, 60, 290, 190);
        g.setColour(Colour(0xff0b090b)); g.fillRoundedRectangle(screen, 10);
        Path wave;
        const int start = p.pos.load();
        for (int i = 0; i < 256; ++i) {
            float x = screen.getX() + i * screen.getWidth() / 255.0f;
            float y = screen.getCentreY() - jlimit(-1.0f, 1.0f, p.scope[(start + i) % 256].load()) * 85.0f;
            i == 0 ? wave.startNewSubPath(x, y) : wave.lineTo(x, y);
        }
        g.setColour(Colours::yellow.interpolatedWith(Colours::red, heat));
        g.strokePath(wave, PathStrokeType(2.0f));
    }
};
AudioProcessorEditor* Forge::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Forge(); }
