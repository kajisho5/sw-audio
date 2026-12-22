// The native side of the licence and update screen (plugin/clap/gui_license.hpp): only signed texts change anything, the page can open two fixed addresses, the server is asked at most once a day.
#include "doctest.h"
#include "gui_license.hpp"
#include "../core/third_party/monocypher/monocypher-ed25519.h"
#include <filesystem>
#include <fstream>
#include <random>
#include <vector>
namespace fs = std::filesystem;
namespace lic = sw::license;
using sw::gui::LicenceDesk;
using sw::gui::UpdateChoice;
namespace {
struct Rig {
    fs::path dir = fs::temp_directory_path() / ("sw-licdesk-" + std::to_string(std::random_device{}()));
    uint8_t secret[64]; lic::PublicKey pub; int64_t t = 1'790'000'000; std::vector<std::string> opened; bool browser = true; const std::string pc = std::string(64, 'a'); bool licensed = false; LicenceDesk d;
    Rig() {
        uint8_t seed[32]; for (int i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(i + 7);
        lic::keyPairFromSeed(seed, secret, pub.key); pub.id = 1;
        d.version = "1.1.0"; d.documents = (dir / "docs").u8string(); d.machine = pc; d.keys = &pub; d.numKeys = 1;
        d.state = [this] { return lic::evaluate(folder(), &pub, 1, lic::acceptedProducts("EQ01"), 1, pc); };
        d.install = [this](std::string_view s, lic::License& l, std::string& e) { return lic::install(folder(), s, &pub, 1, lic::acceptedProducts("EQ01"), 1, pc, l, e); };
        d.now = [this] { return t; }; d.open = [this](const std::string& u) { opened.push_back(u); return browser; };
    }
    ~Rig() { std::error_code ec; fs::remove_all(dir, ec); }
    std::string folder() const { return (dir / "lic").u8string(); }
    std::string licence(std::vector<std::string> products, int major = 1, std::string machine = std::string(64, 'a')) const { lic::License l; l.keyId = 1; l.products = std::move(products); l.id = "L-1"; l.issued = "2026-12-22"; l.major = major; l.machine = std::move(machine); return lic::sign(l, secret); }
    std::string news(const std::string& v) const {   // what the server says
        const std::string m = "SW-UPDATE 1\nkey=1\nversion=" + v + "\ndate=2026-12-22\n"; uint8_t sig[64];
        crypto_ed25519_sign(sig, secret, reinterpret_cast<const uint8_t*>(m.data()), m.size());
        return m + "sig=" + lic::encodeBase64(std::vector<uint8_t>(sig, sig + 64)) + "\n";
    }
    std::string call(const std::string& n, const std::string& a = "") { licensed = false; return d.call(n, a, licensed); }
};
std::string enc(const std::string& s) { std::string o; char b[4]; for (unsigned char c : s) { std::snprintf(b, sizeof b, "%%%02X", c); o += b; } return o; }
bool has(const std::string& s, const char* x) { return s.find(x) != std::string::npos; }
}
TEST_CASE("Licence screen: demo until a licence for this product and computer is put in; then the silence may stop") {
    Rig r; std::string s = r.call("licinfo"); CHECK(has(s, "state:\"demo\"")); CHECK(has(s, "why:\"\"")); CHECK(has(s, r.pc.c_str())); CHECK_FALSE(r.licensed);
    for (const auto& [text, why] : std::vector<std::pair<std::string, const char*>>{{"garbage", "bad"}, {"", "bad"}, {r.licence({"live"}), "product"}, {r.licence({"studio"}, 0), "major"}, {r.licence({"studio"}, 1, std::string(64, 'b')), "machine"}}) {
        s = r.call("licinstall", enc(text)); CHECK_MESSAGE(has(s, (std::string("result:\"") + why + "\"").c_str()), s); CHECK(has(s, "state:\"demo\"")); CHECK_FALSE(r.licensed);
    }
    std::string forged = r.licence({"live"}); forged.replace(forged.find("live"), 4, "studio"); s = r.call("licinstall", enc(forged)); CHECK(has(s, "result:\"bad\"")); CHECK_FALSE(fs::exists(fs::u8path(r.folder())));
    s = r.call("licinstall", std::string(100000, 'a')); CHECK(has(s, "result:\"bad\""));
    s = r.call("licinstall", enc(r.licence({"studio"}))); CHECK(has(s, "result:\"ok\"")); CHECK(has(s, "state:\"ok\"")); CHECK(has(s, "products:[\"studio\"],major:1")); CHECK(r.licensed);
    s = r.call("licinfo"); CHECK(has(s, "state:\"ok\"")); CHECK(r.licensed);
    r.d.forcedDemo = true; s = r.call("licinfo"); CHECK(has(s, "state:\"demo\"")); CHECK_FALSE(r.licensed);
}
TEST_CASE("Licence screen: a file for another computer is explained; a folder that cannot be written is said; a build without licences shows nothing") {
    Rig r; fs::create_directories(fs::u8path(r.folder())); { std::ofstream f(fs::u8path(r.folder()) / "x.swlicense", std::ios::binary); f << r.licence({"studio"}, 1, std::string(64, 'b')); }
    CHECK(has(r.call("licinfo"), "why:\"machine\""));
    Rig q; fs::create_directories(q.dir); { std::ofstream f(q.dir / "lic"); f << "a file where the folder should be"; }
    std::string s = q.call("licinstall", enc(q.licence({"studio"}))); CHECK_MESSAGE(has(s, "result:\"save\""), s); CHECK_FALSE(q.licensed);
    q.d.state = [] { return lic::Verdict{}; }; CHECK(has(q.call("licinfo"), "state:\"off\""));
}
TEST_CASE("Licence screen: only the two pages of the server can be opened") {
    Rig r; CHECK(r.call("licopen", "manage").empty()); CHECK(r.call("licopen", "download").empty());
    for (const char* bad : {"", "x", "http://example.com", "../x", "manage?x", "manage x"}) CHECK(r.call("licopen", bad).empty());
    CHECK(r.opened == std::vector<std::string>{std::string(sw::gui::kLicenceServer) + "/manage", std::string(sw::gui::kLicenceServer) + "/download"});
    r.browser = false; CHECK(has(r.call("licopen", "manage"), "result:\"browser\""));
}
TEST_CASE("Updates: off until asked for; at most one question a day; only a signed newer version is mentioned") {
    Rig r; std::string s = r.call("licinfo"); CHECK(has(s, "updates:false,check:false")); s = r.call("updtext", enc(r.news("1.2.0"))); CHECK(has(s, "newer:\"\""));   // not asked for: not kept
    s = r.call("updset", "1"); CHECK(has(s, "updates:true,check:true")); CHECK(has(r.call("licinfo"), "check:false"));
    r.t += 86399; CHECK(has(r.call("licinfo"), "check:false")); r.t += 1; CHECK(has(r.call("licinfo"), "check:true")); CHECK(has(r.call("licinfo"), "check:false"));
    r.t -= 999999; CHECK(has(r.call("licinfo"), "check:true"));   // the clock was set back
    std::string bad = r.news("1.2.0"); bad.replace(bad.find("1.2.0"), 5, "9.9.9");
    for (const std::string& t : {std::string("x"), bad, r.licence({"studio"}), r.news("1.1.0"), r.news("1.0.9")}) CHECK(has(r.call("updtext", enc(t)), "newer:\"\""));
    CHECK(has(r.call("updtext", enc(r.news("1.2.0"))), "newer:\"1.2.0\"")); CHECK(has(r.call("licinfo"), "newer:\"1.2.0\""));   // kept for the next window
    CHECK(has(r.call("updskip"), "newer:\"\"")); CHECK(has(r.call("licinfo"), "newer:\"\"")); CHECK(has(r.call("updtext", enc(r.news("1.3.0"))), "newer:\"1.3.0\""));
    { UpdateChoice u = UpdateChoice::load(r.d.documents); const size_t at = u.text.find("1.3.0"); REQUIRE(at != std::string::npos); u.text.replace(at, 5, "7.0.0"); u.save(r.d.documents); } CHECK(has(r.call("licinfo"), "newer:\"\""));   // the file was edited
    CHECK(has(r.call("updset", "0"), "updates:false,check:false")); r.t += 999999; CHECK(has(r.call("licinfo"), "check:false"));
    { std::ofstream f(fs::u8path(UpdateChoice::file(r.d.documents)), std::ios::binary); f << "on=1\nlast=nan\nskip=<script>\n---"; } s = r.call("licinfo"); CHECK(has(s, "check:true")); CHECK_FALSE(has(s, "script"));
}
