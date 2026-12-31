#include <juce_audio_utils/juce_audio_utils.h>
using namespace juce;

struct Sample { AudioBuffer<float> data; double rate = 44100.0; };
struct Params { std::atomic<float> *decay, *fm, *ratio, *release, *gain, *mode; };

struct Sound : SynthesiserSound {
    bool appliesToNote (int) override { return true; }
    bool appliesToChannel (int) override { return true; }
};

struct Voice : SynthesiserVoice {
    Voice (Sample& s, Params& pp) : smp (s), p (pp) {}
    bool canPlaySound (SynthesiserSound*) override { return true; }

    void startNote (int note, float velocity, SynthesiserSound*, int) override {
        freq = MidiMessage::getMidiNoteInHertz (note);
        pos = phase = modPhase = 0; env = 1; fmEnv = 1; rel = 1; attack = 0;
        level = velocity; released = false;
    }
    void stopNote (float, bool tail) override {
        if (tail) released = true; else clearCurrentNote();
    }
    void pitchWheelMoved (int) override {}
    void controllerMoved (int, int) override {}

    float read (double i, bool loop) const {
        const int n = smp.data.getNumSamples();
        if (loop) { i = std::fmod (i, (double) n); if (i < 0) i += n; }
        else if (i < 0 || i >= n - 1) return 0;
        const int a = (int) i, b = (a + 1) % n;
        const float f = (float) (i - a);
        return smp.data.getSample (0, a) * (1 - f) + smp.data.getSample (0, b) * f;
    }

    void renderNextBlock (AudioBuffer<float>& out, int start, int num) override {
        if (! isVoiceActive()) return;
        const double sr = getSampleRate(), twoPi = MathConstants<double>::twoPi;
        const float decay = p.decay->load();
        const float dk = std::exp (-6.9f / (decay * (float) sr));
        const float fmDk = std::exp (-6.9f / (decay * 0.35f * (float) sr));
        const float relDk = std::exp (-6.9f / (p.release->load() * (float) sr));
        const bool oneShot = p.mode->load() > 0.5f;
        const int n = smp.data.getNumSamples();

        for (int i = start; i < start + num; ++i) {
            const double mod = std::sin (modPhase * twoPi) * p.fm->load() * fmEnv * 0.25;
            float v;
            if (n < 2)        // brak sampla: sinus
                v = (float) std::sin ((phase + mod) * twoPi);
            else if (oneShot) // sample grany z wysokoscia, C5 (72) = oryginal
                v = read (pos + mod * smp.rate / freq, false);
            else              // caly plik to jeden cykl fali
                v = read ((phase + mod) * n, true);

            attack = jmin (1.0f, attack + (float) (1.0 / (0.002 * sr)));
            const float s = v * env * rel * attack * level * p.gain->load() * 0.4f;
            for (int c = 0; c < out.getNumChannels(); ++c) out.addSample (c, i, s);

            phase += freq / sr; phase -= std::floor (phase);
            modPhase += freq * p.ratio->load() / sr; modPhase -= std::floor (modPhase);
            pos += freq / MidiMessage::getMidiNoteInHertz (72) * smp.rate / sr;
            env *= dk; fmEnv *= fmDk; if (released) rel *= relDk;

            if (env * rel < 0.0001f) { clearCurrentNote(); break; }
        }
    }
    Sample& smp; Params& p;
    double freq = 440, pos = 0, phase = 0, modPhase = 0;
    float env = 0, fmEnv = 0, rel = 1, attack = 0, level = 0;
    bool released = false;
};

struct Proc : AudioProcessor {
    AudioProcessorValueTreeState state;
    Sample sample; Params p; Synthesiser synth; String path;

    static AudioProcessorValueTreeState::ParameterLayout layout() {
        auto f = [] (const char* id, const char* name, float lo, float hi, float def) {
            return std::make_unique<AudioParameterFloat> (ParameterID { id, 1 }, name, lo, hi, def);
        };
        return { f ("decay", "Wybrzmiewanie (s)", 0.1f, 10.0f, 3.0f),
                 f ("fm", "Metalicznosc", 0.0f, 2.0f, 0.6f),
                 f ("ratio", "Proporcja FM", 0.5f, 8.0f, 3.5f),
                 f ("release", "Release (s)", 0.05f, 5.0f, 1.0f),
                 f ("gain", "Glosnosc", 0.0f, 1.0f, 0.7f),
                 std::make_unique<AudioParameterChoice> (ParameterID { "mode", 1 }, "Tryb sampla",
                     StringArray { "Jeden cykl fali", "Caly sample" }, 0) };
    }
    Proc() : AudioProcessor (BusesProperties().withOutput ("Out", AudioChannelSet::stereo(), true)),
             state (*this, nullptr, "S", layout()) {
        auto g = [this] (const char* id) { return state.getRawParameterValue (id); };
        p = { g ("decay"), g ("fm"), g ("ratio"), g ("release"), g ("gain"), g ("mode") };
        synth.addSound (new Sound());
        for (int i = 0; i < 16; ++i) synth.addVoice (new Voice (sample, p));
    }
    bool load (const File& file) {
        AudioFormatManager fm; fm.registerBasicFormats();
        std::unique_ptr<AudioFormatReader> r (fm.createReaderFor (file));
        if (r == nullptr || r->lengthInSamples < 2) return false;
        const int len = (int) jmin (r->lengthInSamples, (int64) (r->sampleRate * 20));
        AudioBuffer<float> b (1, len);
        r->read (&b, 0, len, 0, true, false);
        const ScopedLock sl (getCallbackLock());
        synth.allNotesOff (0, false);
        sample.data = std::move (b); sample.rate = r->sampleRate; path = file.getFullPathName();
        return true;
    }
    void prepareToPlay (double sr, int) override { synth.setCurrentPlaybackSampleRate (sr); }
    void releaseResources() override {}
    void processBlock (AudioBuffer<float>& b, MidiBuffer& m) override {
        ScopedNoDenormals nd; b.clear();
        synth.renderNextBlock (b, m, 0, b.getNumSamples());
    }
    const String getName() const override { return "Dzwonki"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 10.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const String getProgramName (int) override { return {}; }
    void changeProgramName (int, const String&) override {}
    void getStateInformation (MemoryBlock& d) override {
        auto t = state.copyState(); t.setProperty ("sample", path, nullptr);
        if (auto x = t.createXml()) copyXmlToBinary (*x, d);
    }
    void setStateInformation (const void* d, int n) override {
        if (auto x = getXmlFromBinary (d, n)) {
            auto t = ValueTree::fromXml (*x);
            state.replaceState (t);
            const String s = t.getProperty ("sample").toString();
            if (s.isNotEmpty()) load (File (s));
        }
    }
    bool hasEditor() const override { return true; }
    AudioProcessorEditor* createEditor() override;
};

struct Editor : AudioProcessorEditor {
    Editor (Proc& pr) : AudioProcessorEditor (pr), proc (pr), generic (pr) {
        addAndMakeVisible (button); addAndMakeVisible (generic);
        if (proc.path.isNotEmpty()) button.setButtonText (File (proc.path).getFileName());
        button.onClick = [this] {
            chooser = std::make_unique<FileChooser> ("Wybierz sample", File(), "*.wav;*.aif;*.aiff;*.flac");
            chooser->launchAsync (FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
                [this] (const FileChooser& c) {
                    const File f = c.getResult();
                    if (f.existsAsFile() && proc.load (f)) button.setButtonText (f.getFileName());
                });
        };
        setSize (500, 260);
    }
    void resized() override {
        auto r = getLocalBounds();
        button.setBounds (r.removeFromTop (40).reduced (8, 5));
        generic.setBounds (r);
    }
    Proc& proc; TextButton button { "Wczytaj sample..." };
    GenericAudioProcessorEditor generic; std::unique_ptr<FileChooser> chooser;
};
AudioProcessorEditor* Proc::createEditor() { return new Editor (*this); }
AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Proc(); }
