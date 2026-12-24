#pragma once

#include "Json.hpp"
#include "third_party/tuning-library/Tunings.h"

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>

namespace oxo {

struct TuningSettings {
    bool autoConnect = true;
    std::string scl, kbm;
};

inline constexpr size_t kMaxTuningFile = 64 * 1024;
using TuningPitches = std::array<double, 128>;

inline bool ReadTuningFile(const std::filesystem::path &path, std::string &text) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string bytes(kMaxTuningFile + 1, '\0');
    file.read(bytes.data(), std::streamsize(bytes.size()));
    if (file.bad() || file.gcount() == 0 || size_t(file.gcount()) > kMaxTuningFile) return false;
    bytes.resize(size_t(file.gcount()));
    if (bytes.starts_with("\xEF\xBB\xBF")) bytes.erase(0, 3);
    if (bytes.empty() || bytes.find('\0') != std::string::npos) return false;
    text = std::move(bytes);
    return true;
}

// Build the table on the control thread. Pitches are expressed in semitones
// relative to the engine's A440 reference, with NaN for unmapped keys.
inline bool BuildTuning(const TuningSettings &settings, TuningPitches &pitches) {
    for (size_t note = 0; note < pitches.size(); ++note) pitches[note] = double(note);
    if (settings.scl.empty()) return settings.kbm.empty();
    if (settings.scl.size() > kMaxTuningFile || settings.kbm.size() > kMaxTuningFile) return false;
    try {
        const auto scale = Tunings::parseSCLData(settings.scl);
        const auto mapping = settings.kbm.empty() ? Tunings::KeyboardMapping() : Tunings::parseKBMData(settings.kbm);
        if (mapping.firstMidi > mapping.lastMidi) return false;
        const Tunings::Tuning tuning(scale, mapping);
        bool mapped = false;
        for (int note = 0; note < int(pitches.size()); ++note) {
            double &pitch = pitches[size_t(note)];
            if (note < mapping.firstMidi || note > mapping.lastMidi || !tuning.isMidiNoteMapped(note)) {
                pitch = std::numeric_limits<double>::quiet_NaN();
                continue;
            }
            const double hz = tuning.frequencyForMidiNote(note);
            if (!(hz > 0) || !std::isfinite(hz)) return false;
            pitch = 69.0 + 12.0 * (std::log2(hz) - std::log2(440.0));
            mapped = true;
        }
        return mapped;
    } catch (const Tunings::TuningError &) {
        return false;
    }
}

inline std::string EncodeTuning(const TuningSettings &tuning) {
    if (tuning.autoConnect && tuning.scl.empty()) return {};
    return std::string("{\"auto\":") + (tuning.autoConnect ? "true" : "false") +
           ",\"scl\":" + json::Quote(tuning.scl) + ",\"kbm\":" + json::Quote(tuning.kbm) + "}";
}

inline TuningSettings DecodeTuning(std::string_view text) {
    json::Value object;
    if (text.empty() || !json::Parse(text, object)) return {};
    TuningSettings tuning;
    if (const auto *v = object.Find("auto"); v && v->type == json::Value::Type::Bool) tuning.autoConnect = v->boolean;
    if (const auto *v = object.Find("scl"); v && v->IsString()) tuning.scl = v->string;
    if (const auto *v = object.Find("kbm"); v && v->IsString()) tuning.kbm = v->string;
    return tuning;
}

} // namespace oxo
