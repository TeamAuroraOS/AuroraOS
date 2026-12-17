/* SPDX-License-Identifier: GPL-2.0 */
/* LICENSE: GPL-2.0, part of the Wi-Fi driver. See docs/wifi.md "License and
 * credits" and docs/uds.md. The on-wire formats and their crypto are
 * Nintendo's, documented in the Citra/Azahar emulator (GPL-2.0); this is an
 * independent reimplementation of those facts, on both CPUs, with no
 * hardware calls. */

#include "uds.h"
#include "crypto.h"
#include <string.h>

const uint8_t UDS_NINTENDO_OUI[3] = {0x00, 0x1F, 0x32};

/* --- byte helpers (the wire mixes big- and little-endian fields) --- */

static void wr16be(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)(v >> 8);
  p[1] = (uint8_t)v;
}
static void wr16le(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}
static void wr32be(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}
static void wr32le(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}
static void wr64be(uint8_t *p, uint64_t v) {
  wr32be(p, (uint32_t)(v >> 32));
  wr32be(p + 4, (uint32_t)v);
}
static uint16_t rd16be(const uint8_t *p) {
  return (uint16_t)((p[0] << 8) | p[1]);
}
static uint32_t rd32be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | p[3];
}
static uint64_t rd64be(const uint8_t *p) {
  return ((uint64_t)rd32be(p) << 32) | rd32be(p + 4);
}

/* --- MD5 (RFC 1321) --- */

static uint32_t md5_rol(uint32_t x, int c) {
  return (x << c) | (x >> (32 - c));
}

static const uint8_t MD5_S[64] = {
    7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22, 7, 12, 17, 22,
    5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20, 5, 9,  14, 20,
    4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23, 4, 11, 16, 23,
    6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21, 6, 10, 15, 21};
static const uint32_t MD5_K[64] = {
    0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a,
    0xa8304613, 0xfd469501, 0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be,
    0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821, 0xf61e2562, 0xc040b340,
    0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
    0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8,
    0x676f02d9, 0x8d2a4c8a, 0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c,
    0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70, 0x289b7ec6, 0xeaa127fa,
    0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
    0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92,
    0xffeff47d, 0x85845dd1, 0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1,
    0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391};

static void md5_block(uint32_t st[4], const uint8_t block[64]) {
  uint32_t M[16], A = st[0], B = st[1], C = st[2], D = st[3];
  int i;
  for (i = 0; i < 16; i++)
    M[i] = (uint32_t)block[i * 4] | ((uint32_t)block[i * 4 + 1] << 8) |
           ((uint32_t)block[i * 4 + 2] << 16) | ((uint32_t)block[i * 4 + 3] << 24);
  for (i = 0; i < 64; i++) {
    uint32_t F;
    int g;
    if (i < 16) {
      F = (B & C) | (~B & D);
      g = i;
    } else if (i < 32) {
      F = (D & B) | (~D & C);
      g = (5 * i + 1) & 15;
    } else if (i < 48) {
      F = B ^ C ^ D;
      g = (3 * i + 5) & 15;
    } else {
      F = C ^ (B | ~D);
      g = (7 * i) & 15;
    }
    F = F + A + MD5_K[i] + M[g];
    A = D;
    D = C;
    C = B;
    B = B + md5_rol(F, MD5_S[i]);
  }
  st[0] += A;
  st[1] += B;
  st[2] += C;
  st[3] += D;
}

void uds_md5(uint8_t out[16], const uint8_t *p, uint32_t n) {
  uint32_t st[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
  uint64_t total = (uint64_t)n * 8u;
  uint32_t full = n & ~63u, i, rem = n - full;
  uint8_t tail[128];
  uint32_t tlen;
  for (i = 0; i < full; i += 64u)
    md5_block(st, p + i);
  /* One or two final blocks: the rest of the message, a 0x80 byte, zeros,
   * and the 64-bit bit length at the end. */
  memcpy(tail, p + full, rem);
  tail[rem] = 0x80;
  tlen = (rem <= 55u) ? 64u : 128u;
  memset(tail + rem + 1, 0, tlen - rem - 1);
  wr32le(tail + tlen - 8, (uint32_t)total);
  wr32le(tail + tlen - 4, (uint32_t)(total >> 32));
  md5_block(st, tail);
  if (tlen == 128u)
    md5_block(st, tail + 64);
  wr32le(out, st[0]);
  wr32le(out + 4, st[1]);
  wr32le(out + 8, st[2]);
  wr32le(out + 12, st[3]);
}

/* --- AES-128-CTR (counter is a 16-byte big-endian block) --- */

void uds_aes_ctr(const uint8_t key[16], const uint8_t ctr[16],
                 const uint8_t *in, uint8_t *out, uint32_t n) {
  Aes128 a;
  uint8_t c[16], ks[16];
  uint32_t i;
  aes128_init(&a, key);
  memcpy(c, ctr, 16);
  for (i = 0; i < n; i++) {
    if ((i & 15u) == 0u) {
      int j;
      aes128_encrypt(&a, c, ks);
      for (j = 15; j >= 0; j--)
        if (++c[j])
          break;
    }
    out[i] = (uint8_t)(in[i] ^ ks[i & 15u]);
  }
}

/* --- NetworkInfo image --- */

void uds_netinfo_pack(uint8_t out[UDS_NETINFO_SIZE], const UdsNetworkInfo *ni) {
  memset(out, 0, UDS_NETINFO_SIZE);
  memcpy(out, ni->host_mac, 6);
  out[6] = ni->channel;
  out[8] = 1; /* initialized */
  memcpy(out + 0x0C, UDS_NINTENDO_OUI, 3);
  out[0x0F] = UDS_NTAG_NETINFO;
  wr32be(out + 0x10, ni->wlan_comm_id);
  out[0x14] = ni->id;
  wr16be(out + 0x16, ni->attributes);
  wr32be(out + 0x18, ni->network_id);
  out[0x1C] = ni->total_nodes;
  out[0x1D] = ni->max_nodes;
  out[0x3F] = ni->app_data_size;
  if (ni->app_data_size <= UDS_APP_DATA_SIZE)
    memcpy(out + 0x40, ni->app_data, ni->app_data_size);
}

int uds_netinfo_unpack(UdsNetworkInfo *ni, const uint8_t in[UDS_NETINFO_SIZE]) {
  memset(ni, 0, sizeof(*ni));
  memcpy(ni->host_mac, in, 6);
  ni->channel = in[6];
  if (memcmp(in + 0x0C, UDS_NINTENDO_OUI, 3) != 0)
    return 0;
  ni->wlan_comm_id = rd32be(in + 0x10);
  ni->id = in[0x14];
  ni->attributes = rd16be(in + 0x16);
  ni->network_id = rd32be(in + 0x18);
  ni->total_nodes = in[0x1C];
  ni->max_nodes = in[0x1D];
  ni->app_data_size = in[0x3F];
  if (ni->app_data_size > UDS_APP_DATA_SIZE)
    return 0;
  memcpy(ni->app_data, in + 0x40, ni->app_data_size);
  return 1;
}

/* --- beacon --- */

void uds_beacon_ctr(uint8_t ctr[16], const UdsNetworkInfo *ni) {
  memset(ctr, 0, 16);
  memcpy(ctr, ni->host_mac, 6);
  wr32le(ctr + 6, ni->wlan_comm_id);
  ctr[10] = ni->id;
  wr32le(ctr + 12, ni->network_id);
}

/* The MD5-checked, AES-CTR encrypted node block: BeaconData{md5[16],
 * bitmask(0)} then n big-endian BeaconNodeInfo records. Returns its length
 * (0x12 + n*0x1E) in *out_len. */
static void beacon_block(uint8_t *buf, uint32_t *out_len,
                         const UdsNetworkInfo *ni, const UdsNodeInfo *nodes,
                         uint32_t n, const uint8_t beacon_key[16]) {
  uint8_t ctr[16], hash[16];
  uint32_t i, len = 0x12u + n * UDS_BEACON_NODE_SIZE;
  memset(buf, 0, 0x12u); /* md5 (filled below) + bitmask 0 */
  for (i = 0; i < n; i++) {
    uint8_t *r = buf + 0x12u + i * UDS_BEACON_NODE_SIZE;
    int j;
    wr64be(r, nodes[i].friend_code_seed);
    for (j = 0; j < 10; j++)
      wr16be(r + 8 + j * 2, nodes[i].username[j]);
    wr16be(r + 28, nodes[i].network_node_id);
  }
  uds_md5(hash, buf + 0x10, len - 0x10u); /* from bitmask onward */
  memcpy(buf, hash, 16);
  uds_beacon_ctr(ctr, ni);
  uds_aes_ctr(beacon_key, ctr, buf, buf, len);
  *out_len = len;
}

uint32_t uds_beacon_build(uint8_t *out, uint32_t cap, const UdsNetworkInfo *ni,
                          const UdsNodeInfo *nodes, uint32_t n_nodes,
                          const uint8_t beacon_key[16]) {
  uint8_t block[0x12u + UDS_MAX_NODES * UDS_BEACON_NODE_SIZE];
  uint8_t img[UDS_NETINFO_SIZE];
  uint32_t blen, pos = 0, p0, p1, netinfo_tag_len;
  if (n_nodes > UDS_MAX_NODES || ni->app_data_size > UDS_APP_DATA_SIZE)
    return 0;
  beacon_block(block, &blen, ni, nodes, n_nodes, beacon_key);
  p0 = blen < UDS_ENC_CUTOFF ? blen : UDS_ENC_CUTOFF;
  p1 = blen > UDS_ENC_CUTOFF ? blen - UDS_ENC_CUTOFF : 0;
  netinfo_tag_len = 2u + 0x1Fu + 0x14u + 1u + ni->app_data_size;

  /* Dummy(9) + NetInfo(2+netinfo_tag_len) + Enc0(6+p0) + Enc1(6+p1 if any) */
  {
    uint32_t need = 9u + 2u + netinfo_tag_len + 6u + p0 + (p1 ? 6u + p1 : 0u);
    if (need > cap)
      return 0;
  }

  /* Dummy tag */
  out[pos++] = UDS_TAG_VENDOR;
  out[pos++] = 7u; /* oui(3)+type(1)+data(3) */
  memcpy(out + pos, UDS_NINTENDO_OUI, 3);
  pos += 3;
  out[pos++] = UDS_NTAG_DUMMY;
  out[pos++] = 0x0A;
  out[pos++] = 0x00;
  out[pos++] = 0x00;

  /* NetworkInfo tag: network_info[0x1F] (NetworkInfo image from oui onward),
   * sha_hash[0x14], appdata_size, then the application data. */
  uds_netinfo_pack(img, ni);
  out[pos++] = UDS_TAG_VENDOR;
  out[pos++] = (uint8_t)(0x1Fu + 0x14u + 1u + ni->app_data_size);
  {
    uint32_t sha_at;
    uint8_t sha[20];
    Sha1 s;
    memcpy(out + pos, img + 0x0C, 0x1F); /* network_info */
    sha_at = pos + 0x1Fu;
    memset(out + sha_at, 0, 0x14); /* sha_hash, zero while hashing */
    out[sha_at + 0x14u] = ni->app_data_size;
    memcpy(out + sha_at + 0x15u, ni->app_data, ni->app_data_size);
    /* SHA-1 over network_info..end of app data (everything after the 2-byte
     * tag header). */
    sha1_init(&s);
    sha1_update(&s, out + pos, 0x1Fu + 0x14u + 1u + ni->app_data_size);
    sha1_final(&s, sha);
    memcpy(out + sha_at, sha, 20);
    pos = sha_at + 0x15u + ni->app_data_size;
  }

  /* EncryptedData0 */
  out[pos++] = UDS_TAG_VENDOR;
  out[pos++] = (uint8_t)(4u + p0);
  memcpy(out + pos, UDS_NINTENDO_OUI, 3);
  pos += 3;
  out[pos++] = UDS_NTAG_ENCDATA0;
  memcpy(out + pos, block, p0);
  pos += p0;

  /* EncryptedData1, only when the block is larger than the cutoff */
  if (p1) {
    out[pos++] = UDS_TAG_VENDOR;
    out[pos++] = (uint8_t)(4u + p1);
    memcpy(out + pos, UDS_NINTENDO_OUI, 3);
    pos += 3;
    out[pos++] = UDS_NTAG_ENCDATA1;
    memcpy(out + pos, block + UDS_ENC_CUTOFF, p1);
    pos += p1;
  }
  return pos;
}

/* Find a vendor tag whose first four body bytes are the Nintendo OUI and the
 * given oui_type. Returns the tag body (starting at the OUI) and its length
 * in *blen, or NULL. The NetworkInfo tag carries its oui/type as the first
 * bytes of network_info, so its caller keeps them; the EncryptedData tags
 * treat those four bytes as a prefix and skip them. */
static const uint8_t *find_vendor(const uint8_t *tags, uint32_t len,
                                  uint8_t ntype, uint32_t *blen) {
  uint32_t i = 0;
  while (i + 2u <= len) {
    uint8_t id = tags[i], l = tags[i + 1];
    const uint8_t *body = tags + i + 2u;
    if (i + 2u + l > len)
      break;
    if (id == UDS_TAG_VENDOR && l >= 4u &&
        memcmp(body, UDS_NINTENDO_OUI, 3) == 0 && body[3] == ntype) {
      *blen = l;
      return body;
    }
    i += 2u + l;
  }
  return NULL;
}

int uds_beacon_parse(const uint8_t *tags, uint32_t len,
                     const uint8_t host_mac[6], uint8_t channel,
                     UdsNetworkInfo *ni, UdsNodeInfo *nodes, uint32_t max_nodes,
                     uint32_t *n_nodes, const uint8_t beacon_key[16]) {
  const uint8_t *netinfo, *enc0, *enc1;
  uint32_t nlen = 0, e0 = 0, e1 = 0, i, blen, count = 0;
  uint8_t img[UDS_NETINFO_SIZE];
  uint8_t block[0x12u + UDS_MAX_NODES * UDS_BEACON_NODE_SIZE];
  uint8_t appsize;

  if (n_nodes)
    *n_nodes = 0;
  /* The NetworkInfo tag body begins with network_info (its first four bytes
   * are the OUI and oui_type), then sha_hash[0x14], appdata_size, app data. */
  netinfo = find_vendor(tags, len, UDS_NTAG_NETINFO, &nlen);
  if (!netinfo || nlen < 0x1Fu + 0x14u + 1u)
    return 0;
  appsize = netinfo[0x1Fu + 0x14u];
  if (appsize > UDS_APP_DATA_SIZE || nlen < 0x1Fu + 0x14u + 1u + appsize)
    return 0;

  /* Rebuild a NetworkInfo image: first 0xC bytes from the scan, 0x1F from the
   * tag, the app data at 0x40. */
  memset(img, 0, sizeof(img));
  memcpy(img, host_mac, 6);
  img[6] = channel;
  img[8] = 1;
  memcpy(img + 0x0C, netinfo, 0x1F);
  img[0x3F] = appsize;
  memcpy(img + 0x40, netinfo + 0x1Fu + 0x14u + 1u, appsize);
  if (!uds_netinfo_unpack(ni, img))
    return 0;

  /* Verify the NetworkInfo SHA-1 (over network_info..app data). */
  {
    uint8_t sha[20], want[20];
    Sha1 s;
    uint8_t tmp[0x1Fu + 0x14u + 1u + UDS_APP_DATA_SIZE];
    uint32_t tl = 0x1Fu + 0x14u + 1u + appsize;
    memcpy(tmp, netinfo, tl);
    memcpy(want, netinfo + 0x1Fu, 20);
    memset(tmp + 0x1Fu, 0, 20);
    sha1_init(&s);
    sha1_update(&s, tmp, tl);
    sha1_final(&s, sha);
    if (memcmp(sha, want, 20) != 0)
      return 0;
  }

  /* The EncryptedData tags prefix the OUI and oui_type; the node block is
   * what follows (tag body minus those four bytes), tag0 then tag1. */
  enc0 = find_vendor(tags, len, UDS_NTAG_ENCDATA0, &e0);
  enc1 = find_vendor(tags, len, UDS_NTAG_ENCDATA1, &e1);
  if (!enc0 || e0 < 4u)
    return 0;
  e0 -= 4u;
  enc0 += 4u;
  if (enc1) {
    if (e1 < 4u)
      return 0;
    e1 -= 4u;
    enc1 += 4u;
  }
  blen = e0 + (enc1 ? e1 : 0u);
  if (blen > sizeof(block) || blen < 0x12u)
    return 0;
  memcpy(block, enc0, e0);
  if (enc1)
    memcpy(block + e0, enc1, e1);

  /* Decrypt, then verify the block MD5 (over bitmask..end). */
  {
    uint8_t ctr[16], hash[16];
    uds_beacon_ctr(ctr, ni);
    uds_aes_ctr(beacon_key, ctr, block, block, blen);
    uds_md5(hash, block + 0x10, blen - 0x10u);
    if (memcmp(hash, block, 16) != 0)
      return 0;
  }

  for (i = 0; i < ni->max_nodes && i < max_nodes; i++) {
    const uint8_t *r = block + 0x12u + i * UDS_BEACON_NODE_SIZE;
    int j;
    if (0x12u + (i + 1u) * UDS_BEACON_NODE_SIZE > blen)
      break;
    memset(&nodes[i], 0, sizeof(nodes[i]));
    nodes[i].friend_code_seed = rd64be(r);
    for (j = 0; j < 10; j++)
      nodes[i].username[j] = rd16be(r + 8 + j * 2);
    nodes[i].network_node_id = rd16be(r + 28);
    if (nodes[i].network_node_id)
      count++;
  }
  if (n_nodes)
    *n_nodes = count;
  return 1;
}

/* --- data frames (plaintext; the firmware does the CCMP) --- */

void uds_data_ctr(uint8_t ctr[16], const UdsNetworkInfo *ni) {
  uint8_t s[16];
  wr32le(s, ni->wlan_comm_id);
  wr32le(s + 4, ni->network_id);
  memcpy(s + 8, ni->host_mac, 6);
  wr16le(s + 14, ni->id);
  uds_md5(ctr, s, 16);
}

void uds_data_ccmp_key(uint8_t key[16], const uint8_t key2d[16],
                       const uint8_t *pass, uint32_t plen,
                       const UdsNetworkInfo *ni) {
  uint8_t ph[16], ctr[16];
  uds_md5(ph, pass, plen);
  uds_data_ctr(ctr, ni);
  uds_aes_ctr(key2d, ctr, ph, key, 16);
}

static void llc_header(uint8_t *p, uint16_t ether) {
  p[0] = 0xAA;
  p[1] = 0xAA;
  p[2] = 0x03;
  p[3] = 0x00;
  p[4] = 0x00;
  p[5] = 0x00;
  wr16be(p + 6, ether);
}

uint32_t uds_data_build(uint8_t *out, uint32_t cap, const uint8_t *data,
                        uint32_t dlen, uint8_t channel, uint16_t dest_node,
                        uint16_t src_node, uint16_t seq) {
  uint8_t *h;
  if (UDS_LLC_SIZE + UDS_SECDATA_SIZE + dlen > cap)
    return 0;
  llc_header(out, UDS_ETHER_SECUREDATA);
  h = out + UDS_LLC_SIZE;
  wr16be(h, (uint16_t)(dlen + UDS_SECDATA_SIZE));      /* protocol_size */
  h[2] = 0;
  h[3] = 0;
  wr16be(h + 4, (uint16_t)(dlen + UDS_SECDATA_SIZE - 4)); /* securedata_size */
  h[6] = 0;                                            /* is_management */
  h[7] = channel;
  wr16be(h + 8, seq);
  wr16be(h + 10, dest_node);
  wr16be(h + 12, src_node);
  memcpy(out + UDS_LLC_SIZE + UDS_SECDATA_SIZE, data, dlen);
  return UDS_LLC_SIZE + UDS_SECDATA_SIZE + dlen;
}

uint16_t uds_frame_ethertype(const uint8_t *in, uint32_t len) {
  if (len < UDS_LLC_SIZE || in[0] != 0xAA || in[1] != 0xAA || in[2] != 0x03)
    return 0;
  {
    uint16_t e = rd16be(in + 6);
    return (e == UDS_ETHER_SECUREDATA || e == UDS_ETHER_EAPOL) ? e : 0;
  }
}

int uds_data_parse(const uint8_t *in, uint32_t len, UdsDataFrame *out) {
  const uint8_t *h;
  uint16_t psize;
  if (uds_frame_ethertype(in, len) != UDS_ETHER_SECUREDATA ||
      len < UDS_LLC_SIZE + UDS_SECDATA_SIZE)
    return 0;
  h = in + UDS_LLC_SIZE;
  psize = rd16be(h);
  if (psize < UDS_SECDATA_SIZE)
    return 0;
  out->is_management = h[6];
  out->data_channel = h[7];
  out->sequence_number = rd16be(h + 8);
  out->dest_node_id = rd16be(h + 10);
  out->src_node_id = rd16be(h + 12);
  out->payload = in + UDS_LLC_SIZE + UDS_SECDATA_SIZE;
  out->payload_len = (uint32_t)(psize - UDS_SECDATA_SIZE);
  if (UDS_LLC_SIZE + UDS_SECDATA_SIZE + out->payload_len > len)
    return 0;
  return 1;
}

void uds_ccmp_nonce(uint8_t nonce[13], const uint8_t sender_mac[6],
                    uint16_t seq) {
  nonce[0] = 0; /* priority */
  memcpy(nonce + 1, sender_mac, 6);
  nonce[7] = 0;
  nonce[8] = 0;
  nonce[9] = 0;
  nonce[10] = 0;
  nonce[11] = (uint8_t)(seq >> 8);
  nonce[12] = (uint8_t)seq;
}

void uds_ccmp_aad(uint8_t aad[22], const uint8_t sender[6],
                  const uint8_t receiver[6], const uint8_t bssid[6],
                  uint16_t frame_control) {
  int to_ds = (frame_control & 1u) != 0;
  int from_ds = (frame_control & 2u) != 0;
  wr16be(aad, (uint16_t)(frame_control & 0x8FC7u));
  if (from_ds) {
    memcpy(aad + 2, receiver, 6);
    memcpy(aad + 8, bssid, 6);
    memcpy(aad + 14, sender, 6);
  } else if (to_ds) {
    memcpy(aad + 2, bssid, 6);
    memcpy(aad + 8, sender, 6);
    memcpy(aad + 14, receiver, 6);
  } else {
    memset(aad + 2, 0, 18);
  }
  aad[20] = 0; /* sequence control, masked to 0 */
  aad[21] = 0;
}

/* --- EAPoL logon --- */

static void put_eapol_node(uint8_t *p, const UdsNodeInfo *n) {
  int j;
  memset(p, 0, 0x28);
  wr64be(p, n->friend_code_seed);
  for (j = 0; j < 10; j++)
    wr16be(p + 8 + j * 2, n->username[j]);
  wr16be(p + 0x18, n->network_node_id);
}

static void get_eapol_node(UdsNodeInfo *n, const uint8_t *p) {
  int j;
  memset(n, 0, sizeof(*n));
  n->friend_code_seed = rd64be(p);
  for (j = 0; j < 10; j++)
    n->username[j] = rd16be(p + 8 + j * 2);
  n->network_node_id = rd16be(p + 0x18);
}

uint32_t uds_eapol_start_build(uint8_t *out, uint32_t cap, uint16_t assoc_id,
                               uint8_t conn_type, const UdsNodeInfo *self) {
  uint8_t *b;
  if (UDS_LLC_SIZE + UDS_EAPOL_START_SIZE > cap)
    return 0;
  llc_header(out, UDS_ETHER_EAPOL);
  b = out + UDS_LLC_SIZE;
  memset(b, 0, UDS_EAPOL_START_SIZE);
  wr16be(b, UDS_EAPOL_START_MAGIC);
  wr16be(b + 2, assoc_id);
  b[4] = conn_type; /* enum_le<u8>, then 3 pad */
  put_eapol_node(b + 8, self);
  return UDS_LLC_SIZE + UDS_EAPOL_START_SIZE;
}

uint32_t uds_eapol_logoff_build(uint8_t *out, uint32_t cap, uint16_t assigned_id,
                                const uint8_t client_mac[6],
                                const UdsNodeInfo *nodes, uint8_t max_nodes,
                                uint8_t total_nodes) {
  uint8_t *b;
  uint32_t i;
  if (UDS_LLC_SIZE + UDS_EAPOL_LOGOFF_SIZE > cap || max_nodes > UDS_MAX_NODES)
    return 0;
  llc_header(out, UDS_ETHER_EAPOL);
  b = out + UDS_LLC_SIZE;
  memset(b, 0, UDS_EAPOL_LOGOFF_SIZE);
  wr16be(b, UDS_EAPOL_LOGOFF_MAGIC);
  wr16be(b + 4, assigned_id);
  memcpy(b + 6, client_mac, 6);
  b[0x12] = total_nodes;
  b[0x13] = max_nodes;
  for (i = 0; i < max_nodes; i++)
    put_eapol_node(b + 0x18 + i * 0x28, &nodes[i]);
  return UDS_LLC_SIZE + UDS_EAPOL_LOGOFF_SIZE;
}

uint16_t uds_eapol_type(const uint8_t *in, uint32_t len) {
  if (uds_frame_ethertype(in, len) != UDS_ETHER_EAPOL ||
      len < UDS_LLC_SIZE + 2u)
    return 0;
  {
    uint16_t m = rd16be(in + UDS_LLC_SIZE);
    return (m == UDS_EAPOL_START_MAGIC || m == UDS_EAPOL_LOGOFF_MAGIC) ? m : 0;
  }
}

int uds_eapol_start_parse(const uint8_t *in, uint32_t len, uint16_t *assoc_id,
                          uint8_t *conn_type, UdsNodeInfo *node) {
  const uint8_t *b;
  if (uds_eapol_type(in, len) != UDS_EAPOL_START_MAGIC ||
      len < UDS_LLC_SIZE + UDS_EAPOL_START_SIZE)
    return 0;
  b = in + UDS_LLC_SIZE;
  if (assoc_id)
    *assoc_id = rd16be(b + 2);
  if (conn_type)
    *conn_type = b[4];
  if (node)
    get_eapol_node(node, b + 8);
  return 1;
}

int uds_eapol_logoff_parse(const uint8_t *in, uint32_t len, uint16_t *assigned_id,
                           uint8_t *total_nodes, uint8_t *max_nodes,
                           UdsNodeInfo *nodes, uint32_t *n_nodes) {
  const uint8_t *b;
  uint32_t i, count = 0;
  uint8_t mx;
  if (uds_eapol_type(in, len) != UDS_EAPOL_LOGOFF_MAGIC ||
      len < UDS_LLC_SIZE + UDS_EAPOL_LOGOFF_SIZE)
    return 0;
  b = in + UDS_LLC_SIZE;
  if (assigned_id)
    *assigned_id = rd16be(b + 4);
  if (total_nodes)
    *total_nodes = b[0x12];
  mx = b[0x13];
  if (max_nodes)
    *max_nodes = mx;
  if (mx > UDS_MAX_NODES)
    mx = UDS_MAX_NODES;
  for (i = 0; i < mx; i++) {
    if (nodes)
      get_eapol_node(&nodes[i], b + 0x18 + i * 0x28);
    if (rd16be(b + 0x18 + i * 0x28 + 0x18))
      count++;
  }
  if (n_nodes)
    *n_nodes = count;
  return 1;
}

/* --- Download Play checksum --- */

uint32_t uds_dlp_checksum(const uint8_t *pkt, uint32_t len, uint32_t seed) {
  uint32_t h = 0, i, words = len / 4u, rem = len & 3u;
  uint8_t nex, nsh;
  uint32_t aes_swap;
  for (i = 0; i < words; i++) {
    uint8_t w[4];
    w[0] = pkt[i * 4];
    w[1] = pkt[i * 4 + 1];
    w[2] = pkt[i * 4 + 2];
    w[3] = pkt[i * 4 + 3];
    /* The checksum field (offset 8, 4 bytes) counts as zero. */
    if (i == 2u) {
      w[0] = w[1] = w[2] = w[3] = 0;
    }
    /* swap32 of the little-endian word read == big-endian value of the bytes */
    h += ((uint32_t)w[0] << 24) | ((uint32_t)w[1] << 16) |
         ((uint32_t)w[2] << 8) | w[3];
  }
  if (rem) {
    uint8_t w[4] = {0, 0, 0, 0};
    for (i = 0; i < rem; i++)
      w[i] = pkt[len - rem + i];
    h += ((uint32_t)w[0] << 24) | ((uint32_t)w[1] << 16) |
         ((uint32_t)w[2] << 8) | w[3];
  }
  nex = (uint8_t)(((seed >> 24) & 7u) + 2u);
  nsh = (uint8_t)(((seed >> 16) & 15u) + 4u);
  aes_swap = ((seed & 0xFFu) << 24) | (((seed >> 8) & 0xFFu) << 16) |
             (((seed >> 16) & 0xFFu) << 8) | ((seed >> 24) & 0xFFu);
  for (i = 0; i < nex; i++)
    h = ((h >> nsh) | (h << nsh)) ^ aes_swap;
  return ((h & 0xFFu) << 24) | (((h >> 8) & 0xFFu) << 16) |
         (((h >> 16) & 0xFFu) << 8) | ((h >> 24) & 0xFFu);
}

uint32_t uds_dlp_seed(const uint8_t host_mac[6], const uint8_t key39[16],
                      const uint8_t iv[16]) {
  uint8_t ctr[16], zero[4] = {0, 0, 0, 0}, out[4];
  int i;
  for (i = 0; i < 16; i++)
    ctr[i] = (uint8_t)(host_mac[i % 6] ^ iv[i]);
  uds_aes_ctr(key39, ctr, zero, out, 4);
  return (uint32_t)out[0] | ((uint32_t)out[1] << 8) | ((uint32_t)out[2] << 16) |
         ((uint32_t)out[3] << 24);
}
