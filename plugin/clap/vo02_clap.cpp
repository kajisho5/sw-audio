// SW VO02 Tune Rt — CLAP plugin traits
#include "clap_adapter.hpp"
#include "vo02/vo02.hpp"

namespace {
struct Vo02 {
    using Core = sw::vo02::Processor;
    static const std::vector<sw::ParamSpec>& specs() { return sw::vo02::specs(); }
    static constexpr int kOutputParam = -1;
    static constexpr int kInParam = -1;
    static constexpr int kMixParam = sw::vo02::Mix;
    static constexpr int kUnitParam = sw::vo02::Unit;   // Unit A / B / C
    static constexpr int kReadouts = 3;   // voiced (1 / 0), the singer's pitch and the corrected pitch (MIDI note numbers), as VO01
    static void readouts(const Core& c, double* o) { o[0] = c.voiced() ? 1.0 : 0.0; o[1] = c.measuredSemitones(); o[2] = c.lastNoteSemitones(); }
    static const clap_plugin_descriptor_t* descriptor() {
        static const char* const f[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_PITCH_CORRECTION, CLAP_PLUGIN_FEATURE_STEREO, nullptr};
        static const clap_plugin_descriptor_t d = {CLAP_VERSION_INIT, "com.seventh-well.sw-audio.vo02", "SW VO02 Tune Rt", "SEVENTHWELL",
                                                   "https://seventh-well.com", "", "", "0.16.0", "Pitch correction for live singing", f};
        return &d;
    }
};
}  // namespace

SW_CLAP_ENTRY(vo02, Vo02)
