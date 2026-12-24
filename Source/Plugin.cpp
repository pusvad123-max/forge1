#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
using namespace juce;
using APVTS = AudioProcessorValueTreeState;

struct Forge : AudioProcessor {
    static APVTS::ParameterLayout layout() {
        auto f = [](const char* id, const char* name, float lo, float hi, float def) {
            return std::make_unique<AudioParameterFloat>(ParameterID{id, 1}, name, lo, hi, def); };
        return { f("drive", "Drive", 0, 100, 25), f("tone", "Tone", 500, 20000, 20000),
                 f("mix", "Mix", 0, 100, 100), f("out", "Output", -24, 12, 0), f("bass", "Bass + Sub", 0, 100, 0),
                 std::make_unique<AudioParameterChoice>(ParameterID{"mode", 1}, "Mode", StringArray{"SOFT", "HARD", "BIT"}, 0) };
    }
    APVTS state{*this, nullptr, "state", layout()};
    dsp::Oversampling<float> os{2, 2, dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true, true};
    dsp::DryWetMixer<float> mixer{64};
    dsp::FirstOrderTPTFilter<float> tone;
    SmoothedValue<float> gain, level, boost;
    using Band = dsp::ProcessorDuplicator<dsp::IIR::Filter<float>, dsp::IIR::Coefficients<float>>;
    Band bass, sub;

    void updateLows(float amount) {
        using C = dsp::IIR::ArrayCoefficients<float>;
        const auto sr = getSampleRate();
        *bass.state = C::makeLowShelf(sr, 120.0f, 0.7f, Decibels::decibelsToGain(amount * 9.0f));
        *sub.state = C::makePeakFilter(sr, 50.0f, 1.0f, Decibels::decibelsToGain(amount * 6.0f));
    }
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
        boost.reset(sr, 0.05); boost.setCurrentAndTargetValue(get("bass") / 100.0f);
        updateLows(boost.getCurrentValue());
        bass.prepare(spec); sub.prepare(spec);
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

        boost.setTargetValue(get("bass") / 100.0f);
        updateLows(boost.skip(buffer.getNumSamples()));
        bass.process(dsp::ProcessContextReplacing<float>(block));
        sub.process(dsp::ProcessContextReplacing<float>(block));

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

struct Look : LookAndFeel_V4 {
    Look() {
        setColour(Slider::textBoxOutlineColourId, Colours::transparentBlack);
        setColour(Slider::textBoxTextColourId, Colours::white);
    }
    void drawRotarySlider(Graphics& g, int x, int y, int w, int h, float v, float a0, float a1, Slider&) override {
        const float r = jmin(w, h) / 2.0f - 5.0f, cx = x + w / 2.0f, cy = y + h / 2.0f, a = a0 + v * (a1 - a0);
        Path back, fill;
        back.addCentredArc(cx, cy, r, r, 0, a0, a1, true);
        fill.addCentredArc(cx, cy, r, r, 0, a0, a, true);
        g.setColour(Colour(0xff3a3338)); g.strokePath(back, PathStrokeType(4.0f));
        g.setColour(Colour(0xffffa51f)); g.strokePath(fill, PathStrokeType(4.0f));
        g.setColour(Colours::white);
        g.drawLine({cx, cy, cx + std::sin(a) * (r - 4), cy - std::cos(a) * (r - 4)}, 2.5f);
    }
};

struct Editor : AudioProcessorEditor, Timer {
    Forge& p;
    Look look;
    Slider drive, knobs[4];
    std::unique_ptr<APVTS::SliderAttachment> driveLink, links[4];
    TextButton modes[3];
    std::unique_ptr<ParameterAttachment> modeLink;

    Editor(Forge& f) : AudioProcessorEditor(f), p(f) {
        setLookAndFeel(&look);
        drive.setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
        drive.setTextBoxStyle(Slider::NoTextBox, false, 0, 0);
        drive.setAlpha(0.0f); // невидимая ручка поверх пушки
        addAndMakeVisible(drive);
        driveLink = std::make_unique<APVTS::SliderAttachment>(p.state, "drive", drive);

        const char* ids[] = {"bass", "tone", "mix", "out"};
        for (int i = 0; i < 4; ++i) {
            knobs[i].setSliderStyle(Slider::RotaryHorizontalVerticalDrag);
            knobs[i].setTextBoxStyle(Slider::TextBoxBelow, false, 80, 18);
            addAndMakeVisible(knobs[i]);
            links[i] = std::make_unique<APVTS::SliderAttachment>(p.state, ids[i], knobs[i]);
            knobs[i].setNumDecimalPlacesToDisplay(i == 3 ? 1 : 0);
        }
        const char* names[] = {"SOFT", "HARD", "BIT"};
        for (int i = 0; i < 3; ++i) {
            modes[i].setButtonText(names[i]);
            modes[i].setColour(TextButton::buttonColourId, Colour(0xff241f23));
            modes[i].setColour(TextButton::buttonOnColourId, Colour(0xffd98a10));
            modes[i].onClick = [this, i] { modeLink->setValueAsCompleteGesture((float) i); };
            addAndMakeVisible(modes[i]);
        }
        modeLink = std::make_unique<ParameterAttachment>(*p.state.getParameter("mode"), [this](float v) {
            for (int i = 0; i < 3; ++i) modes[i].setToggleState(i == roundToInt(v), dontSendNotification); });
        modeLink->sendInitialUpdate();
        setSize(800, 500);
        startTimerHz(30);
    }
    ~Editor() override { setLookAndFeel(nullptr); }
    void timerCallback() override { repaint(); }
    void resized() override {
        for (int i = 0; i < 3; ++i) modes[i].setBounds(520 + i * 88, 18, 80, 28);
        drive.setBounds(200, 70, 400, 290);
        for (int i = 0; i < 4; ++i) knobs[i].setBounds(110 + i * 160, 390, 100, 100);
    }
    void paint(Graphics& g) override {
        const float heat = (float) drive.getValue() / 100.0f;
        float peak = 0;
        for (auto& s : p.scope) peak = jmax(peak, std::abs(s.load()));
        const Colour accent = Colour(0xffffa51f).interpolatedWith(Colour(0xffff2038), heat);

        g.fillAll(Colour(0xff131014));
        g.setColour(Colours::white.withAlpha(0.05f));
        for (int x = 0; x < 800; x += 40) g.drawVerticalLine(x, 60.0f, 380.0f);
        for (int y = 60; y <= 380; y += 40) g.drawHorizontalLine(y, 0.0f, 800.0f);
        g.setGradientFill(ColourGradient(accent.withAlpha(heat * 0.45f), 400, 210, Colours::transparentBlack, 800, 210, true));
        g.fillRect(0, 60, 800, 320);

        // волна
        Path wave;
        const int start = p.pos.load();
        for (int i = 0; i < 256; ++i) {
            float x = i * 800.0f / 255.0f;
            float y = 225.0f - jlimit(-1.0f, 1.0f, p.scope[(start + i) % 256].load()) * 110.0f;
            i == 0 ? wave.startNewSubPath(x, y) : wave.lineTo(x, y);
        }
        g.setColour(accent.withAlpha(0.3f)); g.strokePath(wave, PathStrokeType(2.0f));

        // шкала
        const float a0 = -2.3f, a1 = 2.3f;
        Path back, fill;
        back.addCentredArc(400, 220, 150, 150, 0, a0, a1, true);
        fill.addCentredArc(400, 220, 150, 150, 0, a0, a0 + heat * (a1 - a0), true);
        g.setColour(Colour(0xff3a3338)); g.strokePath(back, PathStrokeType(6.0f));
        g.setColour(accent); g.strokePath(fill, PathStrokeType(6.0f));
        for (int i = 0; i <= 20; ++i) {
            float a = a0 + i * (a1 - a0) / 20.0f;
            g.setColour(Colours::white.withAlpha(0.6f));
            g.drawLine(400 + std::sin(a) * 134, 220 - std::cos(a) * 134,
                       400 + std::sin(a) * 142, 220 - std::cos(a) * 142, 1.5f);
        }

        drawCannon(g, -peak * heat * 14.0f, heat, peak);

        g.setColour(Colours::white);
        g.setFont(FontOptions(28.0f, Font::bold));
        g.drawText(String::fromUTF8("\xd0\xa6\xd0\x90\xd0\xa0\xd0\xac\x2d\xd0\x9f\xd0\xa3\xd0\xa8\xd0\x9a\xd0\x90"), 24, 16, 340, 32, Justification::left);
        g.setFont(FontOptions(52.0f, Font::bold));
        g.drawText(String(roundToInt(heat * 100)) + "%", 300, 282, 200, 56, Justification::centred);
        g.setFont(FontOptions(14.0f, Font::bold));
        g.setColour(accent);
        g.drawText(heat < 0.05f ? "COLD" : heat < 0.5f ? "LOADING" : heat < 0.85f ? "FIRE" : "FULL POWER",
                   300, 340, 200, 20, Justification::centred);
        g.setColour(Colours::white.withAlpha(0.7f));
        const char* labels[] = {"BASS + SUB", "TONE", "MIX", "OUTPUT"};
        for (int i = 0; i < 4; ++i) g.drawText(labels[i], 110 + i * 160, 374, 100, 18, Justification::centred);
    }
    void drawCannon(Graphics& g, float kick, float heat, float peak) {
        const Colour bronze(0xff8f6a3a), light(0xffd2a866), dark(0xff3b2a1a);
        // ствол смотрит вправо, отдача сдвигает его назад
        Path barrel;
        barrel.startNewSubPath(270 + kick, 175); barrel.lineTo(520 + kick, 188);
        barrel.lineTo(520 + kick, 232); barrel.lineTo(270 + kick, 245); barrel.closeSubPath();
        g.setGradientFill(ColourGradient(light, 400, 175, dark, 400, 245, false));
        g.fillPath(barrel);
        g.fillEllipse(250 + kick, 190, 36, 40);
        for (float x : {274.0f, 300.0f, 370.0f, 440.0f, 505.0f}) {
            g.setColour(bronze); g.fillRoundedRectangle(x + kick, 171 + (x - 270) * 0.05f, 11, 78 - (x - 270) * 0.1f, 4);
        }
        g.setColour(light); g.fillRoundedRectangle(518 + kick, 180, 18, 60, 5);
        g.setColour(dark); g.fillEllipse(529 + kick, 190, 12, 40);
        // лафет и колесо
        g.setColour(Colour(0xff5d2a22)); g.fillRoundedRectangle(265, 232, 190, 34, 8);
        g.setColour(dark); g.fillEllipse(290, 215, 90, 90);
        g.setColour(light); g.drawEllipse(294, 219, 82, 82, 5);
        for (int i = 0; i < 6; ++i) {
            float a = i * MathConstants<float>::pi / 3;
            g.drawLine(335, 260, 335 + std::sin(a) * 40, 260 - std::cos(a) * 40, 4);
        }
        g.fillEllipse(325, 250, 20, 20);
        // ядра
        g.setColour(Colour(0xff777078));
        for (auto pt : {Point<float>(430, 266), {466, 266}, {448, 238}}) g.fillEllipse(pt.x, pt.y, 34, 34);
        // вспышка
        const float flash = heat * peak;
        if (flash > 0.15f) {
            Path star;
            star.addStar({565 + kick, 210}, 11, 14 * flash, 55 * flash);
            g.setColour(Colour(0xffffc23a)); g.fillPath(star);
        }
    }
};
AudioProcessorEditor* Forge::createEditor() { return new Editor(*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Forge(); }
