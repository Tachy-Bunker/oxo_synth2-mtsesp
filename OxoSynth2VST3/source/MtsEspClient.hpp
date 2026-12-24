#pragma once

#include "third_party/MTS-ESP/libMTSClient.h"

#include <atomic>
#include <cmath>
#include <limits>
#include <thread>
#include <utility>

namespace oxo {

class MtsEspClient {
public:
    ~MtsEspClient() {
        if (client_) MTS_DeregisterClient(client_);
    }

    // The processor serializes these control-side calls. A change waits
    // for the active render block to release the client before replacing it.
    bool Enabled() const { return client_ != nullptr; }
    void SetEnabled(bool on) {
        if (on == Enabled()) return;
        auto *next = on ? MTS_RegisterClient() : nullptr;
        access_.fetch_or(kControl, std::memory_order_acq_rel);
        while (access_.load(std::memory_order_acquire) & kAudio) std::this_thread::yield();
        auto *old = std::exchange(client_, next);
        access_.store(kIdle, std::memory_order_release);
        if (old) MTS_DeregisterClient(old);
    }

    // The audio thread falls back to equal temperament during a client
    // change. It never waits, registers, or deregisters.
    class Block {
    public:
        explicit Block(MtsEspClient &owner) : owner_(owner) {
            unsigned idle = kIdle;
            acquired_ = owner_.access_.compare_exchange_strong(idle, kAudio, std::memory_order_acquire);
            owner_.connected_ = acquired_ && owner_.client_ && MTS_HasMaster(owner_.client_);
        }
        ~Block() {
            owner_.connected_ = false;
            if (acquired_) owner_.access_.fetch_sub(kAudio, std::memory_order_release);
        }
        Block(const Block &) = delete;
        Block &operator=(const Block &) = delete;

    private:
        MtsEspClient &owner_;
        bool acquired_;
    };

    static double Pitch(void *context, int note, int channel, bool noteOn) {
        const auto &self = *static_cast<const MtsEspClient *>(context);
        if (!self.connected_) return note;
        const auto key = static_cast<char>(note);
        const auto ch = static_cast<signed char>(channel);
        if (noteOn && MTS_ShouldFilterNote(self.client_, key, ch)) return std::numeric_limits<double>::quiet_NaN();
        const double offset = MTS_RetuningInSemitones(self.client_, key, ch);
        return std::isfinite(offset) && std::abs(offset) <= 15000.0 ? note + offset : note;
    }

private:
    enum : unsigned { kIdle = 0, kAudio = 1, kControl = 2 };
    std::atomic<unsigned> access_{kIdle};
    MTSClient *client_ = nullptr;
    bool connected_ = false; // audio thread only
};

} // namespace oxo
