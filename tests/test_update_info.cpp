// SW AUDIO core: signed update information (core/include/sw/update_info.hpp).
#include "doctest.h"
#include "sw/update_info.hpp"
#include "../core/third_party/monocypher/monocypher-ed25519.h"
#include <random>
#include <string>

namespace lic = sw::license;
namespace upd = sw::update;

namespace {
struct Key { uint8_t secret[64]; lic::PublicKey pub; };
Key key(int id, uint8_t fill) {
    Key k{};
    uint8_t seed[32];
    for (int i = 0; i < 32; ++i) seed[i] = static_cast<uint8_t>(fill + i);
    lic::keyPairFromSeed(seed, k.secret, k.pub.key);
    k.pub.id = id;
    return k;
}
std::string seal(const Key& k, const std::string& m) {
    uint8_t sig[64];
    crypto_ed25519_sign(sig, k.secret, reinterpret_cast<const uint8_t*>(m.data()), m.size());
    return m + "sig=" + lic::encodeBase64(std::vector<uint8_t>(sig, sig + 64)) + "\n";
}
const std::string kMsg = "SW-UPDATE 1\nkey=1\nversion=1.2.0\ndate=2026-12-22\n";
}  // namespace

TEST_CASE("UPDATE INFO: a signed text is read; any other key, changed text or format is refused and gives nothing") {
    const Key k = key(1, 7), other = key(1, 90);
    upd::Info i;
    REQUIRE(upd::check(seal(k, kMsg), &k.pub, 1, i) == upd::Status::Valid);
    CHECK(i.version == "1.2.0"); CHECK(i.date == "2026-12-22"); CHECK(i.keyId == 1);
    CHECK(upd::check(seal(other, kMsg), &k.pub, 1, i) == upd::Status::BadSignature); CHECK(i.version.empty());
    std::string t = seal(k, kMsg); t.replace(t.find("1.2.0"), 5, "9.2.0");
    CHECK(upd::check(t, &k.pub, 1, i) == upd::Status::BadSignature);
    CHECK(upd::check(seal(k, "SW-UPDATE 1\nkey=2\nversion=1.2.0\ndate=2026-12-22\n"), &k.pub, 1, i) == upd::Status::UnknownKey);
    CHECK(upd::check(seal(k, kMsg), nullptr, 0, i) == upd::Status::UnknownKey);
    for (const char* m : {"SW-UPDATE 2\nkey=1\nversion=1.2.0\ndate=2026-12-22\n", "SW-UPDATE 1\nkey=1\nversion=1.2\ndate=2026-12-22\n",
                          "SW-UPDATE 1\nkey=1\nversion=<b>1</b>\ndate=2026-12-22\n", "SW-UPDATE 1\nkey=1\nversion=1.2.0\ndate=22/12/2026\n",
                          "SW-UPDATE 1\nkey=1\ndate=2026-12-22\n", "SW-UPDATE 1\nversion=1.2.0\ndate=2026-12-22\n"})
        CHECK_MESSAGE(upd::check(seal(k, m), &k.pub, 1, i) == upd::Status::NotUpdateInfo, m);
    CHECK(upd::check("", &k.pub, 1, i) == upd::Status::NotUpdateInfo);
    CHECK(upd::check(std::string(upd::kMaxBytes + 1, 'x'), &k.pub, 1, i) == upd::Status::NotUpdateInfo);
}

TEST_CASE("UPDATE INFO: a licence is not update information and update information is not a licence (same key)") {
    const Key k = key(1, 7);
    lic::License l; l.keyId = 1; l.products = {"all"}; l.id = "L-1"; l.issued = "2026-12-22"; l.major = 1;
    upd::Info i; lic::License got;
    CHECK(upd::check(lic::sign(l, k.secret), &k.pub, 1, i) == upd::Status::NotUpdateInfo);
    CHECK(lic::check(seal(k, kMsg), &k.pub, 1, {"all"}, 1, "", got) == lic::Status::NotALicense);
}

TEST_CASE("UPDATE INFO: damaged texts never crash and never pass with another version") {
    const Key k = key(1, 7);
    const std::string good = seal(k, kMsg);
    std::mt19937 rng(3);
    for (int n = 0; n < 3000; ++n) {
        std::string t = good;
        for (int c = 0, e = 1 + static_cast<int>(rng() % 4); c < e && !t.empty(); ++c) {
            const size_t at = rng() % t.size();
            switch (rng() % 3) { case 0: t[at] = static_cast<char>(rng()); break; case 1: t.erase(at, 1 + rng() % 8); break; default: t.insert(at, 1, static_cast<char>(rng())); }
        }
        upd::Info i;
        if (upd::check(t, &k.pub, 1, i) == upd::Status::Valid) CHECK(i.version == "1.2.0");
        else CHECK(i.version.empty());
    }
}

TEST_CASE("UPDATE INFO: versions compare by number, not by text; anything else is never newer") {
    CHECK(upd::isNewer("1.10.0", "1.9.9")); CHECK(upd::isNewer("2.0.0", "1.99.99")); CHECK(upd::isNewer("0.16.1", "0.16.0"));
    CHECK_FALSE(upd::isNewer("1.2.0", "1.2.0")); CHECK_FALSE(upd::isNewer("1.1.9", "1.2.0"));
    for (const char* bad : {"", "1", "1.2", "1.2.3.4", "1.2.x", "-1.2.3", "1..3", "1.2.3 ", "999999.0.0"}) { CHECK_FALSE(upd::isNewer(bad, "0.0.1")); CHECK_FALSE(upd::isNewer("9.9.9", bad)); }
}
