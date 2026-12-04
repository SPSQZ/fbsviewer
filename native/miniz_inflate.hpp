#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace fbxv {

namespace detail {

struct BitReader {
    const uint8_t* data = nullptr;
    size_t size = 0;
    size_t byte_pos = 0;
    uint32_t bit_buf = 0;
    int bit_cnt = 0;

    bool ensure(int n) {
        while (bit_cnt < n) {
            if (byte_pos >= size) return false;
            bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8;
        }
        return true;
    }

    bool read_bits(int n, uint32_t& out) {
        if (!ensure(n)) return false;
        out = bit_buf & ((1u << n) - 1u);
        bit_buf >>= n;
        bit_cnt -= n;
        return true;
    }

    void align_byte() {
        int drop = bit_cnt & 7;
        bit_buf >>= drop;
        bit_cnt -= drop;
    }

    bool read_bytes(uint8_t* dst, size_t n) {
        align_byte();
        while (bit_cnt >= 8 && n > 0) {
            *dst++ = static_cast<uint8_t>(bit_buf & 0xFF);
            bit_buf >>= 8;
            bit_cnt -= 8;
            --n;
        }
        if (byte_pos + n > size) return false;
        if (n > 0) {
            std::memcpy(dst, data + byte_pos, n);
            byte_pos += n;
        }
        return true;
    }
};

struct HuffTable {
    static constexpr int MAX_BITS = 15;
    int count[MAX_BITS + 1]{};
    int offset[MAX_BITS + 1]{};
    std::vector<uint16_t> symbols;

    bool build(const int* lengths, int num_syms) {
        std::memset(count, 0, sizeof(count));
        for (int i = 0; i < num_syms; ++i) {
            if (lengths[i] < 0 || lengths[i] > MAX_BITS) return false;
            if (lengths[i] > 0) count[lengths[i]]++;
        }
        int total = 0;
        for (int b = 1; b <= MAX_BITS; ++b) {
            offset[b] = total;
            total += count[b];
        }
        symbols.assign(total, 0);
        int cur_off[MAX_BITS + 1];
        std::memcpy(cur_off, offset, sizeof(cur_off));
        for (int i = 0; i < num_syms; ++i) {
            int len = lengths[i];
            if (len > 0) {
                symbols[cur_off[len]++] = static_cast<uint16_t>(i);
            }
        }
        return true;
    }

    bool decode(BitReader& br, int& out_sym) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (int len = 1; len <= MAX_BITS; ++len) {
            uint32_t bit = 0;
            if (!br.read_bits(1, bit)) return false;
            code |= static_cast<int>(bit);
            int c = count[len];
            if (code - c < first) {
                out_sym = symbols[index + (code - first)];
                return true;
            }
            index += c;
            first += c;
            first <<= 1;
            code <<= 1;
        }
        return false;
    }
};

inline bool inflate_deflate(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, size_t expected_len) {
    BitReader br{src, src_len, 0, 0, 0};
    out.clear();
    if (expected_len > 0) out.reserve(expected_len);

    static const int len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const int len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const int dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const int dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    static const int cl_order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (!br.read_bits(1, bfinal)) return false;
        if (!br.read_bits(2, btype)) return false;

        if (btype == 0) {
            uint8_t hdr[4];
            if (!br.read_bytes(hdr, 4)) return false;
            uint16_t len = static_cast<uint16_t>(hdr[0]) | (static_cast<uint16_t>(hdr[1]) << 8);
            uint16_t nlen = static_cast<uint16_t>(hdr[2]) | (static_cast<uint16_t>(hdr[3]) << 8);
            if ((len ^ 0xFFFFu) != nlen) return false;
            size_t old_sz = out.size();
            out.resize(old_sz + len);
            if (len > 0 && !br.read_bytes(out.data() + old_sz, len)) return false;
        } else if (btype == 1 || btype == 2) {
            HuffTable lit_tab, dist_tab;
            if (btype == 1) {
                int lit_lens[288];
                int dist_lens[32];
                for (int i = 0; i <= 143; ++i) lit_lens[i] = 8;
                for (int i = 144; i <= 255; ++i) lit_lens[i] = 9;
                for (int i = 256; i <= 279; ++i) lit_lens[i] = 7;
                for (int i = 280; i <= 287; ++i) lit_lens[i] = 8;
                for (int i = 0; i < 32; ++i) dist_lens[i] = 5;
                if (!lit_tab.build(lit_lens, 288) || !dist_tab.build(dist_lens, 32)) return false;
            } else {
                uint32_t hlit = 0, hdist = 0, hclen = 0;
                if (!br.read_bits(5, hlit) || !br.read_bits(5, hdist) || !br.read_bits(4, hclen)) return false;
                int num_lit = static_cast<int>(hlit) + 257;
                int num_dist = static_cast<int>(hdist) + 1;
                int num_cl = static_cast<int>(hclen) + 4;
                if (num_lit > 286 || num_dist > 30) return false;

                int cl_lens[19]{};
                for (int i = 0; i < num_cl; ++i) {
                    uint32_t v = 0;
                    if (!br.read_bits(3, v)) return false;
                    cl_lens[cl_order[i]] = static_cast<int>(v);
                }
                HuffTable cl_tab;
                if (!cl_tab.build(cl_lens, 19)) return false;

                std::vector<int> all_lens(num_lit + num_dist, 0);
                int idx = 0;
                while (idx < num_lit + num_dist) {
                    int sym = 0;
                    if (!cl_tab.decode(br, sym)) return false;
                    if (sym < 16) {
                        all_lens[idx++] = sym;
                    } else {
                        int rep = 0;
                        int val = 0;
                        uint32_t extra = 0;
                        if (sym == 16) {
                            if (idx == 0 || !br.read_bits(2, extra)) return false;
                            val = all_lens[idx - 1];
                            rep = 3 + static_cast<int>(extra);
                        } else if (sym == 17) {
                            if (!br.read_bits(3, extra)) return false;
                            rep = 3 + static_cast<int>(extra);
                        } else if (sym == 18) {
                            if (!br.read_bits(7, extra)) return false;
                            rep = 11 + static_cast<int>(extra);
                        } else {
                            return false;
                        }
                        if (idx + rep > num_lit + num_dist) return false;
                        for (int r = 0; r < rep; ++r) all_lens[idx++] = val;
                    }
                }
                if (!lit_tab.build(all_lens.data(), num_lit)) return false;
                if (!dist_tab.build(all_lens.data() + num_lit, num_dist)) return false;
            }

            while (true) {
                int sym = 0;
                if (!lit_tab.decode(br, sym)) return false;
                if (sym < 256) {
                    out.push_back(static_cast<uint8_t>(sym));
                } else if (sym == 256) {
                    break;
                } else {
                    int li = sym - 257;
                    if (li < 0 || li >= 29) return false;
                    uint32_t extra = 0;
                    if (len_extra[li] > 0 && !br.read_bits(len_extra[li], extra)) return false;
                    int match_len = len_base[li] + static_cast<int>(extra);

                    int dsym = 0;
                    if (!dist_tab.decode(br, dsym) || dsym < 0 || dsym >= 30) return false;
                    uint32_t dextra = 0;
                    if (dist_extra[dsym] > 0 && !br.read_bits(dist_extra[dsym], dextra)) return false;
                    size_t dist = static_cast<size_t>(dist_base[dsym] + static_cast<int>(dextra));
                    if (dist == 0 || dist > out.size()) return false;

                    for (int k = 0; k < match_len; ++k) {
                        uint8_t b = out[out.size() - dist];
                        out.push_back(b);
                    }
                }
            }
        } else {
            return false;
        }
    } while (!bfinal);

    return true;
}

} // namespace detail

inline bool inflate_zlib(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, size_t expected_len = 0) {
    if (!src || src_len < 6) return false;
    uint8_t cmf = src[0];
    uint8_t flg = src[1];
    if ((cmf & 0x0F) != 8) return false;
    if ((((static_cast<uint16_t>(cmf) << 8) | flg) % 31) != 0) return false;
    size_t offset = 2;
    if (flg & 0x20) {
        if (src_len < 10) return false;
        offset += 4;
    }
    return detail::inflate_deflate(src + offset, src_len - offset, out, expected_len);
}

} // namespace fbxv
