// The native side of the licence and update screen (ui/licence.js; the design: docs/design/license_update_central.md). The page talks to the server; everything that decides something is here: a licence
// file and the update information count only with a good signature. Messages of the page and what they do:
//   licinfo                      the state (every window asks once when it opens)
//   licinstall <%-encoded text>  a licence file (from the server, or one the person chose): checked, then kept in the licence folder
//   licopen manage | download    opens that page of the server in the browser (no other address can be asked for)
//   updset 0 | 1                 look for new versions, off (the default) or on
//   updtext <%-encoded text>     what the server said about the newest version
//   updskip                      do not mention this version again
// The answer is always SWHOST.licence({...}): see reply(). The choice about updates is shared by every product: <Documents>/SW AUDIO/update.txt.
#pragma once
#include "gui_bridge.hpp"
#include "sw/license_state.hpp"
#include "sw/preset_file.hpp"
#include "sw/update_info.hpp"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace sw::gui {

constexpr const char* kLicenceServer = "https://sw-audio.seventh-well.com";
constexpr int64_t kUpdateEverySeconds = 24 * 60 * 60;

struct UpdateChoice {
    bool on = false; int64_t last = 0; std::string skip, text;   // text: the last answer of the server, still signed (it is checked again every time it is read)
    static std::string file(const std::string& documents) { return (std::filesystem::u8path(documents) / "SW AUDIO" / "update.txt").u8string(); }
    static UpdateChoice load(const std::string& documents) {
        UpdateChoice u; std::string s, err; if (documents.empty() || !presetfile::readFile(file(documents), s, err, 4096)) return u;
        size_t at = 0;
        while (at < s.size()) {
            size_t e = s.find('\n', at); if (e == std::string::npos) e = s.size();
            const std::string line = s.substr(at, e - at); at = e + 1;
            if (line == "---") { u.text = at < s.size() ? s.substr(at) : ""; break; }
            if (line == "on=1") u.on = true;
            else if (line.rfind("last=", 0) == 0) { double v = 0; if (parseNum(line.c_str() + 5, v) && v > 0 && v < 1e12) u.last = static_cast<int64_t>(v); }
            else if (line.rfind("skip=", 0) == 0) { std::array<int, 3> v{}; if (update::parseVersion(line.substr(5), v)) u.skip = line.substr(5); }
        }
        return u;
    }
    bool save(const std::string& documents) const {
        if (documents.empty()) return false;
        std::error_code ec; std::filesystem::create_directories(std::filesystem::u8path(file(documents)).parent_path(), ec); std::string err;
        return presetfile::writeFileAtomic(file(documents), std::string(on ? "on=1" : "on=0") + "\nlast=" + std::to_string(last) + "\nskip=" + skip + "\n---\n" + text, true, err);
    }
};

struct LicenceDesk {
    std::string version, documents, machine;   // this plug-in's version ("0.16.0"), the Documents folder, this computer's code
    bool forcedDemo = false;
    const license::PublicKey* keys = nullptr; size_t numKeys = 0;
    std::function<license::Verdict()> state;
    std::function<license::Status(std::string_view, license::License&, std::string&)> install;
    std::function<int64_t()> now;                        // seconds since 1970
    std::function<bool(const std::string&)> open;

    static bool handles(const std::string& n) { return n == "licinfo" || n == "licinstall" || n == "licopen" || n == "updset" || n == "updtext" || n == "updskip"; }

    // licensed: set to true when a valid licence was found (the demo silence can stop at once); left alone otherwise
    std::string call(const std::string& name, const std::string& args, bool& licensed) const {
        UpdateChoice u = UpdateChoice::load(documents); std::string result; bool check = false;
        if (name == "licinstall") {
            license::License l; std::string err;
            const std::string text = args.size() > 3 * license::kMaxBytes ? "" : presets::percentDecode(args);
            const license::Status s = install(text, l, err);
            result = s == license::Status::Valid ? "ok" : s == license::Status::NotALicense && !l.id.empty() ? "save" : why(s);   // (a good file that could not be written: "save")
        } else if (name == "licopen") {
            if (args != "manage" && args != "download") return "";
            if (open(std::string(kLicenceServer) + "/" + args)) return "";
            result = "browser";
        } else if (name == "updset") { u.on = args == "1"; u.last = 0; if (!u.save(documents)) result = "save"; }
        else if (name == "updtext") {
            update::Info i; const std::string text = args.size() > 3 * update::kMaxBytes ? "" : presets::percentDecode(args);
            if (u.on && update::check(text, keys, numKeys, i) == update::Status::Valid) { u.text = text; u.save(documents); }
        } else if (name == "updskip") { update::Info i; if (update::check(u.text, keys, numKeys, i) == update::Status::Valid) { u.skip = i.version; u.save(documents); } }
        if (name == "licinfo" || (name == "updset" && u.on)) {   // at most once a day, counted from the attempt (a clock that was set back does not stop it for longer than a day)
            const int64_t t = now();
            if (u.on && (t - u.last >= kUpdateEverySeconds || t < u.last)) { u.last = t; check = u.save(documents); }
        }
        return reply(u, result, check, licensed);
    }

private:
    static const char* why(license::Status s) {
        switch (s) {
            case license::Status::WrongProduct: return "product";
            case license::Status::NewerMajor: return "major";
            case license::Status::WrongMachine: return "machine";
            case license::Status::UnknownKey: return "unknown";
            default: return "bad";
        }
    }
    // state: "off" (this build does not check licences: nothing is shown), "demo", "ok"; why: what is wrong with the file that is there ("" = none); result: how the call went ("" = nothing to say);
    // check: ask the server now; newer: the version to mention ("" = none)
    std::string reply(const UpdateChoice& u, const std::string& result, bool check, bool& licensed) const {
        const license::Verdict v = state(); const bool demo = forcedDemo || !v.licensed;
        if (!demo) licensed = true;
        std::string products; for (size_t i = 0; i < v.license.products.size(); ++i) products += (i ? "," : "") + jsonString(v.license.products[i]);
        update::Info i; std::string newer;
        if (u.on && update::check(u.text, keys, numKeys, i) == update::Status::Valid && update::isNewer(i.version, version) && i.version != u.skip) newer = i.version;
        const bool refused = demo && v.enforced && !v.license.id.empty();
        return std::string("SWHOST.licence({state:\"") + (demo ? "demo" : v.enforced ? "ok" : "off") + "\",why:" + jsonString(refused ? why(v.status) : "") + ",products:[" + products + "],major:" + std::to_string(v.license.major)
             + ",machine:" + jsonString(machine) + ",server:" + jsonString(kLicenceServer) + ",version:" + jsonString(version) + ",result:" + jsonString(result)
             + ",updates:" + (u.on ? "true" : "false") + ",check:" + (check ? "true" : "false") + ",newer:" + jsonString(newer) + "});";
    }
};

}  // namespace sw::gui
