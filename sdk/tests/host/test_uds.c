/* The local-wireless (UDS) codec, src/os/Uds.c, on the PC. The vectors in
 * uds_vectors.h are produced independently in Python (hashlib for MD5/SHA-1,
 * a reference AES for the rest) by run.py, so a match means the C matches an
 * independent implementation of Nintendo's formats. Round-trip scenarios
 * then build and parse each frame type. */
#include "check.h"
#include "crypto.h"
#include "uds.h"
#include "uds_vectors.h"

#include <string.h>

static int find_encdata1_present(const uint8_t *tags, uint32_t len);

/* FIPS-197 AES-128 known-answer, to anchor the AES the codec builds on. */
static void aes_kat(void) {
  static const uint8_t key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06,
                                  0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d,
                                  0x0e, 0x0f};
  static const uint8_t pt[16] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66,
                                 0x77, 0x88, 0x99, 0xaa, 0xbb, 0xcc, 0xdd,
                                 0xee, 0xff};
  static const uint8_t ct[16] = {0x69, 0xc4, 0xe0, 0xd8, 0x6a, 0x7b, 0x04,
                                 0x30, 0xd8, 0xcd, 0xb7, 0x80, 0x70, 0xb4,
                                 0xc5, 0x5a};
  Aes128 a;
  uint8_t out[16];
  aes128_init(&a, key);
  aes128_encrypt(&a, pt, out);
  CHECK(memcmp(out, ct, 16) == 0);
}

static void md5_kat(void) {
  /* RFC 1321 test suite. */
  uint8_t h[16];
  static const uint8_t abc[16] = {0x90, 0x01, 0x50, 0x98, 0x3c, 0xd2, 0x4f,
                                  0xb0, 0xd6, 0x96, 0x3f, 0x7d, 0x28, 0xe1,
                                  0x7f, 0x72};
  static const uint8_t empty[16] = {0xd4, 0x1d, 0x8c, 0xd9, 0x8f, 0x00, 0xb2,
                                    0x04, 0xe9, 0x80, 0x09, 0x98, 0xec, 0xf8,
                                    0x42, 0x7e};
  uds_md5(h, (const uint8_t *)"abc", 3);
  CHECK(memcmp(h, abc, 16) == 0);
  uds_md5(h, (const uint8_t *)"", 0);
  CHECK(memcmp(h, empty, 16) == 0);
}

/* The generated vectors: md5 over a few lengths, a ctr keystream, the data
 * CCMP key, the DLP checksum and seed, and a whole beacon tag blob. */
static void vectors(void) {
  uint8_t buf[UDS_VEC_MAXLEN];
  int i;
  for (i = 0; i < UDS_VEC_MD5_N; i++) {
    uint8_t h[16];
    uds_md5(h, uds_vec_md5_in[i], uds_vec_md5_len[i]);
    CHECK(memcmp(h, uds_vec_md5_out[i], 16) == 0);
  }
  uds_aes_ctr(uds_vec_ctr_key, uds_vec_ctr_ctr, uds_vec_ctr_in, buf,
              UDS_VEC_CTR_LEN);
  CHECK(memcmp(buf, uds_vec_ctr_out, UDS_VEC_CTR_LEN) == 0);

  {
    UdsNetworkInfo ni;
    uint8_t key[16];
    memset(&ni, 0, sizeof(ni));
    memcpy(ni.host_mac, uds_vec_host_mac, 6);
    ni.channel = 11;
    ni.wlan_comm_id = UDS_VEC_COMM_ID;
    ni.id = UDS_VEC_ID;
    ni.network_id = UDS_VEC_NET_ID;
    uds_data_ccmp_key(key, uds_vec_key2d, uds_vec_pass, UDS_VEC_PASS_LEN, &ni);
    CHECK(memcmp(key, uds_vec_ccmp_key, 16) == 0);
  }

  CHECK_EQ(uds_dlp_checksum(uds_vec_dlp_pkt, UDS_VEC_DLP_LEN, UDS_VEC_DLP_SEED),
           UDS_VEC_DLP_CKSUM);
  CHECK_EQ(uds_dlp_seed(uds_vec_host_mac, uds_vec_key39, uds_vec_dlp_iv),
           UDS_VEC_DLP_SEED2);
}

/* Build the exact beacon tag blob and compare to the Python one, then parse
 * it back and check the fields and nodes survive. */
static void beacon_roundtrip(void) {
  UdsNetworkInfo ni, got;
  UdsNodeInfo nodes[UDS_MAX_NODES], out[UDS_MAX_NODES];
  uint8_t blob[600];
  uint32_t len, n = 0;
  int i;

  memset(&ni, 0, sizeof(ni));
  memcpy(ni.host_mac, uds_vec_host_mac, 6);
  ni.channel = 11;
  ni.wlan_comm_id = UDS_VEC_COMM_ID;
  ni.id = UDS_VEC_ID;
  ni.attributes = 0x1234;
  ni.network_id = UDS_VEC_NET_ID;
  ni.max_nodes = 3;
  ni.total_nodes = 2;
  ni.app_data_size = UDS_VEC_APP_LEN;
  memcpy(ni.app_data, uds_vec_app_data, UDS_VEC_APP_LEN);

  memset(nodes, 0, sizeof(nodes));
  nodes[0].friend_code_seed = 0x1122334455667788ull;
  nodes[0].username[0] = 'A';
  nodes[0].username[1] = 'b';
  nodes[0].network_node_id = 1;
  nodes[1].friend_code_seed = 0x99aabbccddeeff00ull;
  nodes[1].username[0] = 'Z';
  nodes[1].network_node_id = 2;
  /* node 2 is an empty slot */

  len = uds_beacon_build(blob, sizeof(blob), &ni, nodes, 3, uds_vec_beacon_key);
  CHECK(len == UDS_VEC_BEACON_LEN);
  CHECK(len && memcmp(blob, uds_vec_beacon, len) == 0);

  CHECK(uds_beacon_parse(blob, len, uds_vec_host_mac, 11, &got, out,
                         UDS_MAX_NODES, &n, uds_vec_beacon_key) == 1);
  CHECK_EQ(got.wlan_comm_id, ni.wlan_comm_id);
  CHECK_EQ(got.network_id, ni.network_id);
  CHECK_EQ(got.id, ni.id);
  CHECK_EQ(got.attributes, ni.attributes);
  CHECK_EQ(got.max_nodes, 3);
  CHECK_EQ(got.total_nodes, 2);
  CHECK_EQ(got.app_data_size, UDS_VEC_APP_LEN);
  CHECK(memcmp(got.app_data, ni.app_data, UDS_VEC_APP_LEN) == 0);
  CHECK_EQ(n, 2);
  CHECK_EQ(out[0].network_node_id, 1);
  CHECK_EQ(out[0].friend_code_seed, 0x1122334455667788ull);
  CHECK_EQ(out[0].username[0], 'A');
  CHECK_EQ(out[0].username[1], 'b');
  CHECK_EQ(out[1].network_node_id, 2);
  CHECK_EQ(out[1].friend_code_seed, 0x99aabbccddeeff00ull);
  for (i = 0; i < 20; i++)
    ; /* reserved */

  /* A corrupt byte in the encrypted block must fail the MD5 check. */
  blob[len - 1] ^= 0xFF;
  CHECK(uds_beacon_parse(blob, len, uds_vec_host_mac, 11, &got, out,
                         UDS_MAX_NODES, &n, uds_vec_beacon_key) == 0);
}

/* A big beacon that spills into the second EncryptedData tag. */
static void beacon_two_tags(void) {
  UdsNetworkInfo ni, got;
  UdsNodeInfo nodes[UDS_MAX_NODES], out[UDS_MAX_NODES];
  uint8_t blob[700];
  uint32_t len, n = 0;
  int i;
  memset(&ni, 0, sizeof(ni));
  memcpy(ni.host_mac, uds_vec_host_mac, 6);
  ni.channel = 6;
  ni.wlan_comm_id = 0x41414141;
  ni.id = 1;
  ni.network_id = 0xDEADBEEF;
  ni.max_nodes = 16;
  ni.total_nodes = 16;
  memset(nodes, 0, sizeof(nodes));
  for (i = 0; i < 16; i++) {
    nodes[i].network_node_id = (uint16_t)(i + 1);
    nodes[i].friend_code_seed = 0x1000ull + i;
    nodes[i].username[0] = (uint16_t)('a' + i);
  }
  len = uds_beacon_build(blob, sizeof(blob), &ni, nodes, 16, uds_vec_beacon_key);
  /* 16 nodes => block 0x12 + 16*0x1E = 498 bytes, so a second tag exists. */
  CHECK(len > 0);
  CHECK(find_encdata1_present(blob, len));
  CHECK(uds_beacon_parse(blob, len, uds_vec_host_mac, 6, &got, out,
                         UDS_MAX_NODES, &n, uds_vec_beacon_key) == 1);
  CHECK_EQ(n, 16);
  CHECK_EQ(out[15].network_node_id, 16);
  CHECK_EQ(out[15].username[0], (uint16_t)('a' + 15));
}

/* Is there a vendor tag with Nintendo oui_type 25 (EncryptedData1)? */
static int find_encdata1_present(const uint8_t *tags, uint32_t len) {
  uint32_t i = 0;
  static const uint8_t oui[3] = {0x00, 0x1F, 0x32};
  while (i + 2u <= len) {
    uint8_t id = tags[i], l = tags[i + 1];
    if (i + 2u + l > len)
      break;
    if (id == 221 && l >= 4 && memcmp(tags + i + 2, oui, 3) == 0 &&
        tags[i + 5] == 25)
      return 1;
    i += 2u + l;
  }
  return 0;
}

static void data_roundtrip(void) {
  uint8_t frame[128];
  uint8_t payload[40];
  UdsDataFrame f;
  int i;
  for (i = 0; i < 40; i++)
    payload[i] = (uint8_t)(i * 7 + 1);
  uint32_t len = uds_data_build(frame, sizeof(frame), payload, 40, 3, 5, 1,
                                0x1234);
  CHECK(len == UDS_LLC_SIZE + UDS_SECDATA_SIZE + 40);
  CHECK_EQ(uds_frame_ethertype(frame, len), UDS_ETHER_SECUREDATA);
  CHECK(uds_data_parse(frame, len, &f) == 1);
  CHECK_EQ(f.data_channel, 3);
  CHECK_EQ(f.dest_node_id, 5);
  CHECK_EQ(f.src_node_id, 1);
  CHECK_EQ(f.sequence_number, 0x1234);
  CHECK_EQ(f.is_management, 0);
  CHECK_EQ(f.payload_len, 40);
  CHECK(memcmp(f.payload, payload, 40) == 0);
}

static void eapol_roundtrip(void) {
  uint8_t frame[0x2B0];
  UdsNodeInfo self, got, nodes[UDS_MAX_NODES], parsed[UDS_MAX_NODES];
  uint16_t assoc = 0, aid = 0;
  uint8_t ct = 0, total = 0, maxn = 0;
  uint32_t len, n = 0;
  int i;
  static const uint8_t cmac[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};

  memset(&self, 0, sizeof(self));
  self.friend_code_seed = 0x0102030405060708ull;
  self.username[0] = 'M';
  self.username[1] = 'e';
  len = uds_eapol_start_build(frame, sizeof(frame), 0xC001, UDS_CONN_CLIENT,
                              &self);
  CHECK(len == UDS_LLC_SIZE + UDS_EAPOL_START_SIZE);
  CHECK_EQ(uds_frame_ethertype(frame, len), UDS_ETHER_EAPOL);
  CHECK_EQ(uds_eapol_type(frame, len), UDS_EAPOL_START_MAGIC);
  CHECK(uds_eapol_start_parse(frame, len, &assoc, &ct, &got) == 1);
  CHECK_EQ(assoc, 0xC001);
  CHECK_EQ(ct, UDS_CONN_CLIENT);
  CHECK_EQ(got.friend_code_seed, self.friend_code_seed);
  CHECK_EQ(got.username[0], 'M');

  memset(nodes, 0, sizeof(nodes));
  for (i = 0; i < 3; i++) {
    nodes[i].network_node_id = (uint16_t)(i + 1);
    nodes[i].friend_code_seed = 0x200ull + i;
    nodes[i].username[0] = (uint16_t)('x' + i);
  }
  len = uds_eapol_logoff_build(frame, sizeof(frame), 2, cmac, nodes, 3, 3);
  CHECK(len == UDS_LLC_SIZE + UDS_EAPOL_LOGOFF_SIZE);
  CHECK_EQ(uds_eapol_type(frame, len), UDS_EAPOL_LOGOFF_MAGIC);
  CHECK(uds_eapol_logoff_parse(frame, len, &aid, &total, &maxn, parsed, &n) ==
        1);
  CHECK_EQ(aid, 2);
  CHECK_EQ(total, 3);
  CHECK_EQ(maxn, 3);
  CHECK_EQ(n, 3);
  CHECK_EQ(parsed[2].network_node_id, 3);
  CHECK_EQ(parsed[2].username[0], (uint16_t)('x' + 2));
}

static void netinfo_roundtrip(void) {
  UdsNetworkInfo ni, got;
  uint8_t img[UDS_NETINFO_SIZE];
  memset(&ni, 0, sizeof(ni));
  memcpy(ni.host_mac, uds_vec_host_mac, 6);
  ni.channel = 11;
  ni.wlan_comm_id = 0x01020304;
  ni.id = 7;
  ni.attributes = 0xABCD;
  ni.network_id = 0x89ABCDEF;
  ni.total_nodes = 4;
  ni.max_nodes = 8;
  ni.app_data_size = 5;
  memcpy(ni.app_data, "hello", 5);
  uds_netinfo_pack(img, &ni);
  CHECK(img[8] == 1);
  CHECK(img[0x0F] == 21);
  CHECK(uds_netinfo_unpack(&got, img) == 1);
  CHECK_EQ(got.wlan_comm_id, ni.wlan_comm_id);
  CHECK_EQ(got.attributes, ni.attributes);
  CHECK_EQ(got.network_id, ni.network_id);
  CHECK_EQ(got.max_nodes, 8);
  CHECK(memcmp(got.app_data, "hello", 5) == 0);
}

SCENARIOS("uds", S(aes_kat), S(md5_kat), S(vectors), S(netinfo_roundtrip),
          S(beacon_roundtrip), S(beacon_two_tags), S(data_roundtrip),
          S(eapol_roundtrip))
