#include <juce_audio_utils/juce_audio_utils.h>

static juce::String U (const char* s) { return juce::String::fromUTF8 (s); }

struct Def { const char* id; const char* name; float lo, hi, def; const char* unit; };

// Первые 4 ручки основные, остальные открываются кнопкой
static const Def defs[] = {
    {"room",   "Комната",          0, 30, 10, " дБ"},
    {"comp",   "Компрессия",       0, 100, 50, " %"},
    {"bright", "Яркость",         -6, 9, 2, " дБ"},
    {"out",    "Громкость",      -12, 18, 4, " дБ"},
    {"hp",     "Срез низа",       40, 160, 90, " Гц"},
    {"warm",   "Теплота",         -6, 6, 0, " дБ"},
    {"mud",    "Гул 300 Гц",     -12, 0, -3, " дБ"},
    {"gate",   "Порог шума",     -80, -20, -50, " дБ"},
    {"ess",    "Де-эссер",         0, 12, 6, " дБ"},
    {"essf",   "Частота «С»",   4000, 9000, 6500, " Гц"},
    {"esst",   "Порог «С»",      -45, -10, -28, " дБ"},
    {"ratio",  "Ratio",            1, 8, 3, ":1"},
    {"att",    "Атака",            1, 50, 8, " мс"},
    {"rel",    "Восстановление",  30, 500, 120, " мс"},
    {"air",    "Воздух",          -6, 9, 2, " дБ"},
    {"ceil",   "Потолок",         -6, 0, -1, " дБ"}
};
static constexpr int N = (int) std::size (defs);
enum { ROOM, COMP, BRIGHT, OUT, HP, WARM, MUD, GATE, ESS, ESSF, ESST, RATIO, ATT, REL, AIR, CEIL };

class Proc : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState apvts;
    std::atomic<float> level { 0.0f };

    Proc() : AudioProcessor (BusesProperties()
                 .withInput ("In", juce::AudioChannelSet::stereo(), true)
                 .withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
             apvts (*this, nullptr, "state", layout())
    {
        for (int i = 0; i < N; ++i) raw[i] = apvts.getRawParameterValue (defs[i].id);
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (auto& d : defs)
            l.add (std::make_unique<juce::AudioParameterFloat> (
                juce::ParameterID { d.id, 1 }, U (d.name), d.lo, d.hi, d.def));
        return l;
    }

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        auto i = b.getMainInputChannels(), o = b.getMainOutputChannels();
        return (i == 1 || i == 2) && (o == 1 || o == 2) && i <= o;
    }

    void prepareToPlay (double s, int) override
    {
        sr = s;
        for (auto* f : { &hp, &warm, &mud, &ess, &pres, &air }) f->reset();
        det = essEnv = gateDb = 0.0f; compEnv = 0.0f; lim = 1.0f;
    }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals noDenormals;
        float p[N];
        for (int i = 0; i < N; ++i) p[i] = raw[i]->load();

        using C = juce::IIRCoefficients;
        auto g = [] (float db) { return juce::Decibels::decibelsToGain (db, -120.0f); };
        auto t = [this] (float ms) { return (float) std::exp (-1.0 / (ms * 0.001 * sr)); };
        const double top = sr * 0.4;

        hp.setCoefficients (C::makeHighPass (sr, p[HP], 0.707));
        warm.setCoefficients (C::makePeakFilter (sr, 180.0, 0.8, g (p[WARM])));
        mud.setCoefficients (C::makePeakFilter (sr, 300.0, 1.0, g (p[MUD])));
        ess.setCoefficients (C::makeBandPass (sr, juce::jmin ((double) p[ESSF], top), 1.5));
        pres.setCoefficients (C::makePeakFilter (sr, 4000.0, 0.9, g (p[BRIGHT])));
        air.setCoefficients (C::makeHighShelf (sr, juce::jmin (10000.0, top), 0.707, g (p[AIR])));

        const float detR = t (60), open = t (2), close = t (150), essR = t (50),
                    att = t (p[ATT]), rel = t (p[REL]), limR = t (60),
                    thr = -0.4f * p[COMP], outG = g (p[OUT]), ceil = g (p[CEIL]);

        const int ins = getTotalNumInputChannels(), outs = getTotalNumOutputChannels();
        float peak = 0.0f;

        for (int n = 0; n < buf.getNumSamples(); ++n)
        {
            float x = 0.0f;
            const float l = buf.getSample (0, n), r = ins > 1 ? buf.getSample (1, n) : 0.0f;
            // если микрофон пишет только в один канал, громкость не теряется
            x = (l != 0.0f && r != 0.0f) ? 0.5f * (l + r) : l + r;

            x = hp.processSingleSampleRaw (x);
            x = warm.processSingleSampleRaw (x);
            x = mud.processSingleSampleRaw (x);

            det = juce::jmax (std::abs (x), det * detR);
            float target = juce::jlimit (-p[ROOM], 0.0f, juce::Decibels::gainToDecibels (det, -120.0f) - p[GATE]);
            gateDb = target + (gateDb - target) * (target > gateDb ? open : close);
            x *= g (gateDb);

            float s = ess.processSingleSampleRaw (x);
            essEnv = juce::jmax (std::abs (s), essEnv * essR);
            float red = juce::jlimit (0.0f, p[ESS], juce::Decibels::gainToDecibels (essEnv, -120.0f) - p[ESST]);
            x -= s * (1.0f - g (-red));

            const float ax = std::abs (x);
            compEnv = ax + (compEnv - ax) * (ax > compEnv ? att : rel);
            float compDb = juce::Decibels::gainToDecibels (compEnv, -120.0f);
            x *= g (-juce::jmax (0.0f, compDb - thr) * (1.0f - 1.0f / p[RATIO]));

            x = pres.processSingleSampleRaw (x);
            x = air.processSingleSampleRaw (x) * outG;

            float need = std::abs (x) > ceil ? ceil / std::abs (x) : 1.0f;
            lim = need < lim ? need : need + (lim - need) * limR;
            x *= lim;

            peak = juce::jmax (peak, std::abs (x));
            for (int c = 0; c < outs; ++c) buf.setSample (c, n, x);
        }
        level = peak;
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "AM8 Vocal"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& m) override
    {
        if (auto xml = apvts.copyState().createXml()) copyXmlToBinary (*xml, m);
    }
    void setStateInformation (const void* d, int size) override
    {
        if (auto xml = getXmlFromBinary (d, size)) apvts.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    std::atomic<float>* raw[N] {};
    juce::IIRFilter hp, warm, mud, ess, pres, air;
    double sr = 44100.0;
    float det = 0, essEnv = 0, gateDb = 0, compEnv = 0, lim = 1;
};

struct Look : juce::LookAndFeel_V4
{
    Look()
    {
        setColour (juce::Slider::textBoxTextColourId, juce::Colour (0xffc9cbe0));
        setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xff24263a));
        setColour (juce::TextButton::buttonColourId, juce::Colour (0xff24263a));
    }

    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                           float a0, float a1, juce::Slider&) override
    {
        auto r = juce::Rectangle<int> (x, y, w, h).toFloat().reduced (8);
        auto c = r.getCentre();
        float rad = juce::jmin (r.getWidth(), r.getHeight()) * 0.5f;
        float a = a0 + pos * (a1 - a0);

        auto arc = [&] (float to, juce::Colour col)
        {
            juce::Path path;
            path.addCentredArc (c.x, c.y, rad, rad, 0, a0, to, true);
            g.setColour (col);
            g.strokePath (path, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved,
                                                      juce::PathStrokeType::rounded));
        };
        arc (a1, juce::Colour (0xff2e3048));
        arc (a, juce::Colour (0xff8b7cff));

        float k = rad - 8;
        g.setGradientFill ({ juce::Colour (0xff34364f), c.x, c.y - k,
                             juce::Colour (0xff1c1d2c), c.x, c.y + k, false });
        g.fillEllipse (c.x - k, c.y - k, k * 2, k * 2);
        g.setColour (juce::Colours::white);
        g.drawLine ({ c.getPointOnCircumference (k * 0.45f, a),
                      c.getPointOnCircumference (k * 0.85f, a) }, 2.5f);
    }
};

class Editor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit Editor (Proc& pr) : AudioProcessorEditor (pr), proc (pr)
    {
        setLookAndFeel (&look);
        for (int i = 0; i < N; ++i)
        {
            auto& s = knob[i];
            s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 90, 18);
            addAndMakeVisible (s);
            att[i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, defs[i].id, s);
            const int digits = (i == HP || i == ESSF || i == COMP) ? 0 : 1;
            const auto unit = U (defs[i].unit);
            s.textFromValueFunction = [digits, unit] (double v) { return juce::String (v, digits) + unit; };
            s.updateText();
            s.setDoubleClickReturnValue (true, defs[i].def);

            label[i].setText (U (defs[i].name), juce::dontSendNotification);
            label[i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (label[i]);
        }

        preset.addItemList ({ U ("Голос / стрим"), U ("Пение"), U ("Рэп") }, 1);
        preset.setTextWhenNothingSelected (U ("Пресет"));
        preset.onChange = [this] { apply (preset.getSelectedItemIndex()); };
        addAndMakeVisible (preset);

        more.onClick = [this] { open = ! open; update(); };
        addAndMakeVisible (more);
        update();
        startTimerHz (30);
    }
    ~Editor() override { setLookAndFeel (nullptr); }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff141521));
        g.setColour (juce::Colours::white);
        g.setFont (juce::Font (juce::FontOptions (24.0f, juce::Font::bold)));
        g.drawText ("AM8 VOCAL", 20, 14, 200, 30, juce::Justification::centredLeft);

        juce::Rectangle<float> bar (20, 52, (float) getWidth() - 40, 6);
        g.setColour (juce::Colour (0xff24263a));
        g.fillRoundedRectangle (bar, 3);
        float db = juce::Decibels::gainToDecibels (shown, -60.0f);
        g.setColour (db > -3 ? juce::Colour (0xffff6b6b) : juce::Colour (0xff4fe0b0));
        g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, (db + 60) / 60)), 3);
    }

    void resized() override
    {
        preset.setBounds (getWidth() - 340, 16, 160, 28);
        more.setBounds (getWidth() - 170, 16, 150, 28);
        for (int i = 0; i < N; ++i)
        {
            const bool main = i < 4;
            const int cols = main ? 4 : 6, j = main ? i : i - 4;
            const int w = (getWidth() - 20) / cols, h = main ? 180 : 125;
            const int x = 10 + (j % cols) * w, y = main ? 70 : 265 + (j / cols) * h;
            label[i].setBounds (x, y, w, 20);
            knob[i].setBounds (x, y + 20, w, h - 25);
        }
    }

private:
    void update()
    {
        for (int i = 4; i < N; ++i) { knob[i].setVisible (open); label[i].setVisible (open); }
        more.setButtonText (U (open ? "Простой режим" : "Все настройки"));
        setSize (680, open ? 525 : 265);
    }

    void apply (int k)
    {
        if (k < 0) return;
        for (auto& d : defs) set (d.id, d.def);
        if (k == 1) { set ("comp", 45); set ("bright", 1); set ("air", 3); set ("room", 8); set ("rel", 200); }
        if (k == 2) { set ("comp", 70); set ("ratio", 4); set ("att", 4); set ("rel", 80); set ("bright", 3.5f); set ("hp", 100); }
    }

    void set (const char* id, float v)
    {
        if (auto* p = proc.apvts.getParameter (id)) p->setValueNotifyingHost (p->convertTo0to1 (v));
    }

    void timerCallback() override
    {
        shown = juce::jmax (proc.level.exchange (0.0f), shown * 0.85f);
        repaint (0, 45, getWidth(), 20);
    }

    Proc& proc;
    Look look;
    juce::Slider knob[N];
    juce::Label label[N];
    std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> att[N];
    juce::ComboBox preset;
    juce::TextButton more;
    bool open = false;
    float shown = 0.0f;
};

juce::AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
