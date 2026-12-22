// SW AUDIO core — signed update information (see sw/update_info.hpp).
#include "sw/update_info.hpp"

namespace sw::update {

namespace {
bool digits(std::string_view s, size_t maxLen, int& v) {
    if (s.empty() || s.size() > maxLen) return false;
    v = 0;
    for (char c : s) { if (c < '0' || c > '9') return false; v = v * 10 + (c - '0'); }
    return true;
}
bool isDate(std::string_view s) {   // YYYY-MM-DD
    int y = 0, m = 0, d = 0;
    return s.size() == 10 && s[4] == '-' && s[7] == '-' && digits(s.substr(0, 4), 4, y) && digits(s.substr(5, 2), 2, m) && digits(s.substr(8, 2), 2, d) &&
           m >= 1 && m <= 12 && d >= 1 && d <= 31;
}
bool parseFields(std::string_view msg, Info& i) {
    std::array<int, 3> v{};
    bool haveKey = false, haveVersion = false, haveDate = false;
    int line = 0;
    for (size_t pos = 0; pos < msg.size();) {
        const size_t nl = msg.find('\n', pos);
        if (nl == std::string_view::npos) return false;
        const std::string_view s = msg.substr(pos, nl - pos);
        pos = nl + 1;
        if (line++ == 0) { if (s != "SW-UPDATE 1") return false; continue; }
        const size_t eq = s.find('=');
        if (eq == std::string_view::npos) return false;
        const std::string_view k = s.substr(0, eq), val = s.substr(eq + 1);
        if (k == "key") { if (!digits(val, 4, i.keyId)) return false; haveKey = true; }
        else if (k == "version") { if (!parseVersion(val, v)) return false; i.version = std::string(val); haveVersion = true; }
        else if (k == "date") { if (!isDate(val)) return false; i.date = std::string(val); haveDate = true; }
        // other fields (a newer server's): signed, ignored
    }
    return haveKey && haveVersion && haveDate;
}
}  // namespace

bool parseVersion(std::string_view s, std::array<int, 3>& v) {
    for (int i = 0; i < 3; ++i) {
        const size_t dot = i < 2 ? s.find('.') : s.size();
        if (dot == std::string_view::npos || !digits(s.substr(0, dot), 5, v[static_cast<size_t>(i)])) return false;
        s.remove_prefix(i < 2 ? dot + 1 : dot);
    }
    return true;
}

bool isNewer(std::string_view candidate, std::string_view current) {
    std::array<int, 3> a{}, b{};
    return parseVersion(candidate, a) && parseVersion(current, b) && a > b;
}

Status check(std::string_view text, const license::PublicKey* keys, size_t numKeys, Info& out) {
    out = Info{};
    std::string msg, sig;
    Info i;
    if (!license::splitSigned(text, kMaxBytes, msg, sig) || !parseFields(msg, i)) return Status::NotUpdateInfo;
    const license::PublicKey* key = nullptr;
    for (size_t k = 0; k < numKeys; ++k) if (keys[k].id == i.keyId) key = &keys[k];
    if (!key) return Status::UnknownKey;
    if (!license::verifySigned(msg, sig, *key)) return Status::BadSignature;
    out = i;
    return Status::Valid;
}

}  // namespace sw::update
