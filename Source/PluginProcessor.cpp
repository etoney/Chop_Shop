#include "PluginProcessor.h"
#include "Rebel.h"
#include "PluginEditor.h"

#ifndef JucePlugin_VersionString
 #define JucePlugin_VersionString "dev"
#endif

CutthroatProcessor::CutthroatProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "Cutthroat", createLayout())
{
    link = std::make_unique<Link> ("chopshop", "Cutthroat", JucePlugin_VersionString, apvts,
        juce::StringArray { "mode", "shape", "inputDb", "ceilingDb", "color", "mix", "outputDb", "oversample", "gainMatch", "scraps" });
    link->onSetByMaster = [this] (const juce::StringArray&) { currentPresetName = "Set by The Master"; ++presetVersion; };
    link->extraStatus = [this]
    {
        auto* o = new juce::DynamicObject();
        const float pk = inPeakHold.exchange (0.0f);
        o->setProperty ("inPeakDb", pk > 1e-6f ? 20.0 * std::log10 ((double) pk) : -100.0);
        // for The Master: which track this copy is on (on a drum track it plans a track clip), and the
        // loudest input peak since The Master's RESET (the track ceiling goes a few dB under it)
        o->setProperty ("track", getTrackName());
        const float sp = songPeak.load();
        o->setProperty ("songPeakDb", sp > 1e-6f ? 20.0 * std::log10 ((double) sp) : -100.0);
        o->setProperty ("seconds", (double) songSamples.load() / std::max (1.0, getSampleRate()));
        return juce::var (o);
    };
    link->onOtherMessage = [this] (const juce::var& m)
    {
        if (m.getProperty ("type", "").toString() == "measure-reset") { songPeak.store (0.0f); songSamples.store (0); }
    };
}

juce::AudioProcessorValueTreeState::ParameterLayout CutthroatProcessor::createLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    auto dbAttr = AudioParameterFloatAttributes().withLabel ("dB")
        .withStringFromValueFunction ([] (float v, int) { return (v > 0 ? "+" : "") + String (v, 1) + " dB"; });
    auto pctAttr = AudioParameterFloatAttributes().withLabel ("%")
        .withStringFromValueFunction ([] (float v, int) { return String (roundToInt (v)) + "%"; });

    p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "mode", 1 }, "Mode", StringArray { "Master", "Aggressive" }, 0));
    p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "shape", 1 }, "Clip Shape", StringArray { "Hard", "Soft" }, 0));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "inputDb", 1 }, "Input", NormalisableRange<float> (-12.0f, 24.0f, 0.1f), 0.0f, dbAttr));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "ceilingDb", 1 }, "Ceiling", NormalisableRange<float> (-24.0f, 0.0f, 0.1f, 2.0f), 0.0f, dbAttr));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "color", 1 }, "Color", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pctAttr));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "mix", 1 }, "Mix", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pctAttr));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "outputDb", 1 }, "Output", NormalisableRange<float> (-24.0f, 12.0f, 0.1f), 0.0f, dbAttr));
    p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "oversample", 1 }, "Oversampling", StringArray { "Off", "2x", "4x", "8x" }, 2));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "gainMatch", 1 }, "Gain Match", false));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "scraps", 1 }, "Scraps (Delta)", false));
    p.push_back (cdrebel::makeParam());
    return { p.begin(), p.end() };
}

chop::Params CutthroatProcessor::currentParams() const
{
    auto v = [this] (const char* id) { return apvts.getRawParameterValue (id)->load(); };
    chop::Params p;
    p.mode = (int) v ("mode");
    p.shape = (int) v ("shape");
    p.inputDb = v ("inputDb");
    p.ceilingDb = v ("ceilingDb");
    p.color = v ("color") * 0.01f;
    p.mix = v ("mix") * 0.01f;
    p.outputDb = v ("outputDb");
    p.oversample = (int) v ("oversample");
    p.gainMatch = v ("gainMatch") > 0.5f;
    p.scraps = v ("scraps") > 0.5f;
    return p;
}

bool CutthroatProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo()) return false;
    const auto in = layouts.getMainInputChannelSet();
    return in == out || (in == juce::AudioChannelSet::mono() && out == juce::AudioChannelSet::stereo());
}

void CutthroatProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    engine.prepare (sampleRate, samplesPerBlock);
    const auto p = currentParams();
    engine.setParams (p, true);
    reportedLatency = engine.latencyFor (p.oversample);
    setLatencySamples (reportedLatency);
}

void CutthroatProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buffer.getNumSamples();
    const int inCh = getTotalNumInputChannels();
    const int outCh = juce::jmin (2, buffer.getNumChannels());
    if (inCh == 1 && outCh > 1) buffer.copyFrom (1, 0, buffer, 0, 0, n); // mono in -> stereo out

    double inPow = 0;
    float pk = 0;
    for (int c = 0; c < outCh; ++c) { auto* d = buffer.getReadPointer (c); for (int i = 0; i < n; ++i) { inPow += (double) d[i] * d[i]; pk = std::max (pk, std::abs (d[i])); } }
    inPeakHold.store (std::max (inPeakHold.load(), pk));
    songPeak.store (std::max (songPeak.load(), pk));
    if (pk > 1.0e-4f) songSamples.fetch_add (n);   // only count time with signal
    engine.setParams (currentParams());
    engine.process (buffer.getArrayOfWritePointers(), outCh, n);
    double outPow = 0;
    for (int c = 0; c < outCh; ++c) { auto* d = buffer.getReadPointer (c); for (int i = 0; i < n; ++i) outPow += (double) d[i] * d[i]; }
    link->env.addPowers (inPow / juce::jmax (1, outCh * n), outPow / juce::jmax (1, outCh * n), n);
    if (engine.getLatency() != reportedLatency)
    {
        reportedLatency = engine.getLatency();
        setLatencySamples (reportedLatency);
    }
    for (int ch = outCh; ch < buffer.getNumChannels(); ++ch) buffer.clear (ch, 0, n);
}

//==============================================================================
int CutthroatProcessor::getNumPrograms() { return (int) chop::factoryPresets().size(); }

const juce::String CutthroatProcessor::getProgramName (int index)
{
    return juce::isPositiveAndBelow (index, getNumPrograms()) ? chop::factoryPresets()[(size_t) index].name : "";
}

void CutthroatProcessor::resetToDefaults()
{
    for (auto* p : getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
            if (rp->getParameterID() != "rebel") rp->setValueNotifyingHost (rp->getDefaultValue());   // a preset never changes REBEL
}

// The HOST's program change. Some hosts (seen in Fender Studio Pro, also reported for Cubase, Live and Bitwig) send a
// program change right after they restore a saved session, with whatever "Program" value they remembered, which
// wiped the restored settings and put the plugin back on an old preset. So a host program change that comes within a
// few seconds of a session restore, or that asks for the preset that's already current, is ignored: the saved session
// always wins. The host is told the real current preset instead. (Same fix as Torment 1.15.1.)
void CutthroatProcessor::setCurrentProgram (int index)
{
    if (index == currentProgram) return;
    if (stateRestoredAtMs != 0 && juce::Time::getMillisecondCounter() - stateRestoredAtMs < 3000)
    {
        triggerAsyncUpdate();
        return;
    }
    loadProgram (index);
}

void CutthroatProcessor::handleAsyncUpdate()
{
    updateHostDisplay (juce::AudioProcessorListener::ChangeDetails().withProgramChanged (true));
}

void CutthroatProcessor::loadProgram (int index)
{
    triggerAsyncUpdate();   // keep the host's "Program" in step, so it never remembers a stale one
    if (! juce::isPositiveAndBelow (index, getNumPrograms())) return;
    currentProgram = index;
    currentPresetName = chop::factoryPresets()[(size_t) index].name;
    resetToDefaults();
    for (auto& [id, v] : chop::factoryPresets()[(size_t) index].values)
        if (auto* rp = apvts.getParameter (id))
            rp->setValueNotifyingHost (rp->convertTo0to1 (v));
    ++presetVersion;
}

juce::File CutthroatProcessor::getUserPresetFolder()
{
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory); // ~/Library on macOS, %APPDATA% on Windows
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("Castle Danger").getChildFile ("Cutthroat").getChildFile ("Presets");
}

juce::Array<juce::File> CutthroatProcessor::getUserPresets()
{
    auto files = getUserPresetFolder().findChildFiles (juce::File::findFiles, false, "*.cutthroat");
    std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b)
               { return a.getFileNameWithoutExtension().compareNatural (b.getFileNameWithoutExtension()) < 0; });
    return files;
}

juce::File CutthroatProcessor::fileForPresetName (const juce::String& name)
{
    return getUserPresetFolder().getChildFile (juce::File::createLegalFileName (name.trim()) + ".cutthroat");
}

bool CutthroatProcessor::saveUserPreset (const juce::String& rawName)
{
    const auto name = rawName.trim();
    if (name.isEmpty()) return false;
    const auto file = fileForPresetName (name);
    if (! file.getParentDirectory().createDirectory()) return false;

    juce::XmlElement xml ("CutthroatPreset");
    xml.setAttribute ("name", name);
    xml.setAttribute ("pluginVersion", JucePlugin_VersionString);
    for (auto* p : getParameters())
        if (auto* rp = dynamic_cast<juce::RangedAudioParameter*> (p))
        {
            if (rp->getParameterID() == "scraps") continue; // never save a preset that only plays the scraps
            auto* e = xml.createNewChildElement ("PARAM");
            e->setAttribute ("id", rp->getParameterID());
            e->setAttribute ("value", (double) rp->convertFrom0to1 (rp->getValue()));
        }
    if (! xml.writeTo (file)) return false;
    currentPresetName = name;
    ++presetVersion;
    return true;
}

bool CutthroatProcessor::loadUserPreset (const juce::File& file)
{
    auto xml = juce::XmlDocument::parse (file);
    if (xml == nullptr || ! xml->hasTagName ("CutthroatPreset")) return false;
    resetToDefaults(); // so parameters added in later versions behave sensibly
    for (auto* e : xml->getChildWithTagNameIterator ("PARAM"))
        if (auto* rp = apvts.getParameter (e->getStringAttribute ("id")))
            rp->setValueNotifyingHost (rp->convertTo0to1 ((float) e->getDoubleAttribute ("value")));
    currentPresetName = xml->getStringAttribute ("name", file.getFileNameWithoutExtension());
    ++presetVersion;
    return true;
}

void CutthroatProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty ("program", currentProgram, nullptr);
    state.setProperty ("presetName", currentPresetName, nullptr);
    if (auto xml = state.createXml()) copyXmlToBinary (*xml, destData);
}

void CutthroatProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    stateRestoredAtMs = juce::jmax ((juce::uint32) 1, juce::Time::getMillisecondCounter());   // see setCurrentProgram
    triggerAsyncUpdate();
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            auto vt = juce::ValueTree::fromXml (*xml);
            currentProgram = vt.getProperty ("program", 0);
            currentPresetName = vt.getProperty ("presetName", getProgramName (currentProgram)).toString();
            apvts.replaceState (vt);
            ++presetVersion;
        }
}

juce::AudioProcessorEditor* CutthroatProcessor::createEditor() { return new CutthroatEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new CutthroatProcessor(); }
