// MS XPRESS Huffman decompressor (same algorithm as Windows Compress API COMPRESS_ALGORITHM_XPRESS).
// Used to read .bscat file catalogs produced by bsafe on Windows.

#include "ms_xpress_huffman.h"

#include <cstring>

namespace bsafe::xpress {
namespace {

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;

static inline u16 read_le16(const u8* p) {
  u16 v;
  std::memcpy(&v, p, 2);
  return v;
}

struct BitStream {
  u32 bitbuf = 0;
  u32 bitsleft = 0;
  const u8* next = nullptr;
  const u8* end = nullptr;
};

static inline void init_bitstream(BitStream* is, const void* buffer, u32 size) {
  is->bitbuf = 0;
  is->bitsleft = 0;
  is->next = static_cast<const u8*>(buffer);
  is->end = is->next + size;
}

static inline void bitstream_ensure_bits(BitStream* is, u32 num_bits) {
  if (is->bitsleft < num_bits) {
    if (static_cast<size_t>(is->end - is->next) >= 2) {
      is->bitbuf |= static_cast<u32>(read_le16(is->next)) << (16u - is->bitsleft);
      is->next += 2;
    }
    is->bitsleft += 16;
  }
}

static inline u32 bitstream_peek_bits(const BitStream* is, u32 num_bits) {
  return (is->bitbuf >> 1u) >> (32u - num_bits - 1u);
}

static inline void bitstream_remove_bits(BitStream* is, u32 num_bits) {
  is->bitbuf <<= num_bits;
  is->bitsleft -= num_bits;
}

static inline u32 bitstream_pop_bits(BitStream* is, u32 num_bits) {
  u32 bits = bitstream_peek_bits(is, num_bits);
  bitstream_remove_bits(is, num_bits);
  return bits;
}

static inline u32 bitstream_read_bits(BitStream* is, u32 num_bits) {
  bitstream_ensure_bits(is, num_bits);
  return bitstream_pop_bits(is, num_bits);
}

static inline u8 bitstream_read_byte(BitStream* is) {
  if (is->next == is->end) return 0;
  return *is->next++;
}

static inline u16 bitstream_read_u16(BitStream* is) {
  if (static_cast<size_t>(is->end - is->next) < 2) return 0;
  u16 v = read_le16(is->next);
  is->next += 2;
  return v;
}

static u8* lz_copy(u8* dst, u32 length, u32 offset, const u8* bufend, u32 min_length) {
  (void)bufend;
  const u8* src = dst - offset;
  if (min_length >= 2) {
    *dst++ = *src++;
    length--;
  }
  if (min_length >= 3) {
    *dst++ = *src++;
    length--;
  }
  while (length--) *dst++ = *src++;
  return dst;
}

// Build canonical Huffman decode table (same layout as wimlib / Linux ntfs3).
static int make_huffman_decode_table(u16 decode_table[], u32 num_syms, u32 table_bits, const u8 lens[],
                                     u32 max_codeword_len, u16 working_space[]) {
  const u32 table_num_entries = 1u << table_bits;
  u16* const len_counts = &working_space[0];
  u16* const offsets = &working_space[1 * (max_codeword_len + 1)];
  u16* const sorted_syms = &working_space[2 * (max_codeword_len + 1)];
  int left;
  void* decode_table_ptr;
  u32 sym_idx;
  u32 codeword_len;
  u32 stores_per_loop;
  u32 decode_table_pos;
  u32 len;
  u32 sym;

  for (len = 0; len <= max_codeword_len; len++) len_counts[len] = 0;
  for (sym = 0; sym < num_syms; sym++) len_counts[lens[sym]]++;

  left = 1;
  for (len = 1; len <= max_codeword_len; len++) {
    left <<= 1;
    left -= len_counts[len];
    if (left < 0) return -1;
  }

  if (left) {
    if (left == (1 << static_cast<int>(max_codeword_len))) {
      std::memset(decode_table, 0, table_num_entries * sizeof(decode_table[0]));
      return 0;
    }
    return -1;
  }

  offsets[1] = 0;
  for (len = 1; len < max_codeword_len; len++) offsets[len + 1] = offsets[len] + len_counts[len];

  for (sym = 0; sym < num_syms; sym++)
    if (lens[sym]) sorted_syms[offsets[lens[sym]]++] = sym;

  decode_table_ptr = decode_table;
  sym_idx = 0;
  codeword_len = 1;
  stores_per_loop = (1u << (table_bits - codeword_len));
  for (; stores_per_loop != 0; codeword_len++, stores_per_loop >>= 1) {
    u32 end_sym_idx = sym_idx + len_counts[codeword_len];

    for (; sym_idx < end_sym_idx; sym_idx++) {
      u16 entry = static_cast<u16>(((u32)codeword_len << 11) | sorted_syms[sym_idx]);
      u16* p = static_cast<u16*>(decode_table_ptr);
      u32 n = stores_per_loop;

      do {
        *p++ = entry;
      } while (--n);

      decode_table_ptr = p;
    }
  }

  decode_table_pos = static_cast<u16*>(decode_table_ptr) - decode_table;
  if (decode_table_pos != table_num_entries) {
    u32 j;
    u32 next_free_tree_slot;
    u32 cur_codeword;

    j = decode_table_pos;
    do {
      decode_table[j] = 0;
    } while (++j != table_num_entries);

    next_free_tree_slot = table_num_entries;

    for (cur_codeword = decode_table_pos << 1; codeword_len <= max_codeword_len;
         codeword_len++, cur_codeword <<= 1) {
      u32 end_sym_idx = sym_idx + len_counts[codeword_len];

      for (; sym_idx < end_sym_idx; sym_idx++, cur_codeword++) {
        u32 sorted_sym = sorted_syms[sym_idx];
        u32 extra_bits = codeword_len - table_bits;
        u32 node_idx = cur_codeword >> extra_bits;

        do {
          if (decode_table[node_idx] == 0) {
            decode_table[node_idx] = static_cast<u16>(next_free_tree_slot | 0xC000);
            decode_table[next_free_tree_slot++] = 0;
            decode_table[next_free_tree_slot++] = 0;
          }

          node_idx = decode_table[node_idx] & 0x3FFF;
          --extra_bits;
          node_idx += (cur_codeword >> extra_bits) & 1;
        } while (extra_bits != 0);

        decode_table[node_idx] = static_cast<u16>(sorted_sym);
      }
    }
  }
  return 0;
}

static u32 read_huffsym(BitStream* istream, const u16 decode_table[], u32 table_bits, u32 max_codeword_len) {
  u32 entry;
  u32 key_bits;

  bitstream_ensure_bits(istream, max_codeword_len);

  key_bits = bitstream_peek_bits(istream, table_bits);
  entry = decode_table[key_bits];
  if (entry < 0xC000) {
    bitstream_remove_bits(istream, entry >> 11);
    return entry & 0x7FF;
  }
  bitstream_remove_bits(istream, table_bits);
  do {
    key_bits = (entry & 0x3FFF) + bitstream_pop_bits(istream, 1);
  } while ((entry = decode_table[key_bits]) >= 0xC000);
  return entry;
}

static constexpr u32 kNumSymbols = 512;
static constexpr u32 kMaxCodewordLen = 15;
static constexpr u32 kTableBits = 12;
static constexpr u32 kMinMatchLen = 3;

} // namespace

bool DecompressHuffman(const uint8_t* compressed, size_t compressed_size, uint8_t* out, size_t out_size) {
  if (out_size == 0) return compressed_size == 0;

  u16 decode_table[(1u << kTableBits) + 2 * kNumSymbols];
  u8 lens[kNumSymbols];
  u16 working_space[2 * (1 + kMaxCodewordLen) + kNumSymbols];

  if (compressed_size < kNumSymbols / 2) return false;

  for (u32 i = 0; i < kNumSymbols / 2; i++) {
    lens[i * 2 + 0] = compressed[i] & 0xF;
    lens[i * 2 + 1] = compressed[i] >> 4;
  }

  if (make_huffman_decode_table(decode_table, kNumSymbols, kTableBits, lens, kMaxCodewordLen, working_space) != 0)
    return false;

  BitStream is{};
  init_bitstream(&is, compressed + kNumSymbols / 2, static_cast<u32>(compressed_size - kNumSymbols / 2));

  u8* out_next = out;
  u8* const out_end = out + out_size;

  while (out_next != out_end) {
    u32 sym = read_huffsym(&is, decode_table, kTableBits, kMaxCodewordLen);
    if (sym < 256) {
      *out_next++ = static_cast<u8>(sym);
    } else {
      u32 length = sym & 0xf;
      u32 log2_offset = (sym >> 4) & 0xf;

      bitstream_ensure_bits(&is, 16);

      u32 offset = (1u << log2_offset) | bitstream_pop_bits(&is, log2_offset);

      if (length == 0xf) {
        length += bitstream_read_byte(&is);
        if (length == 0xf + 0xff) length = bitstream_read_u16(&is);
      }
      length += kMinMatchLen;

      if (offset > static_cast<u32>(out_next - out)) return false;
      if (length > static_cast<u32>(out_end - out_next)) return false;

      out_next = lz_copy(out_next, length, offset, out_end, kMinMatchLen);
    }
  }

  return true;
}

} // namespace bsafe::xpress
