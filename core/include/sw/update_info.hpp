// SW AUDIO core — update information: a small text the server signs with the licence key's Ed25519 key (docs/security.md 4: the plug-in shows
// "a newer version exists" only after checking the signature, and never downloads or installs anything by itself). No network here:
// this only reads the text. The first line differs from a licence file's, so neither can be passed off as the other.
//
//   SW-UPDATE 1
//   key=1                 which public key
//   version=1.2.0         the newest version (all products share one version)
//   date=2026-12-22
//   sig=<base64, 64 bytes>    Ed25519 over every byte before this line
//
// Read as untrusted input: at most kMaxBytes, strict fields; out is only filled once the signature checks out.
#pragma once
#include "sw/license.hpp"
#include <array>
#include <string>
#include <string_view>

namespace sw::update {

constexpr size_t kMaxBytes = 2048;
struct Info { int keyId = 0; std::string version, date; };
enum class Status { Valid, NotUpdateInfo, UnknownKey, BadSignature };

Status check(std::string_view text, const license::PublicKey* keys, size_t numKeys, Info& out);
// "1.2.3" (three numbers 0..99999, nothing else); false otherwise
bool parseVersion(std::string_view s, std::array<int, 3>& v);
// candidate is a later version than current; false when either is not a version
bool isNewer(std::string_view candidate, std::string_view current);

}  // namespace sw::update
