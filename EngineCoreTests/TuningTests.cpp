#include "TestFramework.hpp"

#include "EditorCore/State.hpp"
#include "EditorCore/TuningRuntime.hpp"

using namespace oxo;
using namespace oxo::s2;

namespace {
constexpr const char *kScale = "! example.scl\nTest scale\n3\n300.0\n700.0\n2/1\n";
constexpr const char *kMapping = "3\n48\n84\n60\n60\n300.0\n3\n0\nx\n2\n";

double MidiPitch(double frequency) { return 69 + 12 * std::log2(frequency / 440); }

struct Lookup {
    std::vector<std::pair<int, int>> attacks;
    std::array<double, 16> channelOffsets{};
    double offset = 0;
    bool filter = false;

    static double Pitch(void *context, int note, int channel, bool noteOn) {
        auto &lookup = *static_cast<Lookup *>(context);
        if (noteOn) lookup.attacks.emplace_back(note, channel);
        if (noteOn && lookup.filter && channel == 4) return std::numeric_limits<double>::quiet_NaN();
        return note + lookup.offset + lookup.channelOffsets[size_t(channel)];
    }
};

struct Block {
    std::array<float, 4096> left{}, right{};
    void Render(Synth &synth) { synth.Render(left.data(), right.data(), int(left.size())); }
};
} // namespace

OXO_TEST(TuningScalaUsesReferenceAndKeyboardMapping) {
    TuningPitches pitches;
    OXO_EXPECT(BuildTuning({true, kScale, {}}, pitches));
    OXO_EXPECT_NEAR(pitches[60], 60, 1e-10);
    OXO_EXPECT_NEAR(pitches[61], 63, 1e-10);
    OXO_EXPECT_NEAR(pitches[59], 55, 1e-10);
    OXO_EXPECT(BuildTuning({false, kScale, kMapping}, pitches));
    OXO_EXPECT_NEAR(pitches[60], MidiPitch(300), 1e-10);
    OXO_EXPECT_NEAR(pitches[62], MidiPitch(300) + 7, 1e-10);
    OXO_EXPECT_NEAR(pitches[63], MidiPitch(600), 1e-10);
    OXO_EXPECT(std::isnan(pitches[61]));
    OXO_EXPECT(std::isnan(pitches[47]));
    OXO_EXPECT(std::isnan(pitches[85]));
    OXO_EXPECT(!BuildTuning({false, kScale, "invalid mapping"}, pitches));
}

OXO_TEST(TuningSessionStatePreservesPatchAndEmbedsScalaFiles) {
    vst3::PluginState saved, restored;
    saved.patch.name = "Unchanged patch";
    saved.otherSession = "oxo.future=retained\n";
    saved.tuning = EncodeTuning({false, kScale, kMapping});
    const auto blob = vst3::EncodeState(saved);
    OXO_EXPECT(vst3::DecodeState(blob.data(), blob.size(), restored));
    const auto tuning = DecodeTuning(restored.tuning);
    OXO_EXPECT(!tuning.autoConnect);
    OXO_EXPECT_EQ(tuning.scl, std::string(kScale));
    OXO_EXPECT_EQ(tuning.kbm, std::string(kMapping));
    OXO_EXPECT_EQ(restored.otherSession, saved.otherSession);
    OXO_EXPECT_EQ(WriteSy1(restored.patch), WriteSy1(saved.patch));

    saved.tuning.clear();
    const auto older = vst3::EncodeState(saved);
    OXO_EXPECT(vst3::DecodeState(older.data(), older.size(), restored));
    OXO_EXPECT(restored.tuning.empty());
    OXO_EXPECT(DecodeTuning(restored.tuning).autoConnect);
}

OXO_TEST(TuningOmniSeparatesChannelsForSameKeyAndFiltersAttacks) {
    Synth synth, reference;
    Lookup lookup;
    lookup.filter = true;
    lookup.channelOffsets[1] = -2;
    lookup.channelOffsets[8] = 3;
    synth.SetNoteTuning(&lookup, Lookup::Pitch);
    synth.NoteOn(60, 100, 1);
    synth.NoteOn(60, 100, 8);
    synth.NoteOn(60, 100, 4);
    reference.NoteOn(58, 100);
    reference.NoteOn(63, 100);
    Block block, expected;
    block.Render(synth);
    expected.Render(reference);
    OXO_EXPECT(block.left == expected.left && block.right == expected.right);
    OXO_EXPECT((lookup.attacks == std::vector<std::pair<int, int>>{{60, 4}, {60, 8}, {60, 1}}));
    OXO_EXPECT_EQ(synth.GatedVoices(), 2);
    synth.NoteOff(60, 4);
    OXO_EXPECT_EQ(synth.GatedVoices(), 2);
    synth.NoteOff(60, 8);
    OXO_EXPECT_EQ(synth.GatedVoices(), 1);
    synth.NoteOn(60, 0, 1);
    OXO_EXPECT_EQ(synth.GatedVoices(), 0);
}

OXO_TEST(TuningArpeggiatorLooksUpGeneratedNotesOnSourceChannel) {
    Synth synth;
    Lookup lookup;
    synth.SetNoteTuning(&lookup, Lookup::Pitch);
    synth.SetParam(kArpOn, 1);
    synth.SetParam(kArpType, 2);
    synth.SetParam(kArpOctRange, 1);
    synth.SetParam(kArpGate, 100);
    synth.SetTransport(6000, 0, false);
    synth.NoteOn(61, 100, 12);
    Block block;
    block.Render(synth);
    OXO_EXPECT(lookup.attacks.size() >= 2);
    if (lookup.attacks.size() >= 2) {
        OXO_EXPECT((lookup.attacks[0] == std::pair{61, 12}));
        OXO_EXPECT((lookup.attacks[1] == std::pair{73, 12}));
    }
}

OXO_TEST(TuningBasePitchFeedsGlideFilterAndPatchOffsets) {
    Synth tuned, reference;
    Lookup lookup;
    lookup.offset = -7;
    tuned.SetNoteTuning(&lookup, Lookup::Pitch);
    for (Synth *synth : {&tuned, &reference}) {
        synth->SetParam(kPlayMode, 2);
        synth->SetParam(kPortaTime, 40);
        synth->SetParam(kPortaAuto, 1);
        synth->SetParam(kOscKeyShift, 3);
        synth->SetParam(kOscFineTune, 90);
        synth->SetParam(kOsc2Pitch, 50);
        synth->SetParam(kOsc2Fine, 90);
        synth->SetParam(kFilterKbdTrack, 70);
        synth->SetParam(kUnisonOn, 1);
        synth->SetParam(kUnisonDetune, 43);
        synth->PitchBend(8760);
    }
    Block a, b;
    const auto compare = [&] {
        a.Render(tuned);
        b.Render(reference);
        OXO_EXPECT(a.left == b.left && a.right == b.right);
    };
    tuned.NoteOn(60, 100, 4);
    reference.NoteOn(53, 100);
    compare();
    tuned.NoteOn(65, 98, 9);
    reference.NoteOn(58, 98);
    compare();
    tuned.NoteOff(65, 9);
    reference.NoteOff(58);
    compare();
}

OXO_TEST(TuningRuntimePicksLatestLocalTableAtBlockBoundary) {
    Synth synth;
    TuningRuntime runtime(synth);
    OXO_EXPECT(runtime.Configure({false, kScale, {}}));
    OXO_EXPECT(runtime.Configure({false, kScale, kMapping}));
    {
        const TuningRuntime::Block tuningBlock(runtime);
        synth.NoteOn(61, 100);
        Block audio;
        audio.Render(synth);
        OXO_EXPECT_EQ(synth.GatedVoices(), 0);
    }
    OXO_EXPECT(!runtime.Configure({false, kScale, "invalid"}));
    OXO_EXPECT(runtime.Configure({false, {}, {}}));
    {
        const TuningRuntime::Block tuningBlock(runtime);
        synth.NoteOn(61, 100);
        Block audio;
        audio.Render(synth);
        OXO_EXPECT_EQ(synth.GatedVoices(), 1);
    }
}
