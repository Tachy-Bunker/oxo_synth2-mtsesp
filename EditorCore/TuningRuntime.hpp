#pragma once

#include "Tuning.hpp"
#include "EngineCore/Synth.hpp"

#include <atomic>
#include <mutex>
#if defined(OXO_MTS_ESP)
#include "third_party/MTS-ESP/libMTSClient.h"
#include <thread>
#endif

namespace oxo {

class TuningRuntime {
public:
    explicit TuningRuntime(s2::Synth &synth) {
        Configure({});
        synth.SetNoteTuning(this, [](void *self, int note, int channel, bool noteOn) {
            return static_cast<TuningRuntime *>(self)->Pitch(note, channel, noteOn);
        });
    }
    ~TuningRuntime() {
#if defined(OXO_MTS_ESP)
        if (client_) MTS_DeregisterClient(client_);
#endif
    }

    // Only the control side touches write_, and only the audio thread
    // touches read_. The exchange
    // hands off ownership of the third slot, including on rapid updates.
    bool Configure(const TuningSettings &settings) {
        std::lock_guard lock(controlMutex_);
        if (!BuildTuning(settings, tables_[write_])) return false;
#if defined(OXO_MTS_ESP)
        if (settings.autoConnect != (client_ != nullptr)) {
            LockClient();
            if (settings.autoConnect) client_ = MTS_RegisterClient();
            else {
                MTS_DeregisterClient(client_);
                client_ = nullptr;
            }
            clientAccess_.store(ClientAccess::Idle, std::memory_order_release);
        }
#endif
        write_ = exchanged_.exchange(write_ | kPending, std::memory_order_acq_rel) & ~kPending;
        return true;
    }

    bool Connected() {
#if defined(OXO_MTS_ESP)
        std::lock_guard lock(controlMutex_);
        return HasMaster();
#else
        return false;
#endif
    }

    class Block {
    public:
        explicit Block(TuningRuntime &runtime) : runtime_(runtime) {
            if (runtime_.exchanged_.load(std::memory_order_acquire) & kPending)
                runtime_.read_ = runtime_.exchanged_.exchange(runtime_.read_, std::memory_order_acq_rel) & ~kPending;
#if defined(OXO_MTS_ESP)
            unsigned idle = ClientAccess::Idle;
            hasClient_ = runtime_.clientAccess_.compare_exchange_strong(idle, ClientAccess::Audio, std::memory_order_acquire);
            runtime_.connectedForBlock_ = hasClient_ && runtime_.HasMaster();
#endif
        }
        ~Block() {
#if defined(OXO_MTS_ESP)
            if (hasClient_) {
                runtime_.connectedForBlock_ = false;
                runtime_.clientAccess_.fetch_sub(1, std::memory_order_release);
            }
#endif
        }
        Block(const Block &) = delete;
        Block &operator=(const Block &) = delete;

    private:
        TuningRuntime &runtime_;
#if defined(OXO_MTS_ESP)
        bool hasClient_ = false;
#endif
    };

private:
    double Pitch(int note, int channel, bool noteOn) const {
#if defined(OXO_MTS_ESP)
        if (connectedForBlock_) {
            const auto key = static_cast<char>(note);
            const auto ch = static_cast<signed char>(channel);
            if (noteOn && MTS_ShouldFilterNote(client_, key, ch)) return std::numeric_limits<double>::quiet_NaN();
            const double semitones = MTS_RetuningInSemitones(client_, key, ch);
            return std::isfinite(semitones) && std::abs(semitones) <= 15000.0 ? note + semitones : note;
        }
#else
        (void)channel;
#endif
        const double pitch = tables_[read_][size_t(note)];
        return noteOn || std::isfinite(pitch) ? pitch : note;
    }

    static constexpr unsigned kPending = 4;
    std::mutex controlMutex_;
    std::array<TuningPitches, 3> tables_{};
    unsigned read_ = 0, write_ = 2;
    std::atomic<unsigned> exchanged_{1};
#if defined(OXO_MTS_ESP)
    // The vendor call reads the global library status without touching the
    // client's per-note cache.
    bool HasMaster() const { return client_ && MTS_HasMaster(client_); }

    // The control side announces a client change before waiting for the
    // current block to finish. A new render never waits for the control side.
    enum ClientAccess : unsigned { Idle = 0, Audio = 1, Control = 2 };
    void LockClient() {
        clientAccess_.fetch_or(ClientAccess::Control, std::memory_order_acq_rel);
        while (clientAccess_.load(std::memory_order_acquire) & ClientAccess::Audio) std::this_thread::yield();
    }

    std::atomic<unsigned> clientAccess_{ClientAccess::Idle};
    MTSClient *client_ = nullptr;
    bool connectedForBlock_ = false;
#endif
};

} // namespace oxo
