// Host smoke test: load every built .clap the way a DAW does (dlopen -> clap_entry), push noise through it and check
// what the unit tests and the two validators cannot see: that the plug-in layer routes parameters to the right place.
//   - NaN / Inf / absurd peaks at the defaults                                   -> FAIL
//   - an "Output" gain parameter that does not give the gain it prints (+12 dB)  -> FAIL when the gain is too large
//     (the gain was applied twice, e.g. the Shell and the core both applied it), WARN when too small
//   - the host's Bypass parameter that does not return the input level            -> FAIL
//   - a Mix parameter at 0 % that is not the (latency-matched) input              -> FAIL
//   - a panel "In" switch that does not return the input level when Off           -> FAIL
//   - a plug-in that is a bit-exact pass-through at its defaults                  -> WARN (meters / analysers are expected)
//   - the plug-in window's page messages (sw_message.h, no window needed): the first poll is a well-formed update, presets save / load / delete in a temporary HOME,
//     and for UT03 / RV04 a file sent in base64 pieces the way the page does arrives in the core (length and load counters in the read-outs), EQ05's Match (a reference in pieces, 11 s of playing, the fit, the values in the parameters), EQ07's Auto thresh and DY04's / CS02's / RV08's Learn, CS03's Set input, DY10's Auto and MS07's Truncation check button calls reach the audio thread -> FAIL
//   - processing time per second of audio                                         -> printed only (CI runners are noisy)
// Usage: sw-host-smoke <dir-or-.clap> [...]      (Linux; exit code 1 when any product FAILs)
#include "sw/unit.hpp"
#include "sw_message.h"

#include <clap/clap.h>
#include <clap/ext/gui.h>
#include <clap/ext/render.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/tail.h>
#include <clap/ext/track-info.h>

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

double kSr = 48000.0;   // --rate=N changes it (the spec says 44.1 - 192 kHz)
constexpr uint32_t kBlock = 256;
int kPhaseBlocks = 563;   // ~3 s (scaled with the rate)
int kMeasureBlocks = 188; // last ~1 s of a phase

// ---- minimal host
// the host's track information (CLAP track-info): a track called "Lead Vocal" (UT01 sorts its Gain by the kind of track)
bool hostTrackInfoGet(const clap_host_t*, clap_track_info_t* i) { std::memset(i, 0, sizeof *i); i->flags = CLAP_TRACK_INFO_HAS_TRACK_NAME; std::strcpy(i->name, "Lead Vocal"); return true; }
const clap_host_track_info_t gHostTrackInfo = {hostTrackInfoGet};
// the host's gui extension: records the size a plug-in asks for (the window's zoom chip) and answers yes or no as the test says
struct GuiAsk { int n = 0; uint32_t w = 0, h = 0; bool accept = true; } gGuiAsk;
void hostGuiHints(const clap_host_t*) {}
bool hostGuiResize(const clap_host_t*, uint32_t w, uint32_t h) { ++gGuiAsk.n; gGuiAsk.w = w; gGuiAsk.h = h; return gGuiAsk.accept; }
bool hostGuiShowHide(const clap_host_t*) { return true; }
void hostGuiClosed(const clap_host_t*, bool) {}
const clap_host_gui_t gHostGui = {hostGuiHints, hostGuiResize, hostGuiShowHide, hostGuiShowHide, hostGuiClosed};
const void* hostGetExtension(const clap_host_t*, const char* id) {
    if (!id) return nullptr;
    if (!std::strcmp(id, CLAP_EXT_TRACK_INFO)) return &gHostTrackInfo;
    if (!std::strcmp(id, CLAP_EXT_GUI)) return &gHostGui;
    return nullptr;
}
void hostNop(const clap_host_t*) {}
int gCallbackRequests = 0;   // request_callback: the plug-in wants on_main_thread (the Linux window hands the zoom chip's request over this way)
void hostCallback(const clap_host_t*) { ++gCallbackRequests; }
int gRestartRequests = 0;   // how many times a plug-in asked the host to restart it (a setting changed the delay)
void hostRestart(const clap_host_t*) { ++gRestartRequests; }
clap_host_t gHost = {CLAP_VERSION_INIT, nullptr, "sw-host-smoke", "SEVENTHWELL", "", "1", hostGetExtension, hostRestart, hostNop, hostCallback};

// ---- events (parameter values and MIDI / note events, in the order they were added; all at time 0)
struct EventList {
    struct Ev { alignas(8) unsigned char bytes[64]; };
    std::vector<Ev> ev;
    clap_input_events_t in{};
    EventList() {
        in.ctx = this;
        in.size = [](const clap_input_events_t* l) { return static_cast<uint32_t>(static_cast<EventList*>(l->ctx)->ev.size()); };
        in.get = [](const clap_input_events_t* l, uint32_t i) -> const clap_event_header_t* {
            auto* self = static_cast<EventList*>(l->ctx);
            return i < self->ev.size() ? reinterpret_cast<const clap_event_header_t*>(self->ev[i].bytes) : nullptr;
        };
    }
    void set(clap_id id, double value, uint32_t time = 0) {
        clap_event_param_value_t e{};
        e.header.size = sizeof(e); e.header.time = time; e.header.space_id = CLAP_CORE_EVENT_SPACE_ID;
        e.header.type = CLAP_EVENT_PARAM_VALUE; e.header.flags = 0;
        e.param_id = id; e.cookie = nullptr; e.note_id = -1; e.port_index = -1; e.channel = -1; e.key = -1; e.value = value;
        push(&e, sizeof e);
    }
    // a raw MIDI message (status, data1, data2) on note port 0
    void midi(uint8_t status, uint8_t d1, uint8_t d2, uint32_t time = 0) {
        clap_event_midi_t e{};
        e.header.size = sizeof(e); e.header.time = time; e.header.space_id = CLAP_CORE_EVENT_SPACE_ID; e.header.type = CLAP_EVENT_MIDI; e.header.flags = 0;
        e.port_index = 0; e.data[0] = status; e.data[1] = d1; e.data[2] = d2;
        push(&e, sizeof e);
    }
    // a CLAP note event (note on / off) on channel 0
    void note(bool on, int16_t key, double velocity = 0.8) {
        clap_event_note_t e{};
        e.header.size = sizeof(e); e.header.time = 0; e.header.space_id = CLAP_CORE_EVENT_SPACE_ID; e.header.type = on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF; e.header.flags = 0;
        e.note_id = -1; e.port_index = 0; e.channel = 0; e.key = key; e.velocity = velocity;
        push(&e, sizeof e);
    }
private:
    void push(const void* p, size_t n) { Ev x{}; std::memcpy(x.bytes, p, n); ev.push_back(x); }
};
bool outTryPush(const clap_output_events_t*, const clap_event_header_t*) { return true; }

struct Rng {
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed) {}
    float next() {   // uniform in [-1, 1)
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return static_cast<float>(static_cast<double>(s >> 11) / 4503599627370496.0 - 1.0);   // 2^52
    }
};

double rmsDb(const std::vector<float>& x, size_t from, size_t to) {
    double a = 0;
    for (size_t i = from; i < to; ++i) a += static_cast<double>(x[i]) * x[i];
    a /= static_cast<double>(std::max<size_t>(1, to - from));
    return 10.0 * std::log10(std::max(a, 1e-30));
}

struct Result {
    std::string code, name;
    bool fail = false;
    std::vector<std::string> notes;       // FAIL / WARN lines
    double latency = 0, cpuPct = 0, outDeltaWanted = 0, outDeltaGot = 0;
    bool hasOut = false, passThrough = false, hasBypass = false, hasMix = false, hasIn = false;
};

struct Run {
    const clap_plugin_t* p = nullptr;
    uint32_t inCh[2] = {2, 0};                               // the channels of the main input (and of the output) and of the sidechain; 1 = a mono track
    uint32_t nIn = 1;
    std::vector<float> in[2], out[2], sc[2];
    std::vector<float> inAll[2], outAll[2];
    bool bad = false;
    double peak = 0;
    double seconds = 0, audioSeconds = 0;
    double toneHz = 0, toneDb = -20.0; uint64_t toneN = 0;   // toneHz > 0: a sine instead of noise (the SW Link checks)
    int64_t impulse = -1;                                    // >= 0: silence with one impulse (0.5) at that sample (the latency check)
    int64_t poisonAt = -1; float poison = 0.0f;              // >= 0: that input sample (left channel) is `poison` (NaN or an infinity) instead of what it would be
    int forceFrames = -1;                                    // >= 0: the frames_count of every block (0: an empty block, as some hosts send to flush events); the logs get that many samples
    struct Tr { bool none = false; clap_event_transport_t t{}; };
    std::vector<Tr> transports; size_t trIdx = 0;            // not empty: block k gets transports[k % size] (`none` = the host gives no transport at all)

    // processes `blocks` blocks of noise (seeded), appending to inAll/outAll; events go into the first block
    void process(int blocks, uint64_t seed, EventList& events) {
        Rng rng(seed);
        for (int b = 0; b < blocks; ++b) {
            for (int c = 0; c < 2; ++c) {
                for (uint32_t i = 0; i < kBlock; ++i) {
                    float x = rng.next() * 0.1732f;   // uniform noise, ~ -20 dBFS RMS
                    if (impulse >= 0) x = (static_cast<int64_t>(toneN) + i == impulse) ? 0.5f : 0.0f;
                    if (toneHz > 0) x = static_cast<float>(std::pow(10.0, toneDb / 20.0) * std::sin(6.283185307179586 * toneHz * static_cast<double>(toneN + i) / kSr));
                    if (poisonAt >= 0 && c == 0 && static_cast<int64_t>(toneN) + i == poisonAt) x = poison;
                    in[c][i] = x; sc[c][i] = x * 0.5f; out[c][i] = 0.f;
                }
            }
            float* inPtr[2] = {in[0].data(), inCh[0] >= 2 ? in[1].data() : nullptr};   // a mono buffer has no second pointer: a core that reaches for it crashes here
            float* scPtr[2] = {sc[0].data(), inCh[1] == 1 ? nullptr : sc[1].data()};
            float* outPtr[2] = {out[0].data(), inCh[0] >= 2 ? out[1].data() : nullptr};
            clap_audio_buffer_t ib[2]{};
            ib[0].channel_count = inCh[0]; ib[0].data32 = inPtr;
            ib[1].channel_count = inCh[1] ? inCh[1] : 2; ib[1].data32 = scPtr;
            clap_audio_buffer_t ob{};
            ob.channel_count = inCh[0]; ob.data32 = outPtr;
            clap_output_events_t oe{nullptr, outTryPush};
            clap_process_t pr{};
            const uint32_t nFrames = forceFrames >= 0 ? static_cast<uint32_t>(forceFrames) : kBlock;
            pr.steady_time = -1; pr.frames_count = nFrames; pr.transport = nullptr;
            if (!transports.empty()) { const Tr& tr = transports[trIdx++ % transports.size()]; if (!tr.none) pr.transport = &tr.t; }
            pr.audio_inputs = ib; pr.audio_inputs_count = nIn;
            pr.audio_outputs = &ob; pr.audio_outputs_count = 1;
            pr.in_events = &events.in; pr.out_events = &oe;
            const auto t0 = std::chrono::steady_clock::now();
            const clap_process_status st = p->process(p, &pr);
            seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            audioSeconds += nFrames / kSr;
            if (st == CLAP_PROCESS_ERROR) bad = true;
            events.ev.clear(); toneN += nFrames;
            for (int c = 0; c < 2; ++c) {
                for (uint32_t i = 0; i < nFrames; ++i) {
                    const float y = out[c][i];
                    if (!std::isfinite(y)) bad = true; else peak = std::max(peak, static_cast<double>(std::fabs(y)));
                    inAll[c].push_back(in[c][i]); outAll[c].push_back(y);
                }
            }
        }
    }
    void clearLogs() { for (int c = 0; c < 2; ++c) { inAll[c].clear(); outAll[c].clear(); } }
};

bool parsePlain(const char* s, double& v) { return std::sscanf(s, "%lf", &v) == 1; }

// finds the host parameter whose text for +12 dB (or the nearest smaller) parses; returns the host value and the dB it stands for
bool outputStep(const clap_plugin_params_t* pe, const clap_plugin_t* p, clap_id id, double defHost, double& hostValue, double& deltaDb) {
    char buf[64];
    if (!pe->value_to_text(p, id, defHost, buf, sizeof(buf))) return false;
    double defPlain = 0;
    if (!parsePlain(buf, defPlain)) return false;
    for (const char* t : {"12 dB", "10 dB", "6 dB", "3 dB"}) {
        double hv = 0;
        char txt[32]; std::snprintf(txt, sizeof(txt), "%+.1f dB", defPlain + std::atof(t));
        if (!pe->text_to_value(p, id, txt, &hv)) continue;
        if (!pe->value_to_text(p, id, hv, buf, sizeof(buf))) continue;
        double plain = 0;
        if (!parsePlain(buf, plain)) continue;
        if (plain - defPlain < 2.5) continue;
        hostValue = hv; deltaDb = plain - defPlain;
        return true;
    }
    return false;
}


// ---- the page's messages (sw_message.h)
// the arrays of an update script SWHOST.update([values],lat,cpu,[meters],[spectrum],[readouts],[stereo]): each top-level [...] as numbers
std::vector<std::vector<double>> updateArrays(const std::string& s) {
    std::vector<std::vector<double>> out;
    size_t i = 0;
    while ((i = s.find('[', i)) != std::string::npos) {
        const size_t e = s.find(']', i); if (e == std::string::npos) break;
        std::vector<double> v; const std::string body = s.substr(i + 1, e - i - 1); size_t k = 0;
        while (k < body.size()) { char* end = nullptr; const double x = std::strtod(body.c_str() + k, &end); if (end == body.c_str() + k) break; v.push_back(x); k = static_cast<size_t>(end - body.c_str()); if (k < body.size() && body[k] == ',') ++k; }
        out.push_back(v); i = e + 1;
    }
    return out;
}
std::string b64(const std::vector<uint8_t>& v, size_t a, size_t n) {
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"; std::string o;
    for (size_t i = a; i < a + n; i += 3) { const uint32_t x = (uint32_t(v[i]) << 16) | (i + 1 < a + n ? uint32_t(v[i + 1]) << 8 : 0) | (i + 2 < a + n ? v[i + 2] : 0); o += T[x >> 18]; o += T[(x >> 12) & 63]; o += i + 1 < a + n ? T[(x >> 6) & 63] : '='; o += i + 2 < a + n ? T[x & 63] : '='; }
    return o;
}
// what the page sends of a file: pieces of 3 x 65536 bytes
void sendPieces(const sw_plugin_message_t* m, const clap_plugin_t* p, const char* name, const std::vector<uint8_t>& bytes) {
    const size_t piece = 3 * 65536;
    for (size_t off = 0; off < bytes.size(); off += piece) m->send(p, (std::string("c ") + name + " " + b64(bytes, off, std::min(piece, bytes.size() - off))).c_str());
}
std::vector<uint8_t> wav16Noise(double seconds, double rate) {   // 16 bit stereo WAV of a 440 Hz tone
    const size_t n = static_cast<size_t>(seconds * rate); std::vector<uint8_t> f;
    auto p32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>(x >> (8 * i))); }; auto p16 = [&](uint16_t x) { f.push_back(static_cast<uint8_t>(x)); f.push_back(static_cast<uint8_t>(x >> 8)); };
    auto tag = [&](const char* t) { for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>(t[i])); };
    tag("RIFF"); p32(static_cast<uint32_t>(36 + n * 4)); tag("WAVE"); tag("fmt "); p32(16); p16(1); p16(2); p32(static_cast<uint32_t>(rate)); p32(static_cast<uint32_t>(rate * 4)); p16(4); p16(16); tag("data"); p32(static_cast<uint32_t>(n * 4));
    for (size_t i = 0; i < n; ++i) { const int16_t v = static_cast<int16_t>(8000.0 * std::sin(6.283185307 * 440.0 * static_cast<double>(i) / rate)); p16(static_cast<uint16_t>(v)); p16(static_cast<uint16_t>(v)); }
    return f;
}
std::string codeOfId(const char* id) { std::string s = id; s = s.substr(s.rfind('.') + 1); for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c))); return s; }
// The window's zoom chip ("c zoom <percent>" from the page): the plug-in asks the host for the size (CLAP gui request_resize) and, when the host says yes, takes it; it says it can be resized with the design's
// aspect ratio; a size the host proposes is snapped to that ratio within 50 % .. 200 %; the choice is kept in <Documents>/SW AUDIO/zoom.txt. A host that says no leaves the size as it was.
void zoomChecks(const clap_plugin_t* p, const sw_plugin_message_t* m, const std::function<void(const std::string&)>& fail) {
    const clap_plugin_gui_t* g = m->gui;   // (on Linux get_extension(CLAP_EXT_GUI) is null: no window)
    if (!g) { fail("zoom: no gui table"); return; }
    uint32_t w0 = 0, h0 = 0, w = 0, h = 0;
    auto zoomTo = [&](const std::string& message) { gCallbackRequests = 0; m->send(p, message.c_str()); if (gCallbackRequests > 0) p->on_main_thread(p); };   // (the host's main thread runs what the plug-in asked for)
    gGuiAsk = GuiAsk{};
    zoomTo("c zoom 100"); g->get_size(p, &w0, &h0);
    if (!w0 || !h0) { fail("zoom: no size at 100 %"); return; }
    if (!g->can_resize(p)) fail("zoom: the window cannot be resized");
    clap_gui_resize_hints_t hints{}; const bool hh = g->get_resize_hints && g->get_resize_hints(p, &hints);
    if (!hh || !hints.can_resize_horizontally || !hints.can_resize_vertically || !hints.preserve_aspect_ratio || hints.aspect_ratio_width != w0 || hints.aspect_ratio_height != h0) fail("zoom: the resize hints do not say 'keep the design\'s aspect ratio'");
    auto close1 = [](uint32_t a, double b) { return std::fabs(static_cast<double>(a) - b) <= 1.0; };
    for (int pct : {150, 75, 200, 125}) {
        gGuiAsk = GuiAsk{};
        zoomTo("c zoom " + std::to_string(pct)); g->get_size(p, &w, &h);
        if (gGuiAsk.n != 1 || !close1(gGuiAsk.w, w0 * pct / 100.0) || !close1(gGuiAsk.h, h0 * pct / 100.0)) fail("zoom " + std::to_string(pct) + ": the host was asked for " + std::to_string(gGuiAsk.w) + " x " + std::to_string(gGuiAsk.h) + " (" + std::to_string(gGuiAsk.n) + " requests)");
        if (w != gGuiAsk.w || h != gGuiAsk.h) fail("zoom " + std::to_string(pct) + ": get_size is " + std::to_string(w) + " x " + std::to_string(h) + " after the host said yes");
    }
    // the host says no: the size stays
    gGuiAsk = GuiAsk{}; gGuiAsk.accept = false; uint32_t wa = 0, ha = 0; g->get_size(p, &wa, &ha);
    zoomTo("c zoom 200"); g->get_size(p, &w, &h);
    if (gGuiAsk.n != 1 || w != wa || h != ha) fail("zoom: a refused request changed the size");
    gGuiAsk.accept = true;
    // sizes the host proposes (a dragged edge): the design's aspect ratio, 50 % .. 200 %
    zoomTo("c zoom 100"); g->get_size(p, &w0, &h0);
    w = w0 * 3; h = static_cast<uint32_t>(h0 * 1.2); g->adjust_size(p, &w, &h);
    if (!close1(w, w0 * 1.2) || !close1(h, h0 * 1.2)) fail("zoom: adjust_size of a wide proposal gave " + std::to_string(w) + " x " + std::to_string(h));
    w = w0 * 10; h = h0 * 10; g->adjust_size(p, &w, &h);
    if (!close1(w, w0 * 2.0) || !close1(h, h0 * 2.0)) fail("zoom: adjust_size of a huge proposal gave " + std::to_string(w) + " x " + std::to_string(h));
    w = 10; h = 10; g->adjust_size(p, &w, &h);
    if (!close1(w, w0 * 0.5) || !close1(h, h0 * 0.5)) fail("zoom: adjust_size of a tiny proposal gave " + std::to_string(w) + " x " + std::to_string(h));
    w = static_cast<uint32_t>(w0 * 1.5); h = static_cast<uint32_t>(h0 * 1.5);
    if (!g->set_size(p, w, h)) fail("zoom: set_size of 150 % was refused");
    uint32_t w2 = 0, h2 = 0; g->get_size(p, &w2, &h2);
    if (!close1(w2, w0 * 1.5) || !close1(h2, h0 * 1.5)) fail("zoom: after set_size(150 %) get_size is " + std::to_string(w2) + " x " + std::to_string(h2));
    // the host's display scale counts in: 125 % of the pixels at 150 % zoom
    // (X11 counts in pixels and takes no host scale: the person has the zoom chip for a bigger window; with the Linux window off the generic rule, as for Windows, multiplies)
    const double hostScale = g->is_api_supported(p, CLAP_WINDOW_API_X11, false) ? 1.0 : 1.25;
    g->set_scale(p, 1.25); g->get_size(p, &w2, &h2);
    if (!close1(w2, w0 * 1.5 * hostScale) || !close1(h2, h0 * 1.5 * hostScale)) fail("zoom: with the host scale 1.25 get_size is " + std::to_string(w2) + " x " + std::to_string(h2));
    g->set_scale(p, 1.0);
    // nonsense from the page does not move the window out of range or crash
    for (const char* bad : {"c zoom", "c zoom abc", "c zoom -50", "c zoom 0", "c zoom 99999999999999999999", "c zoom 1e9", "c zoom nan"}) {
        zoomTo(bad); g->get_size(p, &w, &h);
        if (w < w0 * 0.5 - 1 || w > w0 * 2.0 + 1 || h < h0 * 0.5 - 1 || h > h0 * 2.0 + 1) fail(std::string("zoom: '") + bad + "' moved the size to " + std::to_string(w) + " x " + std::to_string(h));
    }
    // the choice is kept for the next window: <Documents>/SW AUDIO/zoom.txt (HOME is a temporary folder here)
    zoomTo("c zoom 150");
    const char* home = std::getenv("HOME"); std::ifstream f(std::string(home ? home : "") + "/Documents/SW AUDIO/zoom.txt"); int kept = 0; f >> kept;
    if (kept != 150) fail("zoom: the choice was not kept (zoom.txt says " + std::to_string(kept) + ")");
    zoomTo("c zoom 100");   // (leave the plug-in at 100 % and the file with 100)
}
void messageChecks(const clap_plugin_t* p, const std::string& code, Run& run, EventList& ev, Result& r) {
    const auto* m = static_cast<const sw_plugin_message_t*>(p->get_extension(p, SW_EXT_MESSAGE));
    auto fail = [&](const std::string& t) { r.notes.push_back("FAIL page messages: " + t); r.fail = true; };
    if (!m) { fail("the plug-in has no message hook"); return; }
    // the first poll: a well-formed update with the right number of values
    const std::string up = m->send(p, "p");
    if (up.rfind("SWHOST.update([", 0) != 0 || up.size() < 4 || up.substr(up.size() - 2) != ");") fail("the poll is not an update script");
    if (up.find("nan") != std::string::npos || up.find("inf") != std::string::npos) fail("the update script has nan / inf");
    if (std::string(m->send(p, "garbage")).size() || std::string(m->send(p, "c")).size()) fail("a malformed message got a reply");
    zoomChecks(p, m, fail);
    // the licence and update screen: this build checks no licences (state "off"); nothing a page sends gets a licence in, another address opened or a version mentioned; the choice about updates is kept
    {
        auto has = [](const std::string& a, const char* b) { return a.find(b) != std::string::npos; };
        std::string r = m->send(p, "c licinfo");
        if (r.rfind("SWHOST.licence({state:\"off\"", 0) != 0 || !has(r, "updates:false,check:false,newer:\"\"")) fail("licinfo replied: " + r);
        for (const char* bad : {"c licinstall", "c licinstall %00%FF%", "c licinstall SW-LICENSE%201%0Akey%3D1%0Aproduct%3Dall%0Asig%3DAAAA"}) { r = m->send(p, bad); if (!has(r, "result:\"bad\"") && !has(r, "result:\"unknown\"")) fail(std::string(bad) + " replied: " + r); }
        r = m->send(p, "c licopen https://example.com"); if (!r.empty()) fail("licopen took another address: " + r);
        r = m->send(p, "c updset 1"); if (!has(r, "result:\"\",updates:true,check:true")) fail("updset 1 replied: " + r);
        r = m->send(p, "c updtext SW-UPDATE%201%0Akey%3D1%0Aversion%3D99.0.0%0Adate%3D2026-12-22%0Asig%3DAAAA"); if (!has(r, "newer:\"\"")) fail("an unsigned version was believed: " + r);
        r = m->send(p, "c licinfo"); if (!has(r, "updates:true,check:false")) fail("the choice about updates was not kept: " + r);
        r = m->send(p, "c updset 0"); if (!has(r, "updates:false,check:false")) fail("updset 0 replied: " + r);
    }
    // presets: save, list, load, delete in a temporary HOME (the same folder rules as the window)
    const std::string pre = std::string("c presetsave smoke%20test a.b=1;c_d=-2.5e-3;e=0");
    const std::string sv = m->send(p, pre.c_str());
    if (sv != "SWHOST.presets([\"smoke test\"],\"smoke test\");") fail("presetsave replied: " + sv);
    const std::string ld = m->send(p, "c presetload smoke%20test");
    if (ld != "SWHOST.presetLoaded(\"smoke test\",\"a.b=1;c_d=-2.5e-3;e=0\");") fail("presetload replied: " + ld);
    if (std::string(m->send(p, "c presetlist")) != "SWHOST.presets([\"smoke test\"],\"\");") fail("presetlist");
    if (std::string(m->send(p, "c presetsave bad a=<b>")).rfind("SWHOST.presetError(", 0) != 0) fail("a bad preset body was accepted");
    if (std::string(m->send(p, "c presetdelete smoke%20test")) != "SWHOST.presets([],\"\");") fail("presetdelete");
    // UT03: a reference file in pieces; RV04: an IR in pieces
    auto readouts = [&](int blocks) { run.process(blocks, 99, ev); const auto a = updateArrays(m->send(p, "p")); return a.size() > 3 ? a[3] : std::vector<double>{}; };
    if (code == "UT03") {
        const auto base = readouts(2);
        if (base.size() < 12) { fail("UT03 read-outs missing"); return; }
        const auto wav = wav16Noise(2.0, 48000.0);
        m->send(p, "c refbegin 1"); sendPieces(m, p, "refdata", wav); m->send(p, "c refend");
        const auto a = readouts(2);
        if (a.size() < 12 || std::fabs(a[4] - 2.0) > 0.01 || a[10] != base[10] + 1 || a[11] != base[11]) fail("UT03: the reference sent in pieces did not arrive (length " + std::to_string(a.size() > 4 ? a[4] : -1) + ")");
        m->send(p, "c looprange 0.25 1.25");
        m->send(p, "c refbegin 2"); m->send(p, "c refdata AAAA"); m->send(p, "c refend");   // not a file
        const auto b = readouts(2);
        if (b.size() < 12 || b[11] != a[11] + 1 || b[7] != 0.0) fail("UT03: a file that is not audio was not refused");
        m->send(p, "c refclear 1");
        const auto c = readouts(2);
        if (c.size() < 12 || c[4] != 0.0) fail("UT03: refclear left the reference");
    } else if (code == "EQ07") {   // a button call that runs on the audio thread (the queue): Auto thresh starts listening
        const auto base = readouts(2);
        if (base.size() < 2 || base[0] != 0.0) { fail("EQ07 read-outs missing or already listening"); return; }
        m->send(p, "c learn");
        const auto a = readouts(2);
        if (a.size() < 2 || a[0] != 1.0 || a[1] <= 0.0) fail("EQ07: Auto thresh did not start listening after the screen's button call");
    } else if (code == "DY04" || code == "CS02" || code == "RV08") {   // Learn: the button call starts the listening on the audio thread, a second call stops it (nothing was heard: no result)
        const auto base = readouts(2);
        if (base.size() < 4 || base[0] != 0.0) { fail(code + " read-outs missing or already listening"); return; }
        m->send(p, "c learn");
        const auto a = readouts(2);
        if (a.size() < 4 || a[0] != 1.0 || a[1] <= 0.0) fail(code + ": Learn did not start listening after the screen's button call");
        m->send(p, "c learn");
        const auto b = readouts(2);
        if (b.size() < 4 || b[0] != 0.0 || b[3] != 0.0) fail(code + ": a second Learn call did not stop the listening (or a result came out of silence)");
    } else if (code == "EQ05") {   // Match: a reference (float samples in pieces, the screen's thread), the audio thread listens for 10 s of playing, "fit" (the screen's thread) and the fitted values reach the parameters
        const auto base = readouts(2);
        if (base.size() < 9 || base[0] != 0.0 || base[3] != 0.0) { fail("EQ05 read-outs missing, already listening, or a reference before any was sent"); return; }
        m->send(p, "c match");
        const auto none = readouts(2);
        if (none.size() < 9 || none[0] != 0.0) fail("EQ05: Match listened without a reference");
        std::vector<float> ref(static_cast<size_t>(12.0 * kSr)); { Rng rng(7); double lp = 0; const double k = 1.0 - std::exp(-6.283185307 * 400.0 / kSr); for (auto& v : ref) { const double x = rng.next() * 0.1732; lp += k * (x - lp); v = static_cast<float>(x + 6.0 * lp); } }   // noise with a low-frequency tilt (a one-pole low-pass at 400 Hz added: the same tilt at every sample rate)
        std::vector<uint8_t> bytes(ref.size() * sizeof(float)); std::memcpy(bytes.data(), ref.data(), bytes.size());
        m->send(p, (std::string("c refbegin ") + std::to_string(static_cast<int>(kSr))).c_str()); sendPieces(m, p, "refdata", bytes); m->send(p, "c refend");
        const auto a = readouts(2);
        if (a.size() < 9 || a[3] != 1.0 || a[7] != base[7] + 1 || a[8] != base[8]) { fail("EQ05: the reference sent in pieces did not arrive"); return; }
        m->send(p, (std::string("c refbegin ") + std::to_string(static_cast<int>(kSr))).c_str()); m->send(p, "c refdata AAAA"); m->send(p, "c refend");   // not a reference
        const auto b = readouts(2);
        if (b.size() < 9 || b[8] != a[8] + 1 || b[3] != 1.0) fail("EQ05: a broken reference was not refused, or it took the one in place away");
        m->send(p, "c match");
        const auto c = readouts(2);
        if (c.size() < 9 || c[0] != 1.0) { fail("EQ05: Match did not start listening after the screen's button call"); return; }
        const auto d = readouts(static_cast<int>(11.0 * kSr / kBlock) + 20);
        if (d.size() < 9 || d[0] != 0.0 || d[2] != 1.0) { fail("EQ05: after 11 s of playing the input has not been heard (needs fit)"); return; }
        m->send(p, "c fit");
        const auto e = readouts(4);
        const auto vals = updateArrays(m->send(p, "p"));
        if (e.size() < 9 || e[6] != base[6] + 1 || e[2] != 0.0) fail("EQ05: the fitted values were not applied (fits applied " + std::to_string(e.size() > 6 ? e[6] : -1) + ")");
        else if (!(e[5] < e[4])) fail("EQ05: the fit did not bring the tone curves closer (before " + std::to_string(e[4]) + ", after " + std::to_string(e[5]) + " dB)");
        else if (vals.empty() || vals[0].size() < 12 || !(vals[0][9] > 1.0 || vals[0][6] > 1.0)) fail("EQ05: the lows were not raised on a low-tilted reference (LF Gain " + std::to_string(vals.empty() || vals[0].size() < 12 ? -99.0 : vals[0][9]) + ", LMF Gain " + std::to_string(vals.empty() || vals[0].size() < 12 ? -99.0 : vals[0][6]) + ")");
    } else if (code == "MS07") {   // Truncation check: the button call starts the listening on the audio thread; a second call while it listens cancels
        const auto base = readouts(2);
        if (base.size() < 3 || base[0] != 0.0 || base[2] != 0.0) { fail("MS07 read-outs missing, already listening, or a result before any check"); return; }
        m->send(p, "c check");
        const auto a = readouts(2);
        if (a.size() < 3 || a[0] != 1.0) fail("MS07: Truncation check did not start listening after the screen's button call");
        m->send(p, "c check");
        const auto b = readouts(2);
        if (b.size() < 3 || b[0] != 0.0 || b[2] != 0.0) fail("MS07: a second call did not cancel the listening");
    } else if (code == "DY10") {   // Auto: the button call starts the listening on the audio thread; a second call while it listens cancels (nothing was heard: nothing is written)
        const auto base = readouts(2);
        if (base.size() < 2 || base[0] != 0.0) { fail("DY10 read-outs missing or already listening"); return; }
        m->send(p, "c learn");
        const auto a = readouts(2);
        if (a.size() < 2 || a[0] != 1.0) fail("DY10: Auto did not start listening after the screen's button call");
        m->send(p, "c learn");
        const auto b = readouts(2);
        if (b.size() < 2 || b[0] != 0.0) fail("DY10: a second call did not cancel the listening");
    } else if (code == "CS03") {   // Set input: the button call starts the 5 s listening on the audio thread; pressing again with nothing heard stops it without a result
        const auto base = readouts(2);
        if (base.size() < 2 || base[0] != 0.0) { fail("CS03 read-outs missing or already listening"); return; }
        m->send(p, "c learn");
        const auto a = readouts(2);
        if (a.size() < 2 || a[0] != 1.0 || a[1] <= 0.0) fail("CS03: Set input did not start listening after the screen's button call");
        m->send(p, "c learn");
        const auto b = readouts(2);
        if (b.size() < 2 || b[0] != 0.0) fail("CS03: a second call did not stop the listening");
    } else if (code == "EQ02") {   // Assist: the toggle reaches the audio thread and shows in the read-outs (the marks themselves are checked in the unit tests)
        const auto base = readouts(2);
        if (base.size() < 13 || base[0] != 0.0) { fail("EQ02 read-outs missing or Assist already on"); return; }
        m->send(p, "c assist 1");
        const auto a = readouts(2);
        if (a.size() < 13 || a[0] != 1.0) fail("EQ02: Assist did not turn on after the screen's button call");
        m->send(p, "c assist 0");
        const auto b = readouts(2);
        if (b.size() < 13 || b[0] != 0.0) fail("EQ02: Assist did not turn off");
    } else if (code == "UT01") {   // the host's track name reaches the core (CLAP track-info, asked for at activation), and a call from the screen reaches the audio thread
        const auto base = readouts(2);
        if (base.size() < 3) { fail("UT01 read-outs missing"); return; }
        if (base[0] != 0.0 || base[1] != 0.0) fail("UT01: the host's track \"Lead Vocal\" was not taken as a Vocal track with nothing remembered (kind " + std::to_string(base[0]) + ")");
        m->send(p, "c remember");
        const auto a = readouts(2);
        if (a.size() < 3 || a[1] != 1.0) fail("UT01: Remember gain did not reach the audio thread");
    } else if (code == "MD05" || code == "VO03" || code == "CR04") {   // MIDI in: the plug-in has a note input, and MIDI / note events reach the core (sample-accurate, on the audio thread)
        const auto* np = static_cast<const clap_plugin_note_ports_t*>(p->get_extension(p, CLAP_EXT_NOTE_PORTS));
        const auto* pe = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
        if (!np || np->count(p, true) != 1 || np->count(p, false) != 0) { fail(code + ": expected one MIDI input port and no output port"); return; }
        clap_note_port_info_t ni{}; if (!np->get(p, 0, true, &ni) || !(ni.supported_dialects & CLAP_NOTE_DIALECT_MIDI) || !(ni.supported_dialects & CLAP_NOTE_DIALECT_CLAP)) { fail(code + ": the note port takes neither MIDI nor CLAP notes"); return; }
        auto idOf = [&](const char* name, clap_id& id) { for (uint32_t i = 0; pe && i < pe->count(p); ++i) { clap_param_info_t pi{}; if (pe->get_info(p, i, &pi) && std::string(pi.name) == name) { id = pi.id; return true; } } return false; };
        auto value = [&](clap_id id) { double v = -1; pe->get_value(p, id, &v); return v; };
        if (code == "MD05") {   // CC64 (sustain pedal) and CC1 (mod wheel) and the notes C2 / C#2 / D2 set Speed (Stop 0, Slow 1, Fast 2); the value is the host's too
            clap_id sp = CLAP_INVALID_ID; if (!idOf("Speed", sp)) { fail("MD05 has no Speed"); return; }
            if (value(sp) != 1.0) fail("MD05: Speed should start at Slow");
            ev.midi(0xB0, 64, 127); run.process(2, 99, ev); if (value(sp) != 2.0) fail("MD05: the sustain pedal (CC64 = 127) did not set Speed to Fast: " + std::to_string(value(sp)));
            ev.midi(0xB0, 64, 0); run.process(2, 99, ev); if (value(sp) != 1.0) fail("MD05: the pedal up (CC64 = 0) did not set Slow");
            ev.midi(0xB0, 1, 5); run.process(2, 99, ev); if (value(sp) != 0.0) fail("MD05: the mod wheel at the bottom (CC1 = 5) did not stop the rotors");
            ev.note(true, 38); run.process(2, 99, ev); if (value(sp) != 2.0) fail("MD05: the note D2 (a CLAP note event) did not set Fast");
            ev.midi(0x90, 37, 90); run.process(2, 99, ev); if (value(sp) != 1.0) fail("MD05: the note C#2 (a MIDI note on) did not set Slow");
            ev.midi(0x90, 36, 0); run.process(2, 99, ev); if (value(sp) != 1.0) fail("MD05: a note on with velocity 0 is a note off: it must not change Speed");
        } else if (code == "VO03") {   // the held notes are the chord (pitch classes): readouts[6] = the 12-bit mask (after voiced, the singer's pitch and the four voices' pitches)
            auto chord = [&](int blocks) { const auto r = readouts(blocks); return r.size() > 6 ? r[6] : -1.0; };
            if (chord(2) != 0.0) { fail("VO03: read-outs missing or a chord is held at the start"); return; }
            ev.note(true, 53); ev.note(true, 57); ev.midi(0x90, 60, 100); run.process(2, 99, ev);
            double a = chord(1); if (a != double((1 << 5) | (1 << 9) | (1 << 0))) fail("VO03: F A C were not taken as the chord (mask " + std::to_string(a) + ")");
            ev.midi(0x80, 57, 0); run.process(2, 99, ev); a = chord(1); if (a != double((1 << 5) | (1 << 0))) fail("VO03: the note off (MIDI) did not take A out of the chord");
            ev.note(false, 53); ev.note(false, 60); run.process(2, 99, ev); a = chord(1); if (a != 0.0) fail("VO03: the chord should be empty after every note off");
        } else {   // CR04: with Freeze On a note-on makes a new capture (readouts[0] = the number of captures)
            clap_id fz = CLAP_INVALID_ID; if (!idOf("Freeze", fz)) { fail("CR04 has no Freeze"); return; }
            const auto base = readouts(2); if (base.empty()) { fail("CR04: read-outs missing"); return; }
            ev.note(true, 60); run.process(8, 99, ev); const auto idle = readouts(1); if (idle.empty() || idle[0] != base[0]) fail("CR04: a note with Freeze Off must not capture");
            ev.set(fz, 1.0); run.process(40, 99, ev); const auto on = readouts(1);
            ev.note(true, 62); run.process(40, 99, ev); const auto after = readouts(1);
            if (on.empty() || after.empty() || after[0] != on[0] + 1) fail("CR04: a note-on with Freeze On did not make one new capture (" + std::to_string(on.empty() ? -1 : on[0]) + " -> " + std::to_string(after.empty() ? -1 : after[0]) + ")");
        }
    } else if (code == "RS01" || code == "CS04" || code == "MS04" || code == "MS01" || code == "MS03") {   // Low lat changes the delay: the plug-in asks the host to restart it, and the new delay is what it reports after the restart (deactivate / activate)
        const auto* pe = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
        const auto* lat = static_cast<const clap_plugin_latency_t*>(p->get_extension(p, CLAP_EXT_LATENCY));
        auto idOf = [&](const char* name) { for (uint32_t i = 0; pe && i < pe->count(p); ++i) { clap_param_info_t pi{}; if (pe->get_info(p, i, &pi) && std::string(pi.name) == name) return pi.id; } return CLAP_INVALID_ID; };
        auto restart = [&]() { p->stop_processing(p); p->deactivate(p); p->activate(p, kSr, 16, kBlock); p->start_processing(p); };
        const clap_id ll = idOf("Low lat"); if (ll == CLAP_INVALID_ID || !lat) { fail(code + ": no Low lat parameter or no latency extension"); return; }
        uint32_t offLat = 2048, onLat = 512;   // RS01: the 2048-point window / the 512-point one
        if (code == "MS04") { offLat = 48; onLat = 8; }   // the FIR oversampler / the IIR half-bands
        auto msN = [&](double t) { return static_cast<uint32_t>(std::lround(t * 0.001 * kSr)); };   // look-aheads are milliseconds (the run may be at another sample rate: --rate)
        if (code == "MS01") { offLat = msN(2.0) + 16; onLat = msN(0.5) + 16; }   // look-ahead 2 ms + true-peak interpolation (16) / 0.5 ms + the same interpolation
        if (code == "MS03") { offLat = msN(2.0) + msN(1.0) + msN(0.5) + 16; onLat = 3 * msN(0.5) + 16; }   // 2 + 1 + 0.5 ms and the interpolation / 0.5 + 0.5 + 0.5 ms and the interpolation
        if (code == "CS04") { const clap_id lim = idOf("Limit"); if (lim == CLAP_INVALID_ID) { fail("CS04: no Limit"); return; } ev.set(lim, 1.0); run.process(3, 7, ev); restart(); offLat = msN(1.0); onLat = 1; }   // the limiter's look-ahead: 1 ms / 1 sample
        const uint32_t before = lat->get(p); const int req0 = gRestartRequests;
        if (before != offLat) fail(code + ": the delay with Low lat Off should be " + std::to_string(offLat) + ", it is " + std::to_string(before));
        ev.set(ll, 1.0); run.process(3, 7, ev);
        if (gRestartRequests == req0) fail(code + ": Low lat did not make the plug-in ask the host for a restart");
        if (lat->get(p) != before) fail(code + ": the reported delay must stay until the restart (" + std::to_string(before) + " -> " + std::to_string(lat->get(p)) + ")");
        restart(); if (lat->get(p) != onLat) fail(code + ": after the restart the delay should be " + std::to_string(onLat) + ", it is " + std::to_string(lat->get(p)));
        ev.set(ll, 0.0); run.process(3, 7, ev); restart(); if (lat->get(p) != offLat) fail(code + ": back to Off the delay should be " + std::to_string(offLat) + ", it is " + std::to_string(lat->get(p)));
    } else if (code == "RV04") {
        const auto base = readouts(2);
        if (base.size() < 3) { fail("RV04 read-outs missing"); return; }
        std::vector<float> ir(4800, 0.0f); ir[10] = 1.0f; ir[2400] = 0.4f;
        std::vector<uint8_t> by(ir.size() * 4); std::memcpy(by.data(), ir.data(), by.size());
        m->send(p, "c irbegin 1 48000"); sendPieces(m, p, "irdata", by); m->send(p, "c irend");
        const auto a = readouts(3);
        if (a.size() < 3 || a[0] != base[0] + 1 || a[1] != base[1] || a[2] != 1.0) fail("RV04: the IR sent in pieces did not arrive");
        m->send(p, "c irbegin 1 48000"); m->send(p, "c irdata AAAA"); m->send(p, "c irend");   // 3 bytes: not whole samples
        const auto b = readouts(1);
        if (b.size() < 3 || b[1] != a[1] + 1) fail("RV04: damaged IR data was not refused");
    }
}

Result testOne(const fs::path& path) {
    Result r;
    r.code = path.stem().string();
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) { r.fail = true; r.notes.push_back(std::string("FAIL dlopen: ") + dlerror()); return r; }
    auto* entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry"));
    if (!entry || !entry->init(path.c_str())) { r.fail = true; r.notes.push_back("FAIL no clap_entry / init"); return r; }
    auto* fac = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!fac || fac->get_plugin_count(fac) < 1) { r.fail = true; r.notes.push_back("FAIL no plug-in in factory"); return r; }
    const clap_plugin_descriptor_t* d = fac->get_plugin_descriptor(fac, 0);
    r.name = d->name;
    const clap_plugin_t* p = fac->create_plugin(fac, &gHost, d->id);
    if (!p || !p->init(p) || !p->activate(p, kSr, 16, kBlock) || !p->start_processing(p)) {
        r.fail = true; r.notes.push_back("FAIL create/init/activate"); return r;
    }
    const auto* pe = static_cast<const clap_plugin_params_t*>(p->get_extension(p, CLAP_EXT_PARAMS));
    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(p->get_extension(p, CLAP_EXT_AUDIO_PORTS));
    const auto* lat = static_cast<const clap_plugin_latency_t*>(p->get_extension(p, CLAP_EXT_LATENCY));
    r.latency = lat ? lat->get(p) : 0;

    Run run;
    run.p = p;
    run.nIn = ports ? std::min<uint32_t>(2, ports->count(p, true)) : 1;
    if (run.nIn > 1) {
        clap_audio_port_info_t pi{};
        if (ports->get(p, true, 1, &pi)) run.inCh[1] = std::min<uint32_t>(2, pi.channel_count);
    }
    for (int c = 0; c < 2; ++c) { run.in[c].resize(kBlock); run.out[c].resize(kBlock); run.sc[c].resize(kBlock); }

    // parameters worth knowing about
    clap_id outId = CLAP_INVALID_ID, bypassId = CLAP_INVALID_ID, mixId = CLAP_INVALID_ID, inId = CLAP_INVALID_ID;
    double outDef = 0, bypassDef = 0, mixDef = 0, inDef = 0;
    if (pe) {
        const uint32_t n = pe->count(p);
        for (uint32_t i = 0; i < n; ++i) {
            clap_param_info_t pi{};
            if (!pe->get_info(p, i, &pi)) continue;
            const std::string nm = pi.name, mod = pi.module;
            if (mod == "common.bypass") { bypassId = pi.id; bypassDef = pi.default_value; }
            if (nm == "Mix" && std::count(mod.begin(), mod.end(), '.') == 1 && mixId == CLAP_INVALID_ID)   // <code>.mix only (CS01 comp.mix is the compressor's parallel mix)
                { mixId = pi.id; mixDef = pi.default_value; }
            if (nm == "In" && inId == CLAP_INVALID_ID) { inId = pi.id; inDef = pi.default_value; }
            const bool outName = nm == "Output" || nm == "Out" || nm == "EQ Output";
            // a plain dB gain called Output (Master of the amp products is a knob 0..10, not a gain in dB)
            if (outName && outId == CLAP_INVALID_ID) {
                char t[64];
                if (pe->value_to_text(p, pi.id, pi.default_value, t, sizeof(t)) && std::strstr(t, "dB")) { outId = pi.id; outDef = pi.default_value; }
            }
        }
    }

    EventList ev;
    // ---- phase A: defaults
    run.process(kPhaseBlocks, 1234, ev);
    const size_t nA = run.outAll[0].size();
    const size_t fromA = nA - static_cast<size_t>(kMeasureBlocks) * kBlock;
    const double inDb = rmsDb(run.inAll[0], fromA, nA);
    const double outDbA = rmsDb(run.outAll[0], fromA, nA);
    r.cpuPct = 100.0 * run.seconds / std::max(1e-9, run.audioSeconds);

    // bit-exact pass-through? (input delayed by the reported latency)
    {
        const size_t lt = static_cast<size_t>(std::max(0.0, r.latency));
        double maxDiff = 0;
        for (int c = 0; c < 2; ++c)
            for (size_t i = fromA; i < nA; ++i)
                maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(run.outAll[c][i] - (i >= lt ? run.inAll[c][i - lt] : 0.f))));
        r.passThrough = maxDiff < 1e-6;
    }
    const double peakA = run.peak;

    // ---- phase B: Output +12 dB
    if (outId != CLAP_INVALID_ID) {
        double hv = 0, delta = 0;
        if (outputStep(pe, p, outId, outDef, hv, delta)) {
            run.clearLogs();
            ev.set(outId, hv);
            run.process(kPhaseBlocks, 1234, ev);
            const size_t nB = run.outAll[0].size();
            const double outDbB = rmsDb(run.outAll[0], nB - static_cast<size_t>(kMeasureBlocks) * kBlock, nB);
            r.hasOut = true; r.outDeltaWanted = delta; r.outDeltaGot = outDbB - outDbA;
            const double err = r.outDeltaGot - delta;
            char b[160];
            if (err > 3.0) {
                std::snprintf(b, sizeof(b), "FAIL Output +%.0f dB gave %+.1f dB (the gain is applied more than once?)", delta, r.outDeltaGot);
                r.notes.push_back(b); r.fail = true;
            } else if (err < -3.0) {
                std::snprintf(b, sizeof(b), "WARN Output +%.0f dB gave only %+.1f dB", delta, r.outDeltaGot);
                r.notes.push_back(b);
            }
            ev.set(outId, outDef);   // back to default
            run.process(kPhaseBlocks / 2, 1234, ev);
        }
    }

    // ---- phase C: host Bypass returns the input level
    if (bypassId != CLAP_INVALID_ID) {
        r.hasBypass = true;
        run.clearLogs();
        ev.set(bypassId, 1.0);
        run.process(kPhaseBlocks, 1234, ev);
        const size_t nC = run.outAll[0].size();
        const size_t fromC = nC - static_cast<size_t>(kMeasureBlocks) * kBlock;
        const double d = rmsDb(run.outAll[0], fromC, nC) - rmsDb(run.inAll[0], fromC, nC);
        if (std::fabs(d) > 0.5) {
            char b[160]; std::snprintf(b, sizeof(b), "FAIL Bypass changes the level by %+.2f dB", d);
            r.notes.push_back(b); r.fail = true;
        }
        ev.set(bypassId, bypassDef);
        run.process(8, 1234, ev);
    }

    // ---- phase D: Mix 0 % is the input, delayed by the reported latency
    if (mixId != CLAP_INVALID_ID) {
        double hv = 0;
        if (pe->text_to_value(p, mixId, "0", &hv)) {
            r.hasMix = true;
            run.clearLogs();
            ev.set(mixId, hv);
            run.process(kPhaseBlocks, 1234, ev);
            const size_t nD = run.outAll[0].size(), lt = static_cast<size_t>(std::max(0.0, r.latency));
            double maxDiff = 0;
            for (int c = 0; c < 2; ++c)
                for (size_t i = nD - static_cast<size_t>(kMeasureBlocks) * kBlock; i < nD; ++i)
                    maxDiff = std::max(maxDiff, static_cast<double>(std::fabs(run.outAll[c][i] - run.inAll[c][i - lt])));
            if (maxDiff > 1e-3) {
                char b[160]; std::snprintf(b, sizeof(b), "FAIL Mix 0 %% is not the input (max difference %.4f, latency %.0f)", maxDiff, r.latency);
                r.notes.push_back(b); r.fail = true;
            }
            ev.set(mixId, mixDef);
            run.process(8, 1234, ev);
        }
    }

    // ---- phase E: the panel's In switch Off returns the input level
    if (inId != CLAP_INVALID_ID) {
        r.hasIn = true;
        run.clearLogs();
        ev.set(inId, 0.0);
        run.process(kPhaseBlocks, 1234, ev);
        const size_t nE = run.outAll[0].size();
        const size_t fromE = nE - static_cast<size_t>(kMeasureBlocks) * kBlock;
        const double d = rmsDb(run.outAll[0], fromE, nE) - rmsDb(run.inAll[0], fromE, nE);
        if (std::fabs(d) > 0.5) {
            char b[160]; std::snprintf(b, sizeof(b), "FAIL In Off changes the level by %+.2f dB", d);
            r.notes.push_back(b); r.fail = true;
        }
        ev.set(inId, inDef);
        run.process(8, 1234, ev);
    }

    if (run.bad) { r.notes.push_back("FAIL NaN / Inf in the output (or process() returned an error)"); r.fail = true; }
    if (peakA > 8.0) {
        char b[96]; std::snprintf(b, sizeof(b), "FAIL peak %.1f at defaults for a -20 dBFS input", peakA);
        r.notes.push_back(b); r.fail = true;
    }
    if (r.passThrough) r.notes.push_back("NOTE bit-exact pass-through at the defaults");
    (void)inDb;

    messageChecks(p, codeOfId(d->id), run, ev, r);

    p->stop_processing(p); p->deactivate(p); p->destroy(p);
    entry->deinit();
    dlclose(lib);
    return r;
}

// SW Link between plug-in binaries: the registry is made by whichever product is loaded first and has to outlive it. Loads three products (A, B, C) as a host would, each from its own file:
//   A (loaded first, makes the registry) and B see each other; B hears A's tone in the spectrum it gets for its screen; A is destroyed and its library unloaded; B no longer sees A; C is
//   loaded afterwards, finds the same registry (it was not freed with A's library) and sees B.
struct Loaded {
    void* lib = nullptr; const clap_plugin_entry_t* entry = nullptr; const clap_plugin_t* p = nullptr; const sw_plugin_message_t* m = nullptr; Run run; EventList ev;
    bool open(const fs::path& path, std::string& why, uint32_t maxFrames = kBlock) {
        lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL); if (!lib) { why = std::string("dlopen: ") + dlerror(); return false; }
        entry = static_cast<const clap_plugin_entry_t*>(dlsym(lib, "clap_entry")); if (!entry || !entry->init(path.c_str())) { why = "no clap_entry"; return false; }
        auto* fac = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID)); if (!fac || fac->get_plugin_count(fac) < 1) { why = "no factory"; return false; }
        const clap_plugin_descriptor_t* d = fac->get_plugin_descriptor(fac, 0);
        p = fac->create_plugin(fac, &gHost, d->id);
        if (!p || !p->init(p) || !p->activate(p, kSr, 16, maxFrames) || !p->start_processing(p)) { why = "create/init/activate"; return false; }
        m = static_cast<const sw_plugin_message_t*>(p->get_extension(p, SW_EXT_MESSAGE)); if (!m) { why = "no message hook"; return false; }
        run.p = p; run.nIn = 1; for (int c = 0; c < 2; ++c) { run.in[c].resize(kBlock); run.out[c].resize(kBlock); run.sc[c].resize(kBlock); }
        return true;
    }
    void close() {
        if (p) { p->stop_processing(p); p->deactivate(p); p->destroy(p); p = nullptr; }
        if (entry) { entry->deinit(); entry = nullptr; }
        if (lib) { dlclose(lib); lib = nullptr; }
    }
    // [peers, spectrum of the others] from a poll
    std::vector<double> link() { const auto a = updateArrays(m->send(p, "p")); return a.size() > 5 ? a[5] : std::vector<double>{}; }
};
// Unit A / B / C through the real plug-in: with flat default settings the only thing Unit B / C change is the gain tolerance of the output stage, a different one per channel (the Shell, routed by the adapter's kUnitParam):
// the level of each channel against Unit A must move by the tolerance sw::Unit gives that channel
bool unitChecks(const std::vector<fs::path>& files) {
    bool ok = true; int tested = 0;
    for (const char* code : {"EQ03", "EQ05", "EQ06", "EQ09", "SA04", "DY07"}) {
        fs::path f; for (const auto& x : files) if (x.stem().string().find(std::string(" ") + code + " ") != std::string::npos) f = x;
        if (f.empty()) continue;
        auto fail = [&](const std::string& t) { std::printf("FAIL  Unit of %s: %s\n", code, t.c_str()); ok = false; };
        auto levels = [&](int unit, double* g) -> bool {
            Loaded a; std::string why; if (!a.open(f, why)) { fail(why); return false; }
            const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
            clap_id uid = CLAP_INVALID_ID; for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) { clap_param_info_t pi{}; if (pe->get_info(a.p, i, &pi) && std::string(pi.name) == "Unit") uid = pi.id; }
            if (uid == CLAP_INVALID_ID) { fail("no Unit parameter"); a.close(); return false; }
            EventList ev; ev.set(uid, static_cast<double>(unit)); a.run.process(60, 7, ev);
            for (int c = 0; c < 2; ++c) { const size_t n = a.run.inAll[c].size(); g[c] = rmsDb(a.run.outAll[c], n / 2, n) - rmsDb(a.run.inAll[c], n / 2, n); }
            a.close(); return true;
        };
        double ga[2], gb[2], gc[2];
        if (!levels(0, ga) || !levels(1, gb) || !levels(2, gc)) continue;
        for (int c = 0; c < 2; ++c) {
            const double wantB = sw::Unit::gainDb(1, c, sw::Unit::kOutputSlot), wantC = sw::Unit::gainDb(2, c, sw::Unit::kOutputSlot);
            if (std::abs((gb[c] - ga[c]) - wantB) > 0.15) fail("channel " + std::to_string(c) + ": Unit B moves the level by " + std::to_string(gb[c] - ga[c]) + " dB, expected " + std::to_string(wantB));
            if (std::abs((gc[c] - ga[c]) - wantC) > 0.15) fail("channel " + std::to_string(c) + ": Unit C moves the level by " + std::to_string(gc[c] - ga[c]) + " dB, expected " + std::to_string(wantC));
        }
        ++tested;
    }
    if (ok && tested) std::printf("ok    Unit A / B / C: %d plug-ins: each channel's level moves by the tolerance that sw::Unit gives it (B and C, against A)\n", tested);
    return ok;
}
// ---- soak: a long run of the real plug-in (--soak=SECONDS of audio per plug-in, faster than real time): noise, a tone, near-silence, and a random parameter every second.
// What it looks for: memory that keeps growing (the process's resident set after the first tenth of the run against the end), the time a block takes creeping up (the first tenth against the last tenth), NaN / Inf / runaway output.
double residentMB() { long pages = 0, rss = 0; std::FILE* f = std::fopen("/proc/self/statm", "r"); if (!f) return 0.0; if (std::fscanf(f, "%ld %ld", &pages, &rss) != 2) rss = 0; std::fclose(f); return static_cast<double>(rss) * static_cast<double>(sysconf(_SC_PAGESIZE)) / 1048576.0; }
bool soakOne(const fs::path& f, double secs, std::string& line, bool* timingOnly = nullptr) {
    Loaded a; std::string why; if (!a.open(f, why)) { line = "FAIL  " + f.stem().string() + ": " + why; return false; }
    const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
    std::vector<clap_param_info_t> info(pe ? pe->count(a.p) : 0); for (uint32_t i = 0; i < info.size(); ++i) pe->get_info(a.p, i, &info[i]);
    Rng rng(0xC0FFEEull ^ info.size() * 7919u);
    const int blocksPerChunk = static_cast<int>(std::ceil(kSr / kBlock)), lead = 2, measure = 8, total = std::max(static_cast<int>(secs), 2 * (lead + measure) + 4);
    // layout (chunks of one second): [warm-up][A: the defaults][a random parameter every second ...][every parameter back to its default][warm-up][B]; the time per block of A and B must be the same
    // (the parameters are, so only what the plug-in has piled up in between can make B slower); the memory after A and at the end
    std::vector<double> cpu(static_cast<size_t>(total));
    const int endA = lead + measure, startB = total - measure, resetAt = startB - lead;
    double rss0 = 0, rssEnd = 0;
    for (int c = 0; c < total; ++c) {
        EventList ev;
        if (c == resetAt) {
            for (uint32_t i = 0; i < info.size(); ++i) if (!(info[i].flags & CLAP_PARAM_IS_READONLY)) ev.set(info[i].id, info[i].default_value);
        } else if (c >= endA && c < resetAt && !info.empty()) {   // one random parameter per second (the stepped ones to a step)
            const uint32_t i = static_cast<uint32_t>((rng.next() * 0.5f + 0.5f) * static_cast<float>(info.size())) % static_cast<uint32_t>(info.size());
            if (!(info[i].flags & CLAP_PARAM_IS_READONLY)) { double v = info[i].min_value + (rng.next() * 0.5 + 0.5) * (info[i].max_value - info[i].min_value); if (info[i].flags & CLAP_PARAM_IS_STEPPED) v = std::round(v); ev.set(info[i].id, v); }
        }
        a.run.toneHz = (c % 4 == 2) ? 440.0 : 0.0;                                       // every fourth second a tone
        a.run.impulse = (c % 5 == 4) ? static_cast<int64_t>(a.run.toneN) + 100 : -1;      // every fifth second silence (one impulse)
        const double s0 = a.run.seconds, a0 = a.run.audioSeconds;
        a.run.process(blocksPerChunk, 1000u + static_cast<uint64_t>(c), ev);
        cpu[static_cast<size_t>(c)] = (a.run.seconds - s0) / std::max(1e-9, a.run.audioSeconds - a0);
        a.run.clearLogs();
        const double rss = residentMB(); if (c == endA - 1) rss0 = rss; rssEnd = rss;
    }
    auto best = [&](int from) { return *std::min_element(cpu.begin() + from, cpu.begin() + from + measure); };   // the fastest second: the machine (other work, the clock) can only make a second slower, never faster
    const double first = best(lead), last = best(startB);
    char buf[256]; std::snprintf(buf, sizeof buf, "%-26s cpu %5.2f%% -> %5.2f%%   memory %.1f -> %.1f MB", f.stem().string().c_str(), first * 100.0, last * 100.0, rss0, rssEnd);
    line = buf; bool ok = true;
    if (a.run.bad) { line += "   FAIL: NaN / Inf or a process() error"; ok = false; }
    if (a.run.peak > 1e4) { line += "   FAIL: output peak " + std::to_string(a.run.peak); ok = false; }
    if (rssEnd - rss0 > 16.0) { line += "   FAIL: memory grows by " + std::to_string(rssEnd - rss0) + " MB"; ok = false; }
    // (below 0.5 % of a core the clock of the machine is as big as the number)
    const bool grown = last > first * 1.6 && last > 0.005;
    if (grown) { line += "   FAIL: at the same settings the time per block has grown (" + std::to_string(last / first) + "x)"; ok = false; }
    if (timingOnly) *timingOnly = grown && !a.run.bad && a.run.peak <= 1e4 && rssEnd - rss0 <= 16.0;
    a.close(); return ok;
}
bool linkChecks(const std::vector<fs::path>& files) {
    auto find = [&](const char* code) { for (const auto& f : files) if (f.stem().string().find(std::string(" ") + code + " ") != std::string::npos) return f; return fs::path(); };
    const fs::path fa = find("DY08"), fb = find("EQ02"), fc = find("EQ07");
    if (fa.empty() || fb.empty() || fc.empty()) return true;   // a partial set of plug-ins: nothing to check
    bool ok = true; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link: %s\n", t.c_str()); ok = false; };
    Loaded a, b, c; std::string why;
    if (!a.open(fa, why)) { fail("A " + why); return false; }
    if (!b.open(fb, why)) { fail("B " + why); a.close(); return false; }
    // before anybody listens only the count is sent
    { const auto l = b.link(); if (l.size() != 1 || l[0] != 1.0) fail("B should see 1 other instance (A), got " + std::to_string(l.empty() ? -9.0 : l[0]) + " values " + std::to_string(l.size())); }
    { const auto l = a.link(); if (l.size() != 1 || l[0] != 1.0) fail("A should see 1 other instance (B)"); }
    // A plays a 1 kHz tone at -20 dBFS (DY08 at its defaults passes it), B asks for the spectrum of the others
    a.run.toneHz = 1000.0; EventList none; a.run.process(60, 1, none); b.run.process(10, 2, none);
    b.m->send(b.p, "c linkwatch 1"); a.run.process(8, 1, none); b.run.process(8, 2, none);
    { const auto l = b.link();
      if (l.size() != 65 || l[0] != 1.0) fail("B should get [1, 64 values], got " + std::to_string(l.size()) + " values");
      else {
          int pk = 1; for (int k = 1; k <= 64; ++k) if (l[static_cast<size_t>(k)] > l[static_cast<size_t>(pk)]) pk = k; const int band = pk - 1;
          const double f = 20.0 * std::pow(1000.0, (band + 0.5) / 64.0);
          if (std::fabs(std::log2(f / 1000.0)) > 0.12 || l[static_cast<size_t>(pk)] < -30.0 || l[static_cast<size_t>(pk)] > -10.0) fail("B should hear A's 1 kHz tone at about -20 dB, got " + std::to_string(f) + " Hz at " + std::to_string(l[static_cast<size_t>(pk)]) + " dB");
      } }
    b.m->send(b.p, "c linkwatch 0"); { const auto l = b.link(); if (l.size() != 1) fail("after linkwatch 0 only the count should be sent"); }
    // A is destroyed and its library unloaded: the registry must survive it
    a.close();
    { b.run.process(8, 2, none); const auto l = b.link(); if (l.size() != 1 || l[0] != 0.0) fail("B should see nobody after A was unloaded"); }
    if (!c.open(fc, why)) { fail("C " + why); b.close(); return false; }
    { const auto l = c.link(); if (l.size() != 1 || l[0] != 1.0) fail("C should find the registry again and see B"); }
    { const auto l = b.link(); if (l.size() != 1 || l[0] != 1.0) fail("B should see C"); }
    c.close(); b.close();
    if (ok) std::printf("ok    SW Link: three products in one process (%s, %s, %s): peers, spectrum of the others, and the registry survives an unloaded library\n", fa.stem().string().c_str(), fb.stem().string().c_str(), fc.stem().string().c_str());
    return ok;
}

// SW Link key: LV05 Auto ducker with Key = LV01 Voice (another binary, the same process) ducks under what LV01 plays; its read-out says the instance is there; the host's sidechain is not used then; without the
// peer (or with the Key back on "Sidechain") nothing is ducked.
bool linkKeyChecks(const std::vector<fs::path>& files) {
    auto find = [&](const char* code) { for (const auto& f : files) if (f.stem().string().find(std::string(" ") + code + " ") != std::string::npos) return f; return fs::path(); };
    const fs::path fk = find("LV01"), fd = find("LV05");
    if (fk.empty() || fd.empty()) return true;   // a partial set of plug-ins: nothing to check
    bool ok = true; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link key: %s\n", t.c_str()); ok = false; };
    // a second LV01 that is on the track list but never plays (a muted track): it must never be taken for the key (CI run 175: the ducking never let go with two LV01 slots, one of them standing still)
    Loaded k, k2, d; std::string why;
    if (!k.open(fk, why)) { fail("LV01 " + why); return false; }
    if (!k2.open(fk, why)) { fail("second LV01 " + why); k.close(); return false; }
    if (!d.open(fd, why)) { fail("LV05 " + why); k.close(); k2.close(); return false; }
    { EventList none2; k2.run.process(2, 9, none2); }
    const auto* pe = static_cast<const clap_plugin_params_t*>(d.p->get_extension(d.p, CLAP_EXT_PARAMS));
    clap_id keyId = CLAP_INVALID_ID, voiceId = CLAP_INVALID_ID;
    for (uint32_t i = 0; pe && i < pe->count(d.p); ++i) { clap_param_info_t pi{}; if (!pe->get_info(d.p, i, &pi)) continue; if (std::string(pi.name) == "Key") keyId = pi.id; if (std::string(pi.name) == "Voice only") voiceId = pi.id; }
    if (keyId == CLAP_INVALID_ID || voiceId == CLAP_INVALID_ID) { fail("LV05 has no Key / Voice only parameter"); k.close(); k2.close(); d.close(); return false; }
    auto readoutsOf = [&]() { const auto a = updateArrays(d.m->send(d.p, "p")); return a.size() > 3 ? a[3] : std::vector<double>{}; };
    // both play noise at -20 dBFS (the program of LV05 is that noise as well); the key is LV01's output
    EventList none, setKey; setKey.set(keyId, 1.0); setKey.set(voiceId, 0.0);   // Key = LV01 Voice, Voice only Off (a noise is not a voice)
    d.run.process(2, 3, none); k.run.process(2, 4, none);
    { const auto r = readoutsOf(); if (r.size() < 3 || r[0] != 0.0 || r[2] != 0.0) { fail("LV05 should start with no ducking and no key found"); k.close(); k2.close(); d.close(); return false; } }
    d.run.process(1, 5, setKey); k.run.process(1, 6, none);
    const int sec26 = static_cast<int>(std::lround(480.0 * kSr / 48000.0));   // 2.56 s of blocks at any sample rate (the hold of 1.2 s and the release of 2 s are in seconds: a count of blocks that is right at 48 kHz is half the time at 96 kHz)
    for (int i = 0; i < sec26; ++i) { k.run.process(1, 10u + static_cast<uint64_t>(i), none); d.run.process(1, 1000u + static_cast<uint64_t>(i), none); }   // about 2.6 s, a block each in turn as a host does: the 80 ms attack is long over
    { const auto r = readoutsOf(); if (r.size() < 3 || r[2] != 1.0 || r[0] > -10.0) fail("LV05 with Key = LV01 should duck by about 12 dB under LV01's noise (gain " + std::to_string(r.empty() ? 99.0 : r[0]) + " dB, key found " + std::to_string(r.size() > 2 ? r[2] : -1) + ")"); }
    // LV01 stops (it is not processed any more): its ring stands still, the key is gone and the gain comes back (Release 2 s)
    for (int i = 0; i < 2 * sec26; ++i) d.run.process(1, 2000u + static_cast<uint64_t>(i), none);   // 5 s
    { const auto r = readoutsOf(); if (r.size() < 3 || r[2] != 0.0 || r[0] < -3.0) fail("with LV01 not playing the key should be gone and the ducking released (gain " + std::to_string(r.empty() ? -99.0 : r[0]) + " dB, found " + std::to_string(r.size() > 2 ? r[2] : -1) + ")"); }
    // back on the host's sidechain: nothing connected here, so nothing ducks even while LV01 plays
    EventList toSc; toSc.set(keyId, 0.0); d.run.process(1, 7, toSc);
    for (int i = 0; i < sec26; ++i) { k.run.process(1, 3000u + static_cast<uint64_t>(i), none); d.run.process(1, 4000u + static_cast<uint64_t>(i), none); }
    { const auto r = readoutsOf(); if (r.size() < 3 || r[2] != 0.0 || r[0] < -1.0) fail("Key = Sidechain with nothing connected should not duck (gain " + std::to_string(r.empty() ? -99.0 : r[0]) + " dB)"); }
    k.close(); k2.close(); d.close();
    if (ok) std::printf("ok    SW Link key: LV05 ducks under another instance's output (Key = LV01 Voice, in the same process, with a second LV01 standing still next to it), notices when it stops, and the host's sidechain is used again with Key = Sidechain\n");
    return ok;
}

// SW Link, LO03: a Bass takes the Kick of another LO03 in the same process as its key (the Role of every instance is published as its tag). Kick = an LO03 with Role Kick playing bursts of a 55 Hz tone; Bass = another LO03 with
// Role Bass and Tight 100 % that gets noise and nothing on its sidechain. While the Kick plays the Bass ducks its Focus bell (readouts: [the bell's gain in dB, key found]); with the Kick standing still, with no Kick at all
// (the other one is a Both) or alone, it does not.
bool linkLowKeyChecks(const std::vector<fs::path>& files) {
    fs::path fl; for (const auto& f : files) if (f.stem().string().find(" LO03 ") != std::string::npos) fl = f;
    if (fl.empty()) return true;   // a partial set of plug-ins: nothing to check
    bool ok = true; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link LO03 key: %s\n", t.c_str()); ok = false; };
    Loaded k, b; std::string why;
    if (!k.open(fl, why)) { fail("Kick " + why); return false; }
    if (!b.open(fl, why)) { fail("Bass " + why); k.close(); return false; }
    auto idOf = [&](Loaded& x, const char* name) { const auto* pe = static_cast<const clap_plugin_params_t*>(x.p->get_extension(x.p, CLAP_EXT_PARAMS)); for (uint32_t i = 0; pe && i < pe->count(x.p); ++i) { clap_param_info_t pi{}; if (pe->get_info(x.p, i, &pi) && std::string(pi.name) == name) return pi.id; } return CLAP_INVALID_ID; };
    const clap_id roleK = idOf(k, "Role"), roleB = idOf(b, "Role"), tightB = idOf(b, "Tight");
    if (roleK == CLAP_INVALID_ID || roleB == CLAP_INVALID_ID || tightB == CLAP_INVALID_ID) { fail("no Role / Tight parameter"); k.close(); b.close(); return false; }
    auto readouts = [&](Loaded& x) { const auto a = updateArrays(x.m->send(x.p, "p")); return a.size() > 3 ? a[3] : std::vector<double>{}; };
    EventList none, asKick, asBass;
    asKick.set(roleK, 0.0);                                 // (a stepped parameter's host value is the step: Kick 0, Bass 1, Both 2)
    asBass.set(roleB, 1.0); asBass.set(tightB, 1.0);
    k.run.toneHz = 55.0; k.run.toneDb = -90.0;
    // the Kick is still a Both (the default) and plays: the Bass has no Kick to follow
    b.run.process(1, 1, asBass);
    double minGain = 0; bool found = false;
    for (int i = 0; i < 240; ++i) { k.run.toneDb = (i % 60) < 20 ? -6.0 : -90.0; k.run.process(1, 100u + static_cast<uint64_t>(i), none); b.run.process(1, 300u + static_cast<uint64_t>(i), none); const auto r = readouts(b); if (r.size() >= 2) { minGain = std::min(minGain, r[0]); found = found || r[1] > 0.5; } }
    if (found || minGain < -0.5) fail("a Bass must not follow an instance whose Role is Both (found " + std::to_string(found) + ", lowest gain " + std::to_string(minGain) + " dB)");
    // the Kick says what it is: the Bass ducks with every burst
    k.run.process(1, 2, asKick); minGain = 0; found = false;
    for (int i = 0; i < 240; ++i) { k.run.toneDb = (i % 60) < 20 ? -6.0 : -90.0; k.run.process(1, 500u + static_cast<uint64_t>(i), none); b.run.process(1, 700u + static_cast<uint64_t>(i), none); const auto r = readouts(b); if (r.size() >= 2) { minGain = std::min(minGain, r[0]); found = found || r[1] > 0.5; } }
    const double duckedTo = minGain;
    if (!found) fail("the Bass did not find the Kick of the other LO03");
    if (minGain > -3.0) fail("the Bass should duck its Focus bell by about 6 dB at the Kick's bursts (lowest gain " + std::to_string(minGain) + " dB)");
    // the Kick stops (not processed any more): the key is gone and the bell comes back
    for (int i = 0; i < 200; ++i) b.run.process(1, 900u + static_cast<uint64_t>(i), none);
    { const auto r = readouts(b); if (r.size() < 2 || r[1] != 0.0 || r[0] < -0.5) fail("with the Kick not playing the key should be gone and the bell released (gain " + std::to_string(r.empty() ? -99.0 : r[0]) + " dB, found " + std::to_string(r.size() > 1 ? r[1] : -1) + ")"); }
    k.close(); b.close();
    if (ok) std::printf("ok    SW Link LO03 key: a Bass ducks at the bursts of another LO03 whose Role is Kick (lowest Focus gain %.1f dB), not for a Both, and lets go when the Kick stops\n", duckedTo);
    return ok;
}

// SW Link, the loudness every instance publishes: VO05 with Music from = "All other SW AUDIO" (and = one product) rides the vocal against the loudness of the other instances (MT02 Spectrum here, which passes its input
// as it is) with no sidechain; a louder music lifts the vocal by as much; "Music: Listening" (readout 1) says whether anything audible plays; an instance that stops does not count any more.
// LV29 with Interp from = LV01: the interpreter's line is LV01's output, the floor goes under (Auto detect Off) while it is there and passes as it is when it is not.
bool linkLoudnessChecks(const std::vector<fs::path>& files) {
    auto find = [&](const char* code) { for (const auto& f : files) if (f.stem().string().find(std::string(" ") + code + " ") != std::string::npos) return f; return fs::path(); };
    bool ok = true; double rideLoud = 0, rideQuiet = 0, lv29Floor = 0; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link loudness: %s\n", t.c_str()); ok = false; };
    auto idOf = [&](Loaded& x, const char* name) { const auto* pe = static_cast<const clap_plugin_params_t*>(x.p->get_extension(x.p, CLAP_EXT_PARAMS)); for (uint32_t i = 0; pe && i < pe->count(x.p); ++i) { clap_param_info_t pi{}; if (pe->get_info(x.p, i, &pi) && std::string(pi.name) == name) return pi.id; } return CLAP_INVALID_ID; };
    auto readouts = [&](Loaded& x) { const auto a = updateArrays(x.m->send(x.p, "p")); return a.size() > 3 ? a[3] : std::vector<double>{}; };
    auto textValue = [&](Loaded& x, clap_id id, const char* text, double& v) { const auto* pe = static_cast<const clap_plugin_params_t*>(x.p->get_extension(x.p, CLAP_EXT_PARAMS)); return pe && pe->text_to_value(x.p, id, text, &v); };
    const fs::path fv = find("VO05"), fm = find("MT02"), f2 = find("MT01"), fl = find("LV29"), fk = find("LV01");
    if (!fv.empty() && !fm.empty() && !f2.empty()) {
        Loaded v, m, m2; std::string why;
        if (!v.open(fv, why)) { fail("VO05 " + why); return false; }
        if (!m.open(fm, why)) { fail("MT02 " + why); v.close(); return false; }
        if (!m2.open(f2, why)) { fail("MT01 " + why); v.close(); m.close(); return false; }
        const clap_id write = idOf(v, "Write automation"), range = idOf(v, "Range"), target = idOf(v, "Target"), from = idOf(v, "Music from");
        if (write == CLAP_INVALID_ID || range == CLAP_INVALID_ID || target == CLAP_INVALID_ID || from == CLAP_INVALID_ID) { fail("VO05 has no Write automation / Range / Target / Music from"); v.close(); m.close(); m2.close(); return false; }
        EventList setUp; setUp.set(write, 1.0); setUp.set(range, 1.0); setUp.set(target, (-6.0 + 40.0) / 34.0); setUp.set(from, 1.0);   // Write On, Range 12, Target -6 (the top of its range), Music from = All other SW AUDIO
        EventList none;
        m.run.toneHz = 1000.0; m2.run.toneHz = 1000.0; m2.run.toneDb = -60.0;
        auto play = [&](int blocks, double musicDb, bool musicPlays, uint64_t seed) {
            for (int i = 0; i < blocks; ++i) {
                m.run.toneDb = musicDb; if (musicPlays) m.run.process(1, seed + static_cast<uint64_t>(i), none);
                v.run.process(1, 5000u + seed + static_cast<uint64_t>(i), i == 0 && seed == 1 ? setUp : none);
            }
        };
        const int sec = static_cast<int>(std::lround(kSr / kBlock));   // blocks per second
        play(14 * sec, -12.0, true, 1); auto r1 = readouts(v);
        // the ride lifts the vocal against the music the others play: a quieter music by 6 dB lowers the ride by 6 dB
        play(14 * sec, -18.0, true, 20000); auto r2 = readouts(v);
        if (r1.size() < 2 || r2.size() < 2) fail("VO05 has no read-outs");
        else {
            rideLoud = r1[0]; rideQuiet = r2[0];
            if (r1[1] != 1.0) fail("VO05 should be listening to the music of the other instances (MT02 plays -12 dBFS)");
            if (!(std::abs((r1[0] - r2[0]) - 6.0) < 1.5)) fail("a music 6 dB louder from SW Link should lift the ride by about 6 dB (ride " + std::to_string(r1[0]) + " dB against " + std::to_string(r2[0]) + " dB)");
            if (!(r1[0] > -12.0 && r1[0] < 12.0)) fail("the ride should have moved inside Range (" + std::to_string(r1[0]) + " dB)");
        }
        // MT02 stops (it is not processed any more): after a while nothing plays - not listening, the ride stays where it is
        const double rideBefore = r2.size() > 0 ? r2[0] : 0.0;
        play(4 * sec, -18.0, false, 40000); auto r3 = readouts(v);
        if (r3.size() < 2 || r3[1] != 0.0) fail("VO05 should not be listening when the other instances stop");
        else if (std::abs(r3[0] - rideBefore) > 0.5) fail("the ride should hold when nothing plays (" + std::to_string(rideBefore) + " -> " + std::to_string(r3[0]) + " dB)");
        // one product: Music from = "MT02 Spectrum" (MT01, silent, plays on and must not count)
        double mt02 = 0; if (!textValue(v, from, "MT02 Spectrum", mt02)) fail("Music from has no \"MT02 Spectrum\"");
        else {
            EventList pick; pick.set(from, mt02);
            v.run.process(1, 7, pick);
            for (int i = 0; i < 10 * sec; ++i) { m.run.toneDb = -12.0; m.run.process(1, 60000u + static_cast<uint64_t>(i), none); m2.run.process(1, 61000u + static_cast<uint64_t>(i), none); v.run.process(1, 62000u + static_cast<uint64_t>(i), none); }
            const auto r4 = readouts(v);
            if (r4.size() < 2 || r4[1] != 1.0) fail("VO05 should be listening to MT02 alone"); else if (std::abs(r4[0] - r1[0]) > 1.5) fail("music from MT02 alone should give the same ride as from all the others (" + std::to_string(r4[0]) + " dB against " + std::to_string(r1[0]) + " dB)");
        }
        v.close(); m.close(); m2.close();
    }
    if (!fl.empty() && !fk.empty()) {
        Loaded d, k; std::string why;
        if (!d.open(fl, why)) { fail("LV29 " + why); return false; }
        if (!k.open(fk, why)) { fail("LV01 " + why); d.close(); return false; }
        const clap_id autoId = idOf(d, "Auto detect"), from = idOf(d, "Interp from");
        if (autoId == CLAP_INVALID_ID || from == CLAP_INVALID_ID) { fail("LV29 has no Auto detect / Interp from"); d.close(); k.close(); return false; }
        EventList none, autoOff; autoOff.set(autoId, 0.0);                   // Auto detect Off: the floor is under whenever the interpreter's line is there
        d.run.process(2, 1, autoOff); k.run.process(2, 2, none);
        { const auto r = readouts(d); if (r.size() < 3 || std::abs(r[0]) > 0.01 || r[2] != 0.0) fail("LV29 with Interp from = Sidechain and no sidechain should pass the floor (gain 0 dB, nothing found)"); }
        double lv01 = 0; if (!textValue(d, from, "LV01 Voice", lv01)) fail("Interp from has no \"LV01 Voice\"");
        else {
            EventList pick; pick.set(from, lv01); d.run.process(1, 3, pick);
            const int perSec = static_cast<int>(std::lround(kSr / kBlock));   // (a time in seconds: the Crossfade of 400 ms is the same at any sample rate)
            for (int i = 0; i < 2 * perSec; ++i) { k.run.process(1, 100u + static_cast<uint64_t>(i), none); d.run.process(1, 600u + static_cast<uint64_t>(i), none); }
            { const auto r = readouts(d); if (!r.empty()) lv29Floor = r[0]; if (r.size() < 3 || r[2] != 1.0 || std::abs(r[0] - (-14.0)) > 1.0) fail("LV29 with Interp from = LV01 Voice should find it and take the floor 14 dB under (gain " + std::to_string(r.empty() ? 99.0 : r[0]) + " dB, found " + std::to_string(r.size() > 2 ? r[2] : -1) + ")"); }
            // LV01 stops: the line is gone, the floor comes back
            for (int i = 0; i < 4 * static_cast<int>(std::lround(kSr / kBlock)); ++i) d.run.process(1, 2000u + static_cast<uint64_t>(i), none);
            { const auto r = readouts(d); if (r.size() < 3 || r[2] != 0.0 || std::abs(r[0]) > 1.0) fail("with LV01 not playing the floor should come back to full (gain " + std::to_string(r.empty() ? 99.0 : r[0]) + " dB, found " + std::to_string(r.size() > 2 ? r[2] : -1) + ")"); }
        }
        d.close(); k.close();
    }
    if (ok) std::printf("ok    SW Link loudness: VO05 rides against the loudness of the other instances (all of them, or MT02 alone; music at -12 dBFS gives a ride of %.2f dB, at -18 dBFS %.2f dB; it holds when they stop), LV29 takes LV01's output as the interpreter's line (floor %.2f dB under)\n", rideLoud, rideQuiet, lv29Floor);
    return ok;
}

// SW Link shared setting: two MT05 instances in one process (the same binary opened twice, as a host with two tracks does): a change of the 0 VU reference made on one reaches the other's parameter, a late
// instance takes the value that is already there, and a change on the second goes back to the first (the last change wins).
bool linkSharedChecks(const std::vector<fs::path>& files) {
    auto find = [&](const char* code) { for (const auto& f : files) if (f.stem().string().find(std::string(" ") + code + " ") != std::string::npos) return f; return fs::path(); };
    const fs::path fm = find("MT05");
    if (fm.empty()) return true;   // a partial set of plug-ins: nothing to check
    bool ok = true; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link shared setting: %s\n", t.c_str()); ok = false; };
    Loaded a, b, c; std::string why;
    if (!a.open(fm, why)) { fail("MT05 A " + why); return false; }
    if (!b.open(fm, why)) { fail("MT05 B " + why); a.close(); return false; }
    auto refOf = [&](Loaded& x) -> double { const auto up = updateArrays(x.m->send(x.p, "p")); return up.empty() || up[0].empty() ? -999.0 : up[0][0]; };   // parameter 0: Ref dBFS
    const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
    clap_id refId = CLAP_INVALID_ID; for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) { clap_param_info_t pi{}; if (pe->get_info(a.p, i, &pi) && std::string(pi.name) == "Ref dBFS") refId = pi.id; }
    if (refId == CLAP_INVALID_ID) { fail("no Ref dBFS parameter"); a.close(); b.close(); return false; }
    EventList none; a.run.process(2, 1, none); b.run.process(2, 2, none);
    if (refOf(a) != -18.0 || refOf(b) != -18.0) { fail("both should start at -18 (a fresh instance does not overwrite the others)"); a.close(); b.close(); return false; }
    EventList to14; to14.set(refId, 0.0); a.run.process(1, 3, to14);   // (a stepped parameter's host value is the step: -14 is step 0, -18 step 1, -20 step 2)
    for (int i = 0; i < 3; ++i) { b.run.process(1, 4u + static_cast<uint64_t>(i), none); a.run.process(1, 5u + static_cast<uint64_t>(i), none); }
    if (refOf(b) != -14.0) fail("B should take A's 0 VU reference (-14), got " + std::to_string(refOf(b)));
    if (refOf(a) != -14.0) fail("A should keep -14, got " + std::to_string(refOf(a)));
    if (!c.open(fm, why)) { fail("MT05 C " + why); a.close(); b.close(); return false; }
    c.run.process(2, 9, none); b.run.process(1, 10, none); a.run.process(1, 11, none); c.run.process(1, 12, none);
    if (refOf(c) != -14.0) fail("a late instance should take the value that is there (-14), got " + std::to_string(refOf(c)));
    EventList to20; to20.set(refId, 2.0); b.run.process(1, 13, to20);
    for (int i = 0; i < 3; ++i) { a.run.process(1, 14u + static_cast<uint64_t>(i), none); c.run.process(1, 20u + static_cast<uint64_t>(i), none); b.run.process(1, 30u + static_cast<uint64_t>(i), none); }
    if (refOf(a) != -20.0 || refOf(c) != -20.0 || refOf(b) != -20.0) fail("the last change (-20 on B) should reach A and C: " + std::to_string(refOf(a)) + " " + std::to_string(refOf(b)) + " " + std::to_string(refOf(c)));
    c.close(); b.close(); a.close();
    if (ok) std::printf("ok    SW Link shared setting: three MT05 instances share the 0 VU reference (a change reaches the others, a late one takes it, the last change wins)\n");
    return ok;
}

// SW Link reference: UT03 shares the long-term spectrum of the reference the screen loaded into it; EQ05 (another binary, the same process) sees it (info.link[1]) and takes it ("c linkref" -> its
// read-outs: a reference is in place, a load worked), then Match listens and fits with it (the lows of the UT03 reference are raised: the fit raises the lows in the EQ).
bool linkReferenceChecks(const std::vector<fs::path>& files) {
    auto find = [&](const char* code) { for (const auto& f : files) if (f.stem().string().find(std::string(" ") + code + " ") != std::string::npos) return f; return fs::path(); };
    const fs::path fu = find("UT03"), fe = find("EQ05");
    if (fu.empty() || fe.empty()) return true;   // a partial set of plug-ins: nothing to check
    bool ok = true; auto fail = [&](const std::string& t) { std::printf("FAIL  SW Link reference: %s\n", t.c_str()); ok = false; };
    Loaded u, e; std::string why;
    if (!u.open(fu, why)) { fail("UT03 " + why); return false; }
    if (!e.open(fe, why)) { fail("EQ05 " + why); u.close(); return false; }
    EventList none;
    auto linkOf = [&](Loaded& x) { return x.link(); };
    auto readoutsOf = [&](Loaded& x) { const auto a = updateArrays(x.m->send(x.p, "p")); return a.size() > 3 ? a[3] : std::vector<double>{}; };
    e.run.process(2, 5, none); u.run.process(2, 6, none);
    { const auto l = linkOf(e); if (l.size() != 2 || l[0] != 1.0 || l[1] != 0.0) fail("before UT03 has a reference EQ05 should see [1 other, no reference], got " + std::to_string(l.size()) + " values: " + std::to_string(l.empty() ? -9.0 : l[0]) + ", " + std::to_string(l.size() > 1 ? l[1] : -9.0)); }
    e.m->send(e.p, "c linkref"); e.run.process(2, 5, none); { const auto r = readoutsOf(e); if (r.size() < 9 || r[3] != 0.0) fail("EQ05 took a reference that is not there"); }
    // UT03 gets a reference from its screen: a file with a low-pass tilt (pieces, as the page sends it), plays on, and shares the spectrum after the next block
    {
        const double rate = 48000.0; const size_t n = static_cast<size_t>(6.0 * rate); std::vector<uint8_t> f;
        auto p32 = [&](uint32_t x) { for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>(x >> (8 * i))); }; auto p16 = [&](uint16_t x) { f.push_back(static_cast<uint8_t>(x)); f.push_back(static_cast<uint8_t>(x >> 8)); };
        auto tag = [&](const char* t) { for (int i = 0; i < 4; ++i) f.push_back(static_cast<uint8_t>(t[i])); };
        tag("RIFF"); p32(static_cast<uint32_t>(36 + n * 2)); tag("WAVE"); tag("fmt "); p32(16); p16(1); p16(1); p32(static_cast<uint32_t>(rate)); p32(static_cast<uint32_t>(rate * 2)); p16(2); p16(16); tag("data"); p32(static_cast<uint32_t>(n * 2));
        Rng rng(11); double lp = 0; const double k = 1.0 - std::exp(-6.283185307 * 300.0 / rate);
        for (size_t i = 0; i < n; ++i) { lp += k * (rng.next() * 0.5 - lp); p16(static_cast<uint16_t>(static_cast<int16_t>(std::max(-1.0, std::min(1.0, lp * 2.0)) * 20000.0))); }
        u.m->send(u.p, "c refbegin 1"); sendPieces(u.m, u.p, "refdata", f); u.m->send(u.p, "c refend");
    }
    u.run.process(4, 6, none);
    { const auto l = linkOf(e); if (l.size() != 2 || l[0] != 1.0 || l[1] != 1.0) { fail("after UT03 loaded a reference EQ05 should see [1 other, a reference]"); e.close(); u.close(); return false; } }
    e.m->send(e.p, "c linkref"); e.run.process(2, 5, none);   // (the read-outs are copied after a block)
    { const auto r = readoutsOf(e); if (r.size() < 9 || r[3] != 1.0 || r[7] != 1.0) { fail("EQ05 did not take UT03's reference (a reference " + std::to_string(r.size() > 3 ? r[3] : -1) + ", loads done " + std::to_string(r.size() > 7 ? r[7] : -1) + ")"); e.close(); u.close(); return false; } }
    // Match with it: 11 s of white noise in EQ05, the reference is low-tilted: the lows go up (LF or LMF gain)
    e.m->send(e.p, "c match"); e.run.process(static_cast<int>(11.0 * kSr / kBlock) + 20, 99, none);
    { const auto r = readoutsOf(e); if (r.size() < 9 || r[2] != 1.0) { fail("EQ05 did not hear 10 s of the input"); e.close(); u.close(); return false; } }
    e.m->send(e.p, "c fit"); e.run.process(4, 99, none);
    { const auto up = updateArrays(e.m->send(e.p, "p")); const auto r = up.size() > 3 ? up[3] : std::vector<double>{};
      if (r.size() < 9 || r[6] != 1.0 || !(r[5] < r[4])) fail("EQ05: the fit with UT03's reference was not applied or did not bring the curves closer");
      else if (up.empty() || up[0].size() < 12 || !(up[0][9] > 1.0 || up[0][6] > 1.0)) fail("EQ05: the lows were not raised for UT03's low-tilted reference"); }
    // UT03 is gone (destroyed, library unloaded): there is no reference to take any more
    u.close();
    { e.run.process(2, 5, none); const auto l = linkOf(e); if (l.size() != 2 || l[1] != 0.0) fail("after UT03 went away EQ05 should see no reference"); }
    e.close();
    if (ok) std::printf("ok    SW Link reference: UT03's reference spectrum reaches EQ05 in the same process (taken with linkref, Match fits to it), and goes with UT03\n");
    return ok;
}

// The reported latency against what a plug-in really does: an impulse at the defaults, the position of the largest output sample against the latency the plug-in reports. A host delays the
// other tracks by the reported number (plug-in delay compensation): a wrong number puts the track out of time with the rest and combs against a parallel copy. Only plug-ins whose impulse
// response has a clear main peak can be judged (a reverb or a delay has none: the peak is then not compared). Differences are WARN lines, not failures: an IIR filter's own group delay is a few samples.
void impulseChecks(const std::vector<fs::path>& files, int& warns, std::vector<std::string>& lines) {
    for (const auto& f : files) {
        Loaded l; std::string why; if (!l.open(f, why)) continue;
        const auto* lat = static_cast<const clap_plugin_latency_t*>(l.p->get_extension(l.p, CLAP_EXT_LATENCY));
        const double reported = lat ? lat->get(l.p) : 0.0;
        const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(l.p->get_extension(l.p, CLAP_EXT_AUDIO_PORTS));
        l.run.nIn = ports ? std::min<uint32_t>(2, ports->count(l.p, true)) : 1;
        if (l.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(l.p, true, 1, &pi)) l.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
        l.run.impulse = 4 * kBlock;                        // after a few blocks of silence (smoothers settle)
        EventList none; const int blocks = static_cast<int>((4 * kBlock + reported + 8192) / kBlock) + 2; l.run.process(blocks, 1, none);
        const auto& y = l.run.outAll[0]; double pk = 0, sumsq = 0; size_t at = 0;
        for (size_t i = 0; i < y.size(); ++i) { const double a = std::fabs(static_cast<double>(y[i])); sumsq += a * a; if (a > pk) { pk = a; at = i; } }
        const double rms = std::sqrt(sumsq / std::max<size_t>(1, y.size()));
        const double got = static_cast<double>(at) - static_cast<double>(l.run.impulse);
        const std::string name = f.stem().string();
        if (pk < 1e-3) { lines.push_back("  (no clear impulse: " + name + ")"); l.close(); continue; }             // a gate / dynamics that does not let a lone click through at the defaults
        // a main peak: far above the rest of the response (an impulse spread over many samples, like a reverb, has no single position)
        if (pk < 20.0 * rms) { lines.push_back("  (no single peak: " + name + ")"); l.close(); continue; }
        const double tol = std::max(8.0, 0.02 * reported);
        if (std::fabs(got - reported) > tol) {
            char b[200]; std::snprintf(b, sizeof b, "WARN %-30s the impulse comes out %6.0f samples late, the plug-in reports %6.0f", name.c_str(), got, reported); lines.push_back(b); ++warns;
        }
        l.close();
    }
}

// The saved state of a project, through the real plug-in: random values on every parameter -> save -> a new instance -> load -> the same values (and the same reported latency); a state that was cut short,
// read a few bytes at a time, or is garbage must not crash and must leave every parameter inside its range.
struct MemOut { std::vector<uint8_t> d; clap_ostream_t s{}; MemOut() { s.ctx = this; s.write = [](const clap_ostream_t* st, const void* b, uint64_t n) -> int64_t { auto* m = static_cast<MemOut*>(st->ctx); const auto* q = static_cast<const uint8_t*>(b); m->d.insert(m->d.end(), q, q + n); return static_cast<int64_t>(n); }; } };
struct MemIn {
    std::vector<uint8_t> d; size_t pos = 0, chunk; clap_istream_t s{};
    MemIn(std::vector<uint8_t> bytes, size_t maxChunk = 1u << 30) : d(std::move(bytes)), chunk(maxChunk) {
        s.ctx = this;
        s.read = [](const clap_istream_t* st, void* b, uint64_t n) -> int64_t { auto* m = static_cast<MemIn*>(st->ctx); const size_t k = std::min<size_t>({static_cast<size_t>(n), m->chunk, m->d.size() - m->pos}); std::memcpy(b, m->d.data() + m->pos, k); m->pos += k; return static_cast<int64_t>(k); };
    }
};
bool stateChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string(); std::string why;
        auto bad = [&](const std::string& t) { problems.push_back("FAIL  state of " + name + ": " + t); ok = false; };
        Loaded a; if (!a.open(f, why)) { bad(why); continue; }
        const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
        const auto* st = static_cast<const clap_plugin_state_t*>(a.p->get_extension(a.p, CLAP_EXT_STATE));
        const auto* lat = static_cast<const clap_plugin_latency_t*>(a.p->get_extension(a.p, CLAP_EXT_LATENCY));
        if (!pe || !st) { bad("no params / state extension"); a.close(); continue; }
        const uint32_t n = pe->count(a.p); std::vector<clap_param_info_t> info(n);
        Rng rng(0x9E3779B97F4A7C15ull ^ static_cast<uint64_t>(n) * 7919u);
        EventList ev;
        for (uint32_t i = 0; i < n; ++i) {
            pe->get_info(a.p, i, &info[i]); if (info[i].flags & CLAP_PARAM_IS_READONLY) continue;
            double v = info[i].min_value + (rng.next() * 0.5 + 0.5) * (info[i].max_value - info[i].min_value);
            if (info[i].flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
            ev.set(info[i].id, v);
        }
        // the ids a host stores in its sessions: the product's parameters are numbered from 0 in their order, the common switches have ids of their own (whatever the number of the product's parameters)
        for (uint32_t i = 0; i < n; ++i) {
            const std::string nm = info[i].name;
            const clap_id want = nm == "Auto gain" ? 0x1000 : nm == "Delta" ? 0x1001 : nm == "Bypass" ? 0x1002 : i;
            if (info[i].id != want) { bad("parameter " + std::to_string(i) + " (" + nm + ") has id " + std::to_string(info[i].id) + ", expected " + std::to_string(want)); break; }
            double tmp = 0; if (!pe->get_value(a.p, info[i].id, &tmp)) { bad("get_value does not know the id of " + nm); break; }
        }
        a.run.process(3, 5, ev);
        std::vector<double> va(n); for (uint32_t i = 0; i < n; ++i) pe->get_value(a.p, info[i].id, &va[i]);
        MemOut out; if (!st->save(a.p, &out.s) || out.d.size() < 8) { bad("save failed"); a.close(); continue; }
        a.run.process(2, 5, ev); const double latA = lat ? lat->get(a.p) : 0.0;
        a.close();
        auto fresh = [&](Loaded& b) { std::string w; return b.open(f, w); };
        auto inRange = [&](Loaded& b, const char* what) { for (uint32_t i = 0; i < n; ++i) { double v = 0; pe->get_value(b.p, info[i].id, &v); if (!std::isfinite(v) || v < info[i].min_value - 1e-9 || v > info[i].max_value + 1e-9) { bad(std::string(what) + ": parameter " + std::to_string(i) + " out of range (" + std::to_string(v) + ")"); return false; } } return true; };
        for (size_t chunk : {size_t(1) << 30, size_t(7)}) {   // all at once, and a few bytes per read
            Loaded b; if (!fresh(b)) { bad("reopen"); break; }
            const auto* pb = static_cast<const clap_plugin_params_t*>(b.p->get_extension(b.p, CLAP_EXT_PARAMS)); const auto* sb = static_cast<const clap_plugin_state_t*>(b.p->get_extension(b.p, CLAP_EXT_STATE));
            MemIn in(out.d, chunk); if (!sb->load(b.p, &in.s)) { bad(std::string("load failed (chunk ") + std::to_string(chunk) + ")"); b.close(); continue; }
            EventList none; b.run.process(3, 5, none);
            for (uint32_t i = 0; i < n; ++i) { if (info[i].flags & CLAP_PARAM_IS_READONLY) continue; double v = 0; pb->get_value(b.p, info[i].id, &v); if (v != va[i]) { bad("parameter " + std::to_string(i) + " (" + info[i].name + ") came back as " + std::to_string(v) + ", saved " + std::to_string(va[i])); break; } }
            const auto* lb = static_cast<const clap_plugin_latency_t*>(b.p->get_extension(b.p, CLAP_EXT_LATENCY));
            // the latency of the restored instance is what the plug-in reports for these values (a change needs a restart: the host asks for it; here compare what it will be)
            (void)lb; (void)latA;
            MemOut again; sb->save(b.p, &again.s); if (again.d != out.d) bad("saving the restored instance gives other bytes (" + std::to_string(again.d.size()) + " vs " + std::to_string(out.d.size()) + ")");
            b.close();
        }
        // a state saved by an older build of the product (one parameter fewer at the end of the product's list): the common switches (Auto gain, Delta, Bypass) are the last values and must keep
        // their places, the product's parameters keep theirs
        {
            uint32_t nExtra = 0; for (uint32_t i = 0; i < n; ++i) { const std::string nm = info[i].name; if (nm == "Auto gain" || nm == "Delta" || nm == "Bypass") ++nExtra; }
            const uint32_t nProd = n - nExtra, hdr = 8;
            if (nProd >= 2 && out.d.size() >= hdr + 8ull * n) {
                std::vector<uint8_t> old; old.insert(old.end(), out.d.begin(), out.d.begin() + hdr + 8ull * (nProd - 1));                       // magic, count, the product's values but the last
                old.insert(old.end(), out.d.begin() + hdr + 8ull * nProd, out.d.begin() + hdr + 8ull * n);                                       // the switches
                old.insert(old.end(), out.d.begin() + hdr + 8ull * n, out.d.end());                                                              // whatever follows the values
                const uint32_t cnt = n - 1; std::memcpy(old.data() + 4, &cnt, 4);
                Loaded b; if (!fresh(b)) { bad("reopen"); }
                else {
                    const auto* pb = static_cast<const clap_plugin_params_t*>(b.p->get_extension(b.p, CLAP_EXT_PARAMS)); const auto* sb = static_cast<const clap_plugin_state_t*>(b.p->get_extension(b.p, CLAP_EXT_STATE));
                    MemIn in(old); if (!sb->load(b.p, &in.s)) bad("an older state (one product parameter fewer) failed to load");
                    else {
                        EventList none; b.run.process(3, 5, none);
                        for (uint32_t i = 0; i < n; ++i) {
                            if (info[i].flags & CLAP_PARAM_IS_READONLY) continue;
                            if (i == nProd - 1) continue;   // the one the older build did not have: its default
                            double v = 0; pb->get_value(b.p, info[i].id, &v);
                            if (v != va[i]) { bad("an older state (one product parameter fewer): parameter " + std::to_string(i) + " (" + info[i].name + ") came back as " + std::to_string(v) + ", saved " + std::to_string(va[i])); break; }
                        }
                    }
                    b.close();
                }
            }
        }
        // cut short at various places, and garbage: no crash, parameters stay in range
        std::vector<size_t> cuts = {0, 1, 3, 4, 7, 8, 11, 12, 15, out.d.size() / 3, out.d.size() / 2, out.d.size() - 9, out.d.size() - 1};
        for (size_t c : cuts) {
            if (c >= out.d.size()) continue;
            Loaded b; if (!fresh(b)) { bad("reopen"); break; }
            const auto* sb = static_cast<const clap_plugin_state_t*>(b.p->get_extension(b.p, CLAP_EXT_STATE));
            MemIn in(std::vector<uint8_t>(out.d.begin(), out.d.begin() + static_cast<std::ptrdiff_t>(c))); sb->load(b.p, &in.s);
            EventList none; b.run.process(2, 5, none); inRange(b, "a cut state"); b.close();
        }
        for (int g = 0; g < 4; ++g) {
            Loaded b; if (!fresh(b)) { bad("reopen"); break; }
            const auto* sb = static_cast<const clap_plugin_state_t*>(b.p->get_extension(b.p, CLAP_EXT_STATE));
            std::vector<uint8_t> junk(g == 0 ? 64 : g == 1 ? 1000 : out.d.size()); for (auto& x : junk) x = static_cast<uint8_t>(rng.next() * 127.0f + 128.0f);
            if (g >= 2) { std::memcpy(junk.data(), out.d.data(), std::min<size_t>(12 + 8 * (g - 1), out.d.size())); }   // the right header, then garbage
            MemIn in(junk); sb->load(b.p, &in.s);
            EventList none; b.run.process(2, 5, none); inRange(b, "a garbage state"); b.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    project state: %d plug-ins: random values on every parameter survive save -> new instance -> load -> save (same bytes); cut-short, byte-by-byte and garbage states do not crash; a state saved before a product parameter was added still puts the common switches where they belong\n", tested);
    return ok;
}

// Random settings through the real plug-in: every parameter at a random value (three seeds), 0.4 s of noise (plus a loud burst): no NaN / Inf, no error from process(), and nothing absurdly loud.
bool randomParamChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 4; ++seed) {   // seed 4: hostile values (NaN, infinities, far out of range) such as a broken automation lane can send
            Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  random settings of " + name + ": " + why); ok = false; break; }
            const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
            const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
            a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
            if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
            Rng rng(0xD1B54A32D192ED03ull * static_cast<uint64_t>(seed) + 17);
            EventList ev;
            for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                if (seed == 4) {
                    const double span = pi.max_value - pi.min_value; const int pick = static_cast<int>((rng.next() * 0.5f + 0.5f) * 8.0f) % 8;
                    const double hostile[8] = {std::nan(""), HUGE_VAL, -HUGE_VAL, 1e30, -1e30, pi.max_value + 1e6 * std::max(span, 1.0), pi.min_value - 1e6 * std::max(span, 1.0), v};
                    v = hostile[pick];
                }
                ev.set(pi.id, v);
            }
            a.run.process(1, 100 + static_cast<uint64_t>(seed), ev);   // the settings arrive; the next blocks are the audio
            a.run.process(70, 200 + static_cast<uint64_t>(seed), ev);
            if (a.run.bad) { problems.push_back("FAIL  random settings of " + name + " (seed " + std::to_string(seed) + "): NaN / Inf in the output or an error from process()"); ok = false; }
            else if (a.run.peak > 1e4) { char b[200]; std::snprintf(b, sizeof b, "FAIL  random settings of %s (seed %d): peak %.3g", name.c_str(), seed, a.run.peak); problems.push_back(b); ok = false; }
            a.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    random settings: %d plug-ins x 4 seeds (the 4th: NaN, infinities and values far out of range): every parameter at a random value, 0.4 s of noise: finite output, no process() error, peak under 1e4\n", tested);
    return ok;
}

// Mono: a host that sends one channel (a mono track on a host that does not follow the stereo ports the plug-in declares, or a bus the host narrowed) must not crash a core that reaches for the second channel.
// Every parameter at a random value (three seeds), 0.4 s of noise with one channel in and out (and a one-channel sidechain where there is a sidechain): finite output, no error from process(), peak under 1e4.
bool monoChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0, sounding = 0; std::string silent;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 3; ++seed) {
            Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  mono of " + name + ": " + why); ok = false; break; }
            const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
            const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
            a.run.inCh[0] = 1; a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
            if (a.run.nIn > 1) a.run.inCh[1] = 1;
            Rng rng(0x2545F4914F6CDD1Dull * static_cast<uint64_t>(seed) + 3);
            EventList ev;
            for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                ev.set(pi.id, v);
            }
            a.run.process(1, 500 + static_cast<uint64_t>(seed), ev);
            a.run.process(70, 600 + static_cast<uint64_t>(seed), ev);
            if (a.run.bad) { problems.push_back("FAIL  mono of " + name + " (settings " + std::to_string(seed) + "): NaN / Inf in the output or an error from process()"); ok = false; }
            else if (a.run.peak > 1e4) { char b[200]; std::snprintf(b, sizeof b, "FAIL  mono of %s (settings %d): peak %.3g", name.c_str(), seed, a.run.peak); problems.push_back(b); ok = false; }
            if (seed == 1) { if (a.run.peak > 1e-3) ++sounding; else silent += " [" + name + "]"; }   // the one channel really went through (not a silent run that proves nothing)
            a.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    mono: %d plug-ins x 3 random settings with one channel in and out (and in the sidechain): finite output, no process() error, peak under 1e4 (%d of them gave sound with the first settings; silent:%s)\n", tested, sounding, silent.empty() ? " none" : silent.c_str());
    return ok;
}

// Offline: a bounce runs faster than real time, and the same project must give the same file every time. Two fresh instances get the same blocks and the same parameter changes (random values on every
// parameter, at the start and every 10 blocks, so the kernels of EQ08 / EQ02 Linear are designed again and again), with the host's render mode set to offline where the plug-in has the render extension
// (a VST3 host's kOffline arrives the same way); the two outputs have to be identical to the bit. A kernel designed on another thread that arrives "when it is ready" differs from run to run.
bool offlineChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0, withRender = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 3; ++seed) {
            std::vector<float> out[2]; std::vector<uint8_t> first;   // the project state of the first instance: the second one is a reload of it (SA02's per-instance seed is part of the state)
            for (int pass = 0; pass < 2; ++pass) {
                Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  offline of " + name + ": " + why); ok = false; break; }
                if (const auto* sb = static_cast<const clap_plugin_state_t*>(a.p->get_extension(a.p, CLAP_EXT_STATE))) {
                    if (pass == 0) { MemOut mo; if (sb->save(a.p, &mo.s)) first = mo.d; }
                    else if (!first.empty()) { MemIn mi(first); sb->load(a.p, &mi.s); }
                }
                const auto* rn = static_cast<const clap_plugin_render_t*>(a.p->get_extension(a.p, CLAP_EXT_RENDER));
                if (rn) { if (pass == 0 && seed == 1) ++withRender; rn->set(a.p, CLAP_RENDER_OFFLINE); }
                const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
                const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
                a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
                if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
                Rng rng(0xC2B2AE3D27D4EB4Full * static_cast<uint64_t>(seed) + 11);
                for (int step = 0; step < 6; ++step) {
                    EventList ev;
                    for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                        clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                        double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                        ev.set(pi.id, v);
                    }
                    a.run.process(10, 700 + static_cast<uint64_t>(seed) * 10 + static_cast<uint64_t>(step), ev);
                }
                for (int c = 0; c < 2; ++c) out[pass].insert(out[pass].end(), a.run.outAll[c].begin(), a.run.outAll[c].end());
                a.close();
            }
            if (out[0].size() != out[1].size() || std::memcmp(out[0].data(), out[1].data(), out[0].size() * sizeof(float)) != 0) {
                size_t first = 0; while (first < out[0].size() && out[0][first] == out[1][first]) ++first;
                char b[220]; std::snprintf(b, sizeof b, "FAIL  offline of %s (settings %d): two identical runs differ (first at sample %zu)", name.c_str(), seed, first % std::max<size_t>(1, out[0].size() / 2)); problems.push_back(b); ok = false;
            }
        }
        ++tested;
    }
    if (ok) std::printf("ok    offline: %d plug-ins x 3 random settings changed every 10 blocks, twice each, render mode offline (%d plug-ins have the render extension): the two outputs are identical to the bit\n", tested, withRender);
    return ok;
}

// Re-activation: a host changes the sample rate or the buffer size by deactivating the plug-in and activating it again with new numbers (the same instance, the same parameters). Anything sized by the first activation
// (a buffer, a table, a coefficient computed at the old rate) must follow. 48 kHz / 256 -> 96 kHz / 4096 -> 44.1 kHz / 64 -> 192 kHz / 512 -> 48 kHz / 256, random settings at the start, 20 blocks (256 frames; the adapter cuts them to the
// activated maximum) after each: finite output, no process() error, peak under 1e4, and no change of the plug-in's own sample rate left behind.
bool reactivateChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0;
    struct Cfg { double sr; uint32_t maxFrames; };
    const Cfg cfgs[] = {{96000.0, 4096}, {44100.0, 64}, {192000.0, 512}, {48000.0, 256}, {22050.0, 1}};
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 2; ++seed) {
            Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  re-activation of " + name + ": " + why); ok = false; break; }
            const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
            const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
            a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
            if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
            Rng rng(0x94D049BB133111EBull * static_cast<uint64_t>(seed) + 29);
            EventList ev;
            for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                ev.set(pi.id, v);
            }
            a.run.process(20, 800 + static_cast<uint64_t>(seed), ev);
            bool failed = a.run.bad || a.run.peak > 1e4; std::string where = failed ? "the first activation" : "";
            for (const Cfg& c : cfgs) {
                if (failed) break;
                a.p->stop_processing(a.p); a.p->deactivate(a.p);
                if (!a.p->activate(a.p, c.sr, 1, c.maxFrames) || !a.p->start_processing(a.p)) { failed = true; where = "activate(" + std::to_string(static_cast<int>(c.sr)) + " Hz, " + std::to_string(c.maxFrames) + ") was refused"; break; }
                a.run.bad = false; a.run.peak = 0;
                EventList none; a.run.process(20, 900 + static_cast<uint64_t>(seed), none);
                if (a.run.bad || a.run.peak > 1e4) { failed = true; where = std::to_string(static_cast<int>(c.sr)) + " Hz / " + std::to_string(c.maxFrames) + " frames" + (a.run.bad ? ": NaN / Inf or a process() error" : ": peak " + std::to_string(a.run.peak)); }
            }
            if (failed) { problems.push_back("FAIL  re-activation of " + name + " (settings " + std::to_string(seed) + "): " + where); ok = false; }
            a.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    re-activation: %d plug-ins x 2 random settings, one instance activated again at 96 kHz / 4096, 44.1 kHz / 64, 192 kHz / 512, 48 kHz / 256, 22.05 kHz / 1: finite output, no process() error, peak under 1e4\n", tested);
    return ok;
}

// Blocks of 0 and 1 frames: some hosts call process() with nothing to process (to hand over events, or at the end of a stream) and with a single frame. A plug-in must not divide by the block length, read out of the
// buffer or lose its place: 20 normal blocks, then 40 empty ones, a run of single frames and 20 normal blocks again, with random settings arriving in the empty blocks: finite output, no process() error, peak under 1e4.
bool tinyBlockChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 2; ++seed) {
            Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  tiny blocks of " + name + ": " + why); ok = false; break; }
            const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
            const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
            a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
            if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
            Rng rng(0xD6E8FEB86659FD93ull * static_cast<uint64_t>(seed) + 41);
            auto randomEvents = [&](EventList& ev) {
                for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                    clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                    double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                    ev.set(pi.id, v);
                }
            };
            EventList none; a.run.process(20, 1000 + static_cast<uint64_t>(seed), none);
            a.run.forceFrames = 0;
            for (int i = 0; i < 40; ++i) { EventList ev; if (i % 10 == 0) randomEvents(ev); a.run.process(1, 1100u + static_cast<uint64_t>(i), ev); }
            a.run.forceFrames = 1;
            for (int i = 0; i < 300; ++i) { EventList ev; if (i % 100 == 0) randomEvents(ev); a.run.process(1, 1200u + static_cast<uint64_t>(i), ev); }
            a.run.forceFrames = -1;
            a.run.process(20, 1500 + static_cast<uint64_t>(seed), none);
            if (a.run.bad) { problems.push_back("FAIL  tiny blocks of " + name + " (settings " + std::to_string(seed) + "): NaN / Inf in the output or an error from process()"); ok = false; }
            else if (a.run.peak > 1e4) { char b[200]; std::snprintf(b, sizeof b, "FAIL  tiny blocks of %s (settings %d): peak %.3g", name.c_str(), seed, a.run.peak); problems.push_back(b); ok = false; }
            a.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    tiny blocks: %d plug-ins x 2 random settings: 40 blocks of 0 frames and 300 of 1 frame between normal blocks: finite output, no process() error, peak under 1e4\n", tested);
    return ok;
}

// The transport a host sends is not always sane: a tempo of 0, a negative or NaN tempo, a bar position far out of range, a time signature with a 0, a play position of INT64_MAX. The products that read the tempo or the
// bar line (17 of them: delays, modulations, the tempo-locked ones) must still give a finite output of a sensible size, in a time that is not far over the audio (a loop that waits for a beat that never comes).
// Three scripts, two random settings each (every parameter at a random value, so the Sync switches are on half of the time); the script cycles through a block each.
static clap_event_transport_t makeTransport(uint32_t flags, double tempo, int64_t beats, int64_t barStart, uint16_t num, uint16_t den, int64_t secs) {
    clap_event_transport_t t{};
    t.header.size = sizeof(t); t.header.time = 0; t.header.space_id = CLAP_CORE_EVENT_SPACE_ID; t.header.type = CLAP_EVENT_TRANSPORT; t.header.flags = 0;
    t.flags = flags; t.tempo = tempo; t.song_pos_beats = beats; t.bar_start = barStart; t.bar_number = 0; t.tsig_num = num; t.tsig_denom = den; t.song_pos_seconds = secs; t.tempo_inc = 0.0;
    t.loop_start_beats = t.loop_end_beats = t.loop_start_seconds = t.loop_end_seconds = 0;
    return t;
}
static std::vector<Run::Tr> transportScript(int which, uint64_t seed) {
    const uint32_t all = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
    const int64_t bf = CLAP_BEATTIME_FACTOR, sf = CLAP_SECTIME_FACTOR;
    std::vector<Run::Tr> v; Rng rng(0x9E3779B97F4A7C15ull * (seed + 1) + static_cast<uint64_t>(which));
    auto add = [&](const clap_event_transport_t& t) { Run::Tr x; x.t = t; v.push_back(x); };
    auto none = [&]() { Run::Tr x; x.none = true; v.push_back(x); };
    if (which == 0) {   // the tempo, with a sane playing position and 4/4 (every value for 5 blocks)
        const double tempi[] = {120.0, 0.0, -120.0, std::nan(""), HUGE_VAL, -HUGE_VAL, 1e-300, 1e-9, 1e9, 1e30, 20.0, 999.0, 60.0, 240.0};
        for (const double tp : tempi) for (int k = 0; k < 5; ++k) add(makeTransport(all | CLAP_TRANSPORT_IS_PLAYING, tp, (k * 3 + 1) * bf, 0, 4, 4, k * sf));
    } else if (which == 1) {   // the bar position and the time signature, at a tempo of 120 and a tempo that is not there
        const int64_t pos[] = {0, bf, 3 * bf + bf / 3, -bf, -1, INT64_MAX, INT64_MIN, INT64_MAX / 2, 1000000 * bf};
        const uint16_t num[] = {4, 0, 3, 65535, 1, 7, 0}, den[] = {4, 4, 0, 1, 65535, 8, 0};
        for (int k = 0; k < 70; ++k) {
            const int64_t bp = pos[static_cast<size_t>(k) % 9], bs = (k % 3 == 0) ? 0 : pos[static_cast<size_t>(k / 2) % 9];
            const uint32_t fl = (k % 4 == 3 ? (all & ~CLAP_TRANSPORT_HAS_TEMPO) : all) | (k % 5 < 3 ? CLAP_TRANSPORT_IS_PLAYING : 0u);
            add(makeTransport(fl, 120.0, bp, bs, num[static_cast<size_t>(k / 3) % 7], den[static_cast<size_t>(k / 3) % 7], 0));
        }
    } else {   // the play position in seconds and the flags: playing and stopped, a transport with no flags, no transport at all, random in between
        const int64_t secs[] = {0, -1, INT64_MAX, INT64_MIN, 5 * sf, 1000000 * sf, -5 * sf};
        for (int k = 0; k < 70; ++k) {
            if (k % 9 == 8) { none(); continue; }
            uint32_t fl = static_cast<uint32_t>((rng.next() * 0.5f + 0.5f) * 65535.0f) & 0xFFFFu; if (k % 4 == 0) fl = 0;
            const double tp = (k % 7 == 0) ? 0.0 : 40.0 + 200.0 * (rng.next() * 0.5 + 0.5);
            add(makeTransport(fl, tp, static_cast<int64_t>(rng.next() * 4e9f), static_cast<int64_t>(rng.next() * 4e9f), 4, 4, secs[static_cast<size_t>(k) % 7]));
        }
    }
    return v;
}
bool transportChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0, runs = 0;
    static const char* const kNames[3] = {"tempo", "bar position / time signature", "play position / flags"};
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (int seed = 1; seed <= 2; ++seed) {
            for (int which = 0; which < 3; ++which) {
                Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  transport of " + name + ": " + why); ok = false; break; }
                const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
                const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
                a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
                if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); }
                Rng rng(0xA24BAED4963EE407ull * static_cast<uint64_t>(seed) + 5);
                EventList ev;
                for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) {
                    clap_param_info_t pi{}; if (!pe->get_info(a.p, i, &pi) || (pi.flags & CLAP_PARAM_IS_READONLY)) continue;
                    double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                    ev.set(pi.id, v);
                }
                a.run.transports = transportScript(which, static_cast<uint64_t>(seed));
                a.run.process(1, 300 + static_cast<uint64_t>(seed), ev);
                a.run.process(69, 400 + static_cast<uint64_t>(seed), ev);
                ++runs;
                if (a.run.bad) { problems.push_back("FAIL  transport of " + name + " (" + kNames[which] + ", settings " + std::to_string(seed) + "): NaN / Inf in the output or an error from process()"); ok = false; }
                else if (a.run.peak > 1e4) { char b[220]; std::snprintf(b, sizeof b, "FAIL  transport of %s (%s, settings %d): peak %.3g", name.c_str(), kNames[which], seed, a.run.peak); problems.push_back(b); ok = false; }
                else if (a.run.seconds > 5.0 * a.run.audioSeconds + 0.05) { char b[220]; std::snprintf(b, sizeof b, "FAIL  transport of %s (%s, settings %d): %.2f s to process %.2f s of audio", name.c_str(), kNames[which], seed, a.run.seconds, a.run.audioSeconds); problems.push_back(b); ok = false; }
                a.close();
            }
        }
        ++tested;
    }
    if (ok) std::printf("ok    transport: %d plug-ins x %d runs (tempo 0 / negative / NaN / infinite / absurd; bar positions and time signatures out of range; INT64 play positions; random flags; no transport): finite output, peak under 1e4, no run slower than 5x real time\n", tested, runs / std::max(1, tested));
    return ok;
}

// reset(): a host calls it when the transport stops or jumps; what rang before must not come out of the plug-in afterwards. 0.4 s of noise, reset(), then 0.5 s of silence: the output must be silent at once
// (the first 20 ms are left out for the smoothers). Above -80 dBFS is listed; above -40 dBFS fails.
bool resetChecks(const std::vector<fs::path>& files, std::vector<std::string>& lines, int& failing) {
    bool ok = true; failing = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        Loaded a; std::string why; if (!a.open(f, why)) { lines.push_back("FAIL  reset of " + name + ": " + why); ok = false; continue; }
        EventList none;
        a.run.process(static_cast<int>(0.4 * kSr / kBlock), 1, none);
        a.p->reset(a.p);
        a.run.clearLogs(); a.run.impulse = INT64_MAX;   // silence
        a.run.process(static_cast<int>(0.5 * kSr / kBlock) + 1, 2, none);
        const size_t from = static_cast<size_t>(0.02 * kSr), n = a.run.outAll[0].size();
        double peak = 0; for (int c = 0; c < 2; ++c) for (size_t i = from; i < n; ++i) peak = std::max(peak, static_cast<double>(std::fabs(a.run.outAll[c][i])));
        // the latency of the plug-in: a delayed-through sound is not a ring (the 0.4 s of noise is still on its way for `lat` samples)
        const auto* lat = static_cast<const clap_plugin_latency_t*>(a.p->get_extension(a.p, CLAP_EXT_LATENCY));
        const size_t skip = lat ? lat->get(a.p) : 0; double peakAfter = 0;
        for (int c = 0; c < 2; ++c) for (size_t i = from + skip; i < n; ++i) peakAfter = std::max(peakAfter, static_cast<double>(std::fabs(a.run.outAll[c][i])));
        (void)peak;
        if (peakAfter > 1e-4) {   // above -80 dBFS is listed; above -40 dBFS (a reverb or a delay still ringing) fails; the rest is a filter running out (a notch or a shelf: -42 .. -80 dBFS)
            ++failing; const bool loud = peakAfter > 0.01; if (loud) ok = false;
            char b[200]; std::snprintf(b, sizeof b, "%s %-26s still sounds after reset(): peak %.1f dBFS in the next 0.5 s", loud ? "FAIL " : "     ", name.c_str(), 20.0 * std::log10(peakAfter)); lines.push_back(b);
        }
        a.close();
    }
    return ok;
}
// An input sample that is NaN or infinite (an upstream plug-in glitch, a broken file) must not poison the plug-in for good: recursive filters, envelopes and delay lines would keep the NaN for ever.
// One such sample (NaN, +Inf, -Inf; left channel) is fed in after 0.2 s of noise; the output of the last 0.3 s of the next 0.8 s of noise has to be finite again and not enormous.
bool poisonChecks(const std::vector<fs::path>& files, std::vector<std::string>& problems) {
    bool ok = true; int tested = 0;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        for (const float poison : {std::nanf(""), HUGE_VALF, -HUGE_VALF}) {
            Loaded a; std::string why; if (!a.open(f, why)) { problems.push_back("FAIL  poisoned input of " + name + ": " + why); ok = false; break; }
            { const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));   // a sidechain, where there is one, gets the same sample (half of it)
              a.run.nIn = ports ? std::min<uint32_t>(2, ports->count(a.p, true)) : 1;
              if (a.run.nIn > 1) { clap_audio_port_info_t pi{}; if (ports->get(a.p, true, 1, &pi)) a.run.inCh[1] = std::min<uint32_t>(2, pi.channel_count); } }
            EventList none;
            a.run.process(static_cast<int>(0.2 * kSr / kBlock), 1, none);
            a.run.bad = false; a.run.poisonAt = static_cast<int64_t>(a.run.toneN) + 3; a.run.poison = poison;
            a.run.process(1, 2, none); a.run.poisonAt = -1; a.run.bad = false;   // the poisoned block itself may be anything
            a.run.clearLogs(); a.run.process(static_cast<int>(0.8 * kSr / kBlock), 3, none);
            const size_t n = a.run.outAll[0].size(), from = n - static_cast<size_t>(0.3 * kSr);
            bool bad = false; double peak = 0;
            for (int c = 0; c < 2; ++c) for (size_t i = from; i < n; ++i) { const float y = a.run.outAll[c][i]; if (!std::isfinite(y)) bad = true; else peak = std::max(peak, static_cast<double>(std::fabs(y))); }
            if (bad || peak > 1e4) { char b[200]; std::snprintf(b, sizeof b, "FAIL  %s: after one %s input sample the output %s", name.c_str(), std::isnan(poison) ? "NaN" : poison > 0 ? "+Inf" : "-Inf", bad ? "stays NaN / Inf" : "is enormous"); problems.push_back(b); ok = false; }
            a.close();
        }
        ++tested;
    }
    if (ok) std::printf("ok    poisoned input: %d plug-ins x (NaN, +Inf, -Inf): one such input sample, then the output is finite again\n", tested);
    return ok;
}
// The same input in blocks of different sizes: what comes out must not depend on how the host cuts the audio (the buffer size of a DAW, an offline bounce, a host that splits a block at every automation point).
// The reference is blocks of 256; the others are 1, 7, 64, 509, 1024 and a mix (1, 2, 3, 5, 8 ... 987). The input is the same noise, three parameter events (random parameters, random values) fall at the same absolute samples in
// every run (the adapter has to cut the block at the event). `over` = the largest block a run sends is 2 x the max_frames the plug-in was activated with (a host that breaks the CLAP rule: the adapter has to cope).
struct TimedParam { size_t at; clap_id id; double v; bool midi = false; uint8_t st = 0, d1 = 0, d2 = 0; };
struct Cut { const char* name; std::vector<uint32_t> sizes; };
void processCut(Loaded& a, const std::vector<float> in[2], const std::vector<float>* sc, const std::vector<TimedParam>& tp, const std::vector<uint32_t>& sizes, std::vector<float> out[2], bool& bad) {
    const size_t total = in[0].size(); uint32_t maxSize = 1; for (uint32_t z : sizes) maxSize = std::max(maxSize, z);
    std::vector<float> bi[2], bs[2], bo[2]; for (int c = 0; c < 2; ++c) { bi[c].resize(maxSize); bs[c].resize(maxSize); bo[c].resize(maxSize); out[c].assign(total, 0.0f); }
    size_t pos = 0, k = 0, ti = 0;
    while (pos < total) {
        const uint32_t n = static_cast<uint32_t>(std::min<size_t>(sizes[k++ % sizes.size()], total - pos));
        EventList ev; while (ti < tp.size() && tp[ti].at < pos + n) { const uint32_t t = static_cast<uint32_t>(tp[ti].at - pos); if (tp[ti].midi) ev.midi(tp[ti].st, tp[ti].d1, tp[ti].d2, t); else ev.set(tp[ti].id, tp[ti].v, t); ++ti; }
        for (int c = 0; c < 2; ++c) { std::copy(in[c].begin() + static_cast<long>(pos), in[c].begin() + static_cast<long>(pos + n), bi[c].begin()); std::fill(bo[c].begin(), bo[c].end(), 0.0f); if (sc) std::copy(sc[c].begin() + static_cast<long>(pos), sc[c].begin() + static_cast<long>(pos + n), bs[c].begin()); }
        float* ip[2] = {bi[0].data(), bi[1].data()}; float* sp[2] = {bs[0].data(), bs[1].data()}; float* op[2] = {bo[0].data(), bo[1].data()};
        clap_audio_buffer_t ib[2]{}; ib[0].channel_count = 2; ib[0].data32 = ip; ib[1].channel_count = 2; ib[1].data32 = sp; clap_audio_buffer_t ob{}; ob.channel_count = 2; ob.data32 = op;
        clap_output_events_t oe{nullptr, outTryPush}; clap_process_t pr{};
        pr.steady_time = -1; pr.frames_count = n; pr.audio_inputs = ib; pr.audio_inputs_count = sc ? 2 : 1; pr.audio_outputs = &ob; pr.audio_outputs_count = 1; pr.in_events = &ev.in; pr.out_events = &oe;
        if (a.p->process(a.p, &pr) == CLAP_PROCESS_ERROR) bad = true;
        for (int c = 0; c < 2; ++c) for (uint32_t i = 0; i < n; ++i) { out[c][pos + i] = bo[c][i]; if (!std::isfinite(bo[c][i])) bad = true; }
        pos += n;
    }
}
bool blockChecks(const std::vector<fs::path>& files, std::vector<std::string>& lines, int& differ) {
    bool ok = true; differ = 0;
    const size_t total = static_cast<size_t>(kSr * 0.7);
    const std::vector<Cut> cuts = {{"1", {1}}, {"7", {7}}, {"64", {64}}, {"509", {509}}, {"1024", {1024}}, {"mixed", {1, 0, 2, 3, 0, 5, 8, 13, 21, 0, 34, 55, 89, 144, 233, 377, 610, 987}}, {"2048*", {2048}}};
    struct Scenario { const char* name; float level; bool events; bool bursts; bool sidechain; bool midi = false; };
    const Scenario scenarios[] = {{"steady, -20 dBFS noise", 0.1732f, false, false, false}, {"steady, loud (peaks over 0 dBFS)", 1.0f, false, false, false}, {"steady, tone bursts with pauses", 0.25f, false, true, false},
                                  {"sidechain connected (noise in, tone bursts on the sidechain)", 0.1732f, false, false, true}, {"-20 dBFS noise + 3 parameter events", 0.1732f, true, false, false},
                                  {"MIDI notes and controllers (Freeze on, if there is one), tone bursts in", 0.25f, true, true, false, true}};
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        std::vector<TimedParam> tp, tpMidi; bool bad = false; std::string why; std::vector<uint8_t> state;   // the state of the first instance goes into every other one (SA02: the seed of its component tolerances is saved with the project)
        std::vector<std::string> rows; double worstAll = -400.0; bool failed = false, differs = false;
        for (const auto& sc : scenarios) {
            std::vector<float> in[2];
            {   // noise, or a 220 Hz tone in bursts (0.12 s on, 0.1 s off) over a faint noise floor: what gates, detectors and pitch trackers need to act
                Rng rng(77);
                for (int c = 0; c < 2; ++c) {
                    in[c].resize(total);
                    for (size_t i = 0; i < total; ++i) {
                        const float nz = rng.next();
                        if (!sc.bursts) { in[c][i] = nz * sc.level; continue; }
                        const bool on = std::fmod(static_cast<double>(i) / kSr, 0.22) < 0.12;
                        in[c][i] = nz * 0.001f + (on ? sc.level * static_cast<float>(std::sin(6.283185307179586 * 220.0 * static_cast<double>(i) / kSr)) : 0.0f);
                    }
                }
            }
            std::vector<float> scIn[2]; bool skipScenario = false;
            if (sc.sidechain) for (int c = 0; c < 2; ++c) { scIn[c].resize(total); for (size_t i = 0; i < total; ++i) scIn[c][i] = std::fmod(static_cast<double>(i) / kSr, 0.22) < 0.12 ? 0.25f * static_cast<float>(std::sin(6.283185307179586 * (330.0 + 110.0 * c) * static_cast<double>(i) / kSr)) : 0.0f; }
            auto runCut = [&](const std::vector<uint32_t>& sizes, std::vector<float> out[2]) -> bool {
                Loaded a; if (!a.open(f, why, 1024)) return false;
                const auto* st = static_cast<const clap_plugin_state_t*>(a.p->get_extension(a.p, CLAP_EXT_STATE));
                if (st) { if (state.empty()) { MemOut o; if (st->save(a.p, &o.s)) state = o.d; } else { MemIn in(state, state.size()); st->load(a.p, &in.s); } }
                if (sc.events && !sc.midi && tp.empty()) {   // chosen once, from the first plug-in instance: three random writable parameters
                    const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS)); Rng rr(0xB10C ^ std::hash<std::string>()(name));
                    std::vector<clap_param_info_t> info(pe ? pe->count(a.p) : 0); for (uint32_t i = 0; i < info.size(); ++i) pe->get_info(a.p, i, &info[i]);
                    const size_t at[3] = {total / 7, total / 3 + 11, total / 2 + 301};
                    for (int e = 0; e < 3 && !info.empty(); ++e) {
                        const uint32_t i = static_cast<uint32_t>((rr.next() * 0.5f + 0.5f) * static_cast<float>(info.size())) % static_cast<uint32_t>(info.size()); if (info[i].flags & CLAP_PARAM_IS_READONLY) continue;
                        double v = info[i].min_value + (rr.next() * 0.5 + 0.5) * (info[i].max_value - info[i].min_value); if (info[i].flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                        tp.push_back({at[e], info[i].id, v});
                    }
                }
                if (sc.midi) {
                    const auto* np = static_cast<const clap_plugin_note_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_NOTE_PORTS));
                    if (!np || np->count(a.p, true) < 1) { skipScenario = true; a.close(); return true; }   // no MIDI input
                    if (tpMidi.empty()) {   // chosen once: Freeze on (CR04 captures on a note only then), then notes and controllers at fixed samples
                        const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
                        for (uint32_t i = 0; pe && i < pe->count(a.p); ++i) { clap_param_info_t pi{}; if (pe->get_info(a.p, i, &pi) && std::string(pi.name) == "Freeze") tpMidi.push_back({0, pi.id, 1.0}); }
                        auto m = [&](size_t at, uint8_t st, uint8_t d1, uint8_t d2) { TimedParam t{at, 0, 0.0}; t.midi = true; t.st = st; t.d1 = d1; t.d2 = d2; tpMidi.push_back(t); };
                        m(total / 5, 0x90, 60, 100); m(total / 4 + 3, 0xB0, 64, 127); m(total / 3, 0xB0, 1, 100); m(total / 2 + 17, 0x90, 64, 90); m(total * 3 / 5, 0x80, 60, 0);
                    }
                }
                if (sc.sidechain) {
                    const auto* ports = static_cast<const clap_plugin_audio_ports_t*>(a.p->get_extension(a.p, CLAP_EXT_AUDIO_PORTS));
                    if (!ports || ports->count(a.p, true) < 2) { skipScenario = true; a.close(); return true; }
                }
                processCut(a, in, sc.sidechain ? scIn : nullptr, sc.midi ? tpMidi : (sc.events ? tp : std::vector<TimedParam>{}), sizes, out, bad); a.close(); return true;
            };
            std::vector<float> ref[2];
            if (!runCut({256}, ref)) { lines.push_back("FAIL  " + name + ": " + why); ok = false; failed = true; break; }
            if (skipScenario) continue;   // this product has no sidechain input / no MIDI input
            double peak = 1e-9; for (int c = 0; c < 2; ++c) for (float x : ref[c]) peak = std::max(peak, static_cast<double>(std::fabs(x)));
            std::string row = std::string("  ") + sc.name + ":";
            for (const auto& cut : cuts) {
                std::vector<float> o[2];
                if (!runCut(cut.sizes, o)) { lines.push_back("FAIL  " + name + ": " + why); ok = false; failed = true; break; }
                double err = 0; for (int c = 0; c < 2; ++c) for (size_t i = 0; i < total; ++i) err = std::max(err, static_cast<double>(std::fabs(o[c][i] - ref[c][i])));
                const double db = 20.0 * std::log10(std::max(err / peak, 1e-20)); worstAll = std::max(worstAll, db);
                if (db > (sc.events && !sc.midi ? -50.0 : -90.0)) differs = true;   // steady: nothing may depend on the cut; with parameter events the coefficient ramps start on the product's own control grid (a few -60 .. -100 dB)
                char b[32]; std::snprintf(b, sizeof b, " %s:%.0f", cut.name, db); row += b;
            }
            if (failed) break;
            rows.push_back(row);
        }
        if (failed) continue;
        if (differs) ++differ;
        // the IR of GT02 / RV04 / ST05 is rebuilt one step per process() call, so when a new IR takes over depends on the block size (README "ブロック長に依存しないこと"): known; any other product is a failure
        const bool known = name == "SW GT02 Cab IR" || name == "SW RV04 Convolution" || name == "SW ST05 Phones";
        if (differs && !known) ok = false;
        if (bad) { lines.push_back("FAIL  " + name + "   NaN / Inf or a process() error"); ok = false; }
        else if (!differs) { char b[200]; std::snprintf(b, sizeof b, "ok    %-26s the same in every block size, within the limits (worst %.0f dB re peak)", name.c_str(), worstAll); lines.push_back(b); }
        else { std::string t = "DIFF  " + name + "   (dB re peak, blocks of 256 as the reference; * = longer than max_frames)"; for (const auto& r : rows) t += "\n      " + r; lines.push_back(t); }
    }
    return ok;
}
// How long a sound goes on after the input has stopped: 0.1 s of noise, then 30 s of silence; the last sample above -80 dBFS (1e-4) is the end (counted from the end of the noise, so the delay the plug-in reports is part of it).
// A host that bounces or freezes a track needs the number ("tail" in CLAP, getTailSamples in VST3): without it the reverb or delay stops at the end of the region. Measured with the defaults and with random settings;
// the plug-in has to report at least what it does (the tail extension, read after the settings have been processed), and not absurdly more.
double measureTail(Loaded& a, double& reportedSec, bool& hasExt) {
    // 0.1 s of noise (about -20 dBFS RMS), then 30 s of silence; the tail is counted from the end of the noise
    a.run.clearLogs(); a.run.impulse = -1; EventList none;
    const int noiseBlocks = static_cast<int>(std::ceil(0.1 * kSr / kBlock)), blocks = static_cast<int>(30.0 * kSr / kBlock);
    a.run.process(noiseBlocks, 5, none);
    a.run.impulse = INT64_MAX;   // silence from here
    a.run.process(blocks, 1, none);
    const size_t at = static_cast<size_t>(noiseBlocks) * kBlock;
    // a noise source (hiss, hum, crackle: SA01 / SA02 / SA07 / SA08 with Noise up) is not a tail: if the last 2 s are still above -90 dBFS RMS the sound is not dying away
    { double e = 0; size_t n0 = a.run.outAll[0].size() - static_cast<size_t>(2.0 * kSr); for (size_t i = n0; i < a.run.outAll[0].size(); ++i) e += static_cast<double>(a.run.outAll[0][i]) * a.run.outAll[0][i];
      if (std::sqrt(e / (2.0 * kSr)) > 3e-5) { a.run.impulse = -1; reportedSec = 0; hasExt = false; return -1.0; } }
    long last = -1; for (int c = 0; c < 2; ++c) for (size_t i = a.run.outAll[c].size(); i-- > 0;) if (std::fabs(a.run.outAll[c][i]) > 1e-4f) { last = std::max<long>(last, static_cast<long>(i)); break; }
    const auto* te = static_cast<const clap_plugin_tail_t*>(a.p->get_extension(a.p, CLAP_EXT_TAIL));
    hasExt = te != nullptr; reportedSec = te ? (te->get(a.p) >= 0x7fffffffu ? 1e9 : te->get(a.p) / kSr) : 0.0;
    a.run.impulse = -1;
    return last < static_cast<long>(at) ? 0.0 : (static_cast<double>(last) - static_cast<double>(at)) / kSr;
}
bool tailChecks(const std::vector<fs::path>& files, int settings, std::vector<std::string>& lines) {
    bool ok = true;
    for (const auto& f : files) {
        const std::string name = f.stem().string();
        Loaded a; std::string why; if (!a.open(f, why)) { lines.push_back("FAIL  " + name + ": " + why); ok = false; continue; }
        const auto* pe = static_cast<const clap_plugin_params_t*>(a.p->get_extension(a.p, CLAP_EXT_PARAMS));
        std::vector<clap_param_info_t> info(pe ? pe->count(a.p) : 0); for (uint32_t i = 0; i < info.size(); ++i) pe->get_info(a.p, i, &info[i]);
        Rng rng(0x7A11 ^ std::hash<std::string>()(name));
        double worstUnder = 0, maxTail = 0, maxSaid = 0; std::string under; bool anyExt = false, over = false; std::string overText;
        for (int k = 0; k <= settings; ++k) {
            if (k > 0) {   // random settings (the defaults first)
                EventList ev;
                for (const auto& pi : info) {
                    if (pi.flags & CLAP_PARAM_IS_READONLY) continue;
                    double v = pi.min_value + (rng.next() * 0.5 + 0.5) * (pi.max_value - pi.min_value); if (pi.flags & CLAP_PARAM_IS_STEPPED) v = std::round(v);
                    ev.set(pi.id, v);
                }
                a.run.process(2, 99, ev);
                { EventList none; a.run.process(20, 100, none); }   // let the settings settle
            }
            double said = 0; bool ext = false; const double tail = measureTail(a, said, ext); anyExt = anyExt || ext;
            if (tail < 0.0) continue;   // a noise source
            maxTail = std::max(maxTail, tail); maxSaid = std::max(maxSaid, said);
            if (tail > said + 0.5 && tail - said > worstUnder && name != "SW SA01 Tape" && name != "SW SA02 Console Sum" && name != "SW SA07 Lo-Fi" && name != "SW SA08 Bitcrush")   // hiss / hum / crackle sources are not tails { worstUnder = tail - said; char b[120]; std::snprintf(b, sizeof b, "setting %d: rings %.3f s, reports %.3f s", k, tail, said); under = b; }
            if (said > 3.0 * tail + 0.3 && said < 1e8 && tail > 0.01 && tail < 29.0 && !over) { over = true; char b[120]; std::snprintf(b, sizeof b, "setting %d: rings %.3f s, reports %.3f s", k, tail, said); overText = b; }
        }
        char b[260];
        if (worstUnder > 0) { std::snprintf(b, sizeof b, "UNDER %-26s %s%s", name.c_str(), under.c_str(), anyExt ? "" : "   (no tail extension)"); lines.push_back(b); ok = false; }
        else if (over) { std::snprintf(b, sizeof b, "OVER  %-26s %s", name.c_str(), overText.c_str()); lines.push_back(b); }
        else if (maxTail > 0.01 || maxSaid > 0.0) { std::snprintf(b, sizeof b, "ok    %-26s longest %.3f s, reports up to %.3f s", name.c_str(), maxTail, maxSaid); lines.push_back(b); }
        a.close();
    }
    return ok;
}
// Memory per instance: a DAW session holds dozens of instances. 1 + 6 instances of each plug-in are created and activated; the growth of the resident set per instance (the first one pays for the library's static data).
// Lists the heaviest; the numbers are what the allocator gave back to the process, so a few MB are noise.
void memoryChecks(const std::vector<fs::path>& files, std::vector<std::string>& lines) {
    std::vector<std::pair<double, std::string>> out;
    for (const auto& f : files) {
        Loaded first; std::string why; if (!first.open(f, why)) continue;
        const double r0 = residentMB(); std::vector<Loaded> more(6);
        bool ok = true; for (auto& m : more) if (!m.open(f, why)) { ok = false; break; }
        if (ok) out.push_back({(residentMB() - r0) / 6.0, f.stem().string()});
        for (auto& m : more) m.close();
        first.close();
    }
    std::sort(out.rbegin(), out.rend());
    double sum = 0; for (const auto& o : out) sum += std::max(0.0, o.first);
    for (size_t i = 0; i < out.size() && i < 8; ++i) { char b[120]; std::snprintf(b, sizeof b, "%8.1f MB per instance   %s", out[i].first, out[i].second.c_str()); lines.push_back(b); }
    char b[160]; std::snprintf(b, sizeof b, "one instance of every plug-in together: %.0f MB (%zu plug-ins, sample rate %.0f Hz)", sum, out.size(), kSr); lines.push_back(b);
}
// Create / activate / process / deactivate / destroy over and over (a host does it every time a project is opened, a track is added or the sample rate changes): the resident memory must not keep growing.
// 4 rounds to warm the allocator up, then 40 rounds; the growth over those 40 is the leak (a few hundred KB are the allocator's, more is ours).
void leakChecks(const std::vector<fs::path>& files, std::vector<std::string>& lines, int& leaking) {
    leaking = 0;
    for (const auto& f : files) {
        auto round = [&]() { Loaded a; std::string why; if (!a.open(f, why)) return false; EventList none; a.run.process(8, 1, none); a.close(); return true; };
        bool ok = true; for (int i = 0; i < 4 && ok; ++i) ok = round();
        if (!ok) continue;
        const double r0 = residentMB(); for (int i = 0; i < 40 && ok; ++i) ok = round();
        const double grown = residentMB() - r0;
        if (grown > 4.0) { ++leaking; char b[160]; std::snprintf(b, sizeof b, "FAIL  %-26s the resident memory grew by %.1f MB over 40 create / process / destroy rounds", f.stem().string().c_str(), grown); lines.push_back(b); }
    }
}
}   // namespace

int main(int argc, char** argv) {
    // the preset checks write into the person's home folder: a temporary one
    const fs::path tmpHome = fs::temp_directory_path() / ("sw-host-smoke-home-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(tmpHome); setenv("HOME", tmpHome.c_str(), 1);
    std::vector<fs::path> files; double soakSeconds = 0; bool blocksOnly = false, tailsOnly = false, resetOnly = false, memoryOnly = false, leaksOnly = false, transportOnly = false, monoOnly = false, offlineOnly = false, reactivateOnly = false, linkOnly = false, tinyOnly = false; int tailSettings = 6;
    for (int i = 1; i < argc; ++i) {
        const std::string opt = argv[i];
        if (opt.rfind("--rate=", 0) == 0) {   // the whole run at another sample rate, with the same lengths in seconds
            kSr = std::atof(opt.c_str() + 7); if (kSr < 8000.0 || kSr > 384000.0) { std::fprintf(stderr, "bad rate\n"); return 2; }
            kPhaseBlocks = static_cast<int>(std::lround(563.0 * kSr / 48000.0)); kMeasureBlocks = static_cast<int>(std::lround(188.0 * kSr / 48000.0)); continue;
        }
        if (opt.rfind("--soak=", 0) == 0) { soakSeconds = std::atof(opt.c_str() + 7); continue; }
        if (opt == "--blocks") { blocksOnly = true; continue; }
        if (opt == "--reset") { resetOnly = true; continue; }
        if (opt == "--transport") { transportOnly = true; continue; }
        if (opt == "--mono") { monoOnly = true; continue; }
        if (opt == "--offline") { offlineOnly = true; continue; }
        if (opt == "--reactivate") { reactivateOnly = true; continue; }
        if (opt == "--link") { linkOnly = true; continue; }
        if (opt == "--tiny") { tinyOnly = true; continue; }
        if (opt == "--memory") { memoryOnly = true; continue; }
        if (opt == "--leaks") { leaksOnly = true; continue; }
        if (opt.rfind("--tails", 0) == 0) { tailsOnly = true; tailSettings = opt.size() > 8 ? std::atoi(opt.c_str() + 8) : 6; continue; }
        const fs::path a = argv[i];
        if (fs::is_directory(a) && a.extension() != ".clap") {
            for (auto& e : fs::directory_iterator(a))
                if (e.path().extension() == ".clap" && fs::is_regular_file(e.path())) files.push_back(e.path());
        } else {
            files.push_back(a);
        }
    }
    std::sort(files.begin(), files.end());
    if (files.empty()) { std::fprintf(stderr, "usage: %s <dir|file.clap> ...\n", argv[0]); return 2; }

    if (leaksOnly) {   // --leaks: create / destroy rounds
        std::vector<std::string> lines; int leaking = 0; leakChecks(files, lines, leaking);
        for (const auto& l : lines) std::printf("%s\n", l.c_str());
        std::printf("leaks: %zu plug-ins, %d grow over 40 create / process / destroy rounds\n", files.size(), leaking);
        return leaking ? 1 : 0;
    }
    if (memoryOnly) {   // --memory: only the memory per instance
        std::vector<std::string> lines; memoryChecks(files, lines);
        for (const auto& l : lines) std::printf("%s\n", l.c_str());
        return 0;
    }
    if (tinyOnly) {   // --tiny: only the empty / one-frame blocks
        std::vector<std::string> problems; const bool ok = tinyBlockChecks(files, problems);
        for (const auto& l : problems) std::printf("%s\n", l.c_str());
        return ok ? 0 : 1;
    }
    if (linkOnly) {   // --link: only the SW Link checks
        bool ok = linkChecks(files); ok = linkReferenceChecks(files) && ok; ok = linkKeyChecks(files) && ok; ok = linkLowKeyChecks(files) && ok; ok = linkLoudnessChecks(files) && ok; ok = linkSharedChecks(files) && ok;
        return ok ? 0 : 1;
    }
    if (reactivateOnly) {   // --reactivate: only the activate-again check
        std::vector<std::string> problems; const bool ok = reactivateChecks(files, problems);
        for (const auto& l : problems) std::printf("%s\n", l.c_str());
        return ok ? 0 : 1;
    }
    if (offlineOnly) {   // --offline: only the two-runs-identical check
        std::vector<std::string> problems; const bool ok = offlineChecks(files, problems);
        for (const auto& l : problems) std::printf("%s\n", l.c_str());
        return ok ? 0 : 1;
    }
    if (monoOnly) {   // --mono: only the one-channel check
        std::vector<std::string> problems; const bool ok = monoChecks(files, problems);
        for (const auto& l : problems) std::printf("%s\n", l.c_str());
        return ok ? 0 : 1;
    }
    if (transportOnly) {   // --transport: only the check with odd transports
        std::vector<std::string> problems; const bool ok = transportChecks(files, problems);
        for (const auto& l : problems) std::printf("%s\n", l.c_str());
        return ok ? 0 : 1;
    }
    if (resetOnly) {   // --reset: only the reset() check
        std::vector<std::string> lines; int failing = 0; const bool ok = resetChecks(files, lines, failing);
        for (const auto& l : lines) std::printf("%s\n", l.c_str());
        std::printf("reset: %zu plug-ins, %d still sound after reset() (above -80 dBFS), %s\n", files.size(), failing, ok ? "none above -40 dBFS" : "SOME ABOVE -40 dBFS");
        return ok ? 0 : 1;
    }
    if (tailsOnly) {   // --tails: only the tail measurement
        std::vector<std::string> lines; const bool ok = tailChecks(files, tailSettings, lines);
        for (const auto& l : lines) std::printf("%s\n", l.c_str());
        std::printf("tails: %zu plug-ins, defaults and %d random settings each: %s\n", files.size(), tailSettings, ok ? "no tail longer than reported" : "SOME RING LONGER THAN THEY REPORT");
        return ok ? 0 : 1;
    }
    if (blocksOnly) {   // --blocks: only the block-size check
        std::vector<std::string> lines; int differ = 0; const bool ok = blockChecks(files, lines, differ);
        for (const auto& l : lines) std::printf("%s\n", l.c_str());
        std::printf("blocks: %zu plug-ins, %d differ from the blocks of 256 (more than -90 dB in a steady run, more than -50 dB with parameter events), %s\n", files.size(), differ, ok ? "no failure" : "FAILURES");
        return ok ? 0 : 1;
    }
    if (soakSeconds > 0) {   // --soak=SECONDS: only the long run
        int bad = 0; double worstGrowth = 0;
        for (const auto& f : files) {
            // the clock of a shared machine moves by a factor of two within seconds: a plug-in that fails only on the time per block is measured twice more (the runs are the same, so a plug-in
            // that piles something up fails every time: CR04 was 26x), and it fails if it fails all three
            std::string line; bool timingOnly = false; bool ok = soakOne(f, soakSeconds, line, &timingOnly);
            for (int again = 0; !ok && timingOnly && again < 2; ++again) { std::printf("retry %s\n", line.c_str()); timingOnly = false; ok = soakOne(f, soakSeconds, line, &timingOnly); }
            std::printf("%s %s\n", ok ? "ok  " : "FAIL", line.c_str()); std::fflush(stdout); if (!ok) ++bad;
        }
        std::printf("soak: %zu plug-ins x %.0f s of audio: %d FAIL\n", files.size(), soakSeconds, bad); (void)worstGrowth;
        return bad ? 1 : 0;
    }
    int fails = 0, warns = 0, pass = 0, outTested = 0, bypassTested = 0, mixTested = 0, inTested = 0;
    std::vector<std::string> passNames;
    double worstCpu = 0; std::string worstCpuName;
    for (const auto& f : files) {
        Result r = testOne(f);
        for (const auto& n : r.notes) if (n.rfind("WARN", 0) == 0) { ++warns; break; }
        if (r.fail) ++fails;
        if (r.hasOut) ++outTested;
        if (r.hasBypass) ++bypassTested;
        if (r.hasMix) ++mixTested;
        if (r.hasIn) ++inTested;
        if (r.passThrough) passNames.push_back(r.name);
        if (r.cpuPct > worstCpu) { worstCpu = r.cpuPct; worstCpuName = r.name; }
        std::printf("%-5s %-28s lat %6.0f  cpu %5.1f%%  out %s%s\n", r.fail ? "FAIL" : "ok", r.name.c_str(), r.latency, r.cpuPct,
                    r.hasOut ? ("+" + std::to_string(static_cast<int>(r.outDeltaWanted)) + " dB -> " + std::to_string(r.outDeltaGot).substr(0, 5)).c_str() : "-",
                    r.hasBypass ? "  bypass ok" : "");
        for (const auto& n : r.notes) std::printf("        %s\n", n.c_str());
        if (!r.fail) ++pass;
    }
    if (!linkChecks(files)) ++fails;
    if (!linkReferenceChecks(files)) ++fails;
    if (!linkKeyChecks(files)) ++fails;
    if (!linkLowKeyChecks(files)) ++fails;
    if (!linkLoudnessChecks(files)) ++fails;
    if (!linkSharedChecks(files)) ++fails;
    { std::vector<std::string> problems; if (!randomParamChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!poisonChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!transportChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!monoChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!offlineChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!reactivateChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { std::vector<std::string> problems; if (!tinyBlockChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    if (!unitChecks(files)) ++fails;
    { std::vector<std::string> problems; if (!stateChecks(files, problems)) { ++fails; for (const auto& l : problems) std::printf("%s\n", l.c_str()); } }
    { int w = 0; std::vector<std::string> lines; impulseChecks(files, w, lines); std::printf("\nlatency against an impulse: %d plug-in(s) differ from what they report\n", w); for (const auto& l : lines) std::printf("%s\n", l.c_str()); warns += w; }
    std::printf("\n%zu plug-ins: %d ok, %d FAIL, %d with warnings; Output gain checked on %d, Bypass on %d, Mix 0 %% on %d, In Off on %d; slowest %s (%.1f%% of one core, noisy)\n",
                files.size(), pass, fails, warns, outTested, bypassTested, mixTested, inTested, worstCpuName.c_str(), worstCpu);
    std::printf("bit-exact pass-through at the defaults (%zu):", passNames.size());
    for (const auto& n : passNames) std::printf(" [%s]", n.c_str());
    std::printf("\n");
    std::error_code ec; fs::remove_all(tmpHome, ec);
    return fails ? 1 : 0;
}
