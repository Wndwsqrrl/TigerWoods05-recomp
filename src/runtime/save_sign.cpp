// Save signature re-signing (RECOMP_BYPASS_HMAC, on by default).
//
// The title signs each save file with XAPI's XCalculateSignature (roamable):
// the last 20 bytes of the file are HMAC-SHA1 over everything before them,
// keyed with the kernel's XboxSignatureKey. A retail kernel derives that key
// per title from a console-wide secret; this runtime's kernel exports 16 zero
// bytes (xboxrecomp kernel_bridge.c), so a save made on a real console fails
// the title's check and shows as damaged.
//
// Before the signature the title keeps its own CRC of the body (title_crc);
// a save edited by hand fails that check even when signed.
//
// At boot every save file under <saves>/UDATA/<title>/<save>/ whose
// checksum or signature does not verify is fixed and re-signed in place.
// The file as found is first copied to <saves>/resign_backup/<title>/<save>/
// (once; an existing backup is kept). Metadata (*.xbx) is not signed and is
// left alone. RECOMP_BYPASS_HMAC=0 turns this off.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

// --- SHA-1 / HMAC-SHA1 (FIPS 180-1, RFC 2104) --------------------------------

struct Sha1 {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint8_t buf[64];
    uint64_t len = 0;

    static uint32_t rol(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

    void block(const uint8_t *p) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 80; ++i) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            const uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    void update(const uint8_t *p, size_t n) {
        size_t fill = len % 64;
        len += n;
        if (fill) {
            const size_t take = std::min(n, 64 - fill);
            std::memcpy(buf + fill, p, take);
            p += take; n -= take; fill += take;
            if (fill < 64) return;
            block(buf);
        }
        for (; n >= 64; p += 64, n -= 64) block(p);
        std::memcpy(buf, p, n);
    }

    std::array<uint8_t, 20> final() {
        const uint64_t bits = len * 8;
        const uint8_t pad = 0x80, zero = 0;
        update(&pad, 1);
        while (len % 64 != 56) update(&zero, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; ++i) l[i] = uint8_t(bits >> (56 - 8 * i));
        update(l, 8);
        std::array<uint8_t, 20> out;
        for (int i = 0; i < 20; ++i) out[i] = uint8_t(h[i / 4] >> (24 - 8 * (i % 4)));
        return out;
    }
};

std::array<uint8_t, 20> hmac_sha1(const uint8_t *key, size_t key_len, const uint8_t *data, size_t n) {
    uint8_t k[64] = {};
    std::memcpy(k, key, std::min<size_t>(key_len, 64));
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5C; }
    Sha1 in;
    in.update(ipad, 64);
    in.update(data, n);
    const auto inner = in.final();
    Sha1 out;
    out.update(opad, 64);
    out.update(inner.data(), inner.size());
    return out.final();
}

// The runtime kernel's XboxSignatureKey (ordinal 325).
constexpr uint8_t kSignatureKey[16] = {};

// The title's own checksum (sub_0009B860, table built by sub_0009B8B0): a
// reflected CRC-32 with polynomial 0x09823B6E, init and final xor ~0, over
// the save body; stored little-endian in the 4 bytes before the signature.
uint32_t title_crc(const uint8_t *p, size_t n) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t a = i;
            for (int k = 0; k < 8; ++k) a = (a & 1 ? a ^ 0x09823B6Eu : a) >> 1;
            t[i] = a;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; ++i) c = (c >> 8) ^ table[(p[i] ^ c) & 0xFF];
    return ~c;
}

constexpr const char *kTitleId = "45410054";

bool env_off(const char *name) {
    const char *v = std::getenv(name);
    return v && v[0] == '0';
}

bool read_file(const fs::path &p, std::vector<uint8_t> &out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

}  // namespace

// Returns the number of files re-signed.
extern "C" int tw_saves_resign(const char *save_root) {
    if (env_off("RECOMP_BYPASS_HMAC")) return 0;
    std::error_code ec;
    const fs::path root(save_root);
    const fs::path udata = root / "UDATA";
    if (!fs::is_directory(udata, ec)) return 0;
    int fixed = 0, checked = 0;
    for (fs::recursive_directory_iterator it(udata, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        if (it.depth() != 2 || !it->is_regular_file(ec)) continue;   // UDATA/<title>/<save>/<file>
        std::string ext = it->path().extension().string();
        for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (ext == ".xbx") continue;
        std::vector<uint8_t> d;
        if (!read_file(it->path(), d) || d.size() <= 20) continue;
        ++checked;
        const fs::path rel = it->path().lexically_relative(udata);
        const size_t body = d.size() - 20;
        // An edited save (a save editor, the PS2 importer) also needs the
        // title's checksum redone, or the title drops it as corrupt.
        bool crc_fixed = false;
        if (d.size() > 24 && rel.begin()->string() == kTitleId) {
            const uint32_t c = title_crc(d.data(), body - 4);
            uint32_t have;
            std::memcpy(&have, d.data() + body - 4, 4);
            if (have != c) {
                for (int i = 0; i < 4; ++i) d[body - 4 + i] = uint8_t(c >> (8 * i));
                crc_fixed = true;
            }
        }
        const auto sig = hmac_sha1(kSignatureKey, sizeof kSignatureKey, d.data(), body);
        if (!crc_fixed && std::memcmp(sig.data(), d.data() + body, 20) == 0) continue;
        const fs::path backup = root / "resign_backup" / rel;
        fs::create_directories(backup.parent_path(), ec);
        if (!fs::exists(backup, ec)) fs::copy_file(it->path(), backup, ec);
        std::memcpy(d.data() + body, sig.data(), 20);
        std::ofstream f(it->path(), std::ios::binary | std::ios::trunc);
        if (!f.write(reinterpret_cast<const char *>(d.data()), static_cast<std::streamsize>(d.size()))) {
            std::fprintf(stderr, "[SAVE] could not re-sign %s\n", rel.generic_string().c_str());
            continue;
        }
        ++fixed;
        std::printf("[SAVE] re-signed UDATA/%s (%s; original in resign_backup/)\n", rel.generic_string().c_str(),
                    crc_fixed ? "edited: checksum redone" : "signed elsewhere");
    }
    if (checked) std::printf("[SAVE] %d of %d save file(s) re-signed for this runtime\n", fixed, checked);
    return fixed;
}
