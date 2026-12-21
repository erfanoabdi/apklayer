// adb's AUTH step: the client signs our 20-byte token with ~/.android/adbkey (RSA, PKCS#1 v1.5, the token taken as a SHA-1 digest); we check it
// against ~/.android/adbkey.pub, the only key accepted (a client with another key is refused, nothing asks the user). 2048-bit modular arithmetic
// by hand (no crypto library in this tool): the public exponent is 65537, 17 modular multiplications.
#include "adb.h"
#include "util.h"
#include <cstdint>
#include <cstring>

namespace apklayer {

namespace {
constexpr int kLimbs = 64;  // 2048 bits
using Big = std::vector<uint32_t>;  // little-endian limbs

int b64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

std::string decode64(const std::string& text) {
    std::string out;
    uint32_t acc = 0;
    int bits = 0;
    for (char c : text) {
        if (c == ' ') break;  // the key's comment (user@host) follows
        int v = b64(c);
        if (v < 0) continue;
        acc = acc << 6 | v;
        if ((bits += 6) >= 8) { bits -= 8; out += char(acc >> bits & 0xff); }
    }
    return out;
}

bool geq(const Big& a, const Big& n) {
    for (int i = kLimbs - 1; i >= 0; i--) if (a[i] != n[i]) return a[i] > n[i];
    return true;
}

void subtract(Big& a, const Big& n) {
    int64_t borrow = 0;
    for (int i = 0; i < kLimbs; i++) { int64_t v = int64_t(a[i]) - n[i] - borrow; borrow = v < 0; a[i] = uint32_t(v); }
}

// r = (r + a) mod n, both below n
void addMod(Big& r, const Big& a, const Big& n) {
    uint64_t carry = 0;
    for (int i = 0; i < kLimbs; i++) { uint64_t v = uint64_t(r[i]) + a[i] + carry; r[i] = uint32_t(v); carry = v >> 32; }
    if (carry || geq(r, n)) subtract(r, n);
}

Big mulMod(const Big& a, const Big& b, const Big& n) {
    Big r(kLimbs, 0);
    for (int bit = kLimbs * 32 - 1; bit >= 0; bit--) {
        Big twice = r;
        addMod(r, twice, n);
        if (b[bit / 32] >> (bit % 32) & 1) addMod(r, a, n);
    }
    return r;
}
}  // namespace

bool adbAuthorized(const std::string& token, const std::string& signature) {
    std::string key = decode64(readFile(join(homeDir(), ".android/adbkey.pub")).value_or(""));
    if (key.size() < 8 + 8 * kLimbs + 4 || signature.size() != 4 * kLimbs || token.size() != 20) return false;
    uint32_t words, exponent;
    memcpy(&words, key.data(), 4);
    memcpy(&exponent, key.data() + 8 + 8 * kLimbs, 4);
    if (words != kLimbs || exponent != 65537) return false;
    Big n(kLimbs), s(kLimbs);
    memcpy(n.data(), key.data() + 8, 4 * kLimbs);
    for (int i = 0; i < kLimbs; i++)  // the signature is big-endian
        s[kLimbs - 1 - i] = uint32_t(uint8_t(signature[4 * i])) << 24 | uint32_t(uint8_t(signature[4 * i + 1])) << 16 | uint32_t(uint8_t(signature[4 * i + 2])) << 8 | uint8_t(signature[4 * i + 3]);
    if (geq(s, n)) return false;
    Big x = s;
    for (int i = 0; i < 16; i++) x = mulMod(x, x, n);
    x = mulMod(x, s, n);  // s^65537
    std::string block(4 * kLimbs, '\0');
    for (int i = 0; i < kLimbs; i++) for (int j = 0; j < 4; j++) block[4 * (kLimbs - 1 - i) + j] = char(x[i] >> (24 - 8 * j));
    static const unsigned char sha1Info[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2b, 0x0e, 0x03, 0x02, 0x1a, 0x05, 0x00, 0x04, 0x14};
    std::string expect = std::string("\x00\x01", 2) + std::string(block.size() - 2 - 1 - sizeof sha1Info - 20, '\xff') + '\0' + std::string((const char*)sha1Info, sizeof sha1Info) + token;
    return expect == block;
}

}  // namespace apklayer
