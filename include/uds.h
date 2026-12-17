/* SPDX-License-Identifier: GPL-2.0 */
/* LICENSE: GPL-2.0, part of the Wi-Fi driver. See docs/wifi.md "License and
 * credits" and docs/uds.md. The on-wire formats and their crypto come from
 * Nintendo's NWM module and are documented in the Citra/Azahar emulator
 * (GPL-2.0); this is an independent reimplementation of those facts. */
#ifndef AURORA_UDS_H
#define AURORA_UDS_H

#include <stdint.h>

/* Local wireless (UDS): the pure, both-CPU codec for Nintendo's local-WLAN
 * beacons, data frames and logon, plus the Download Play checksum. No
 * hardware here: these functions only build and parse byte buffers and do the
 * software crypto (the chip's firmware does the CCMP of data frames itself,
 * as it does for WPA2). The driver (WiFi11.c) and apps call these. */

/* Identity and limits. */
#define UDS_MAX_NODES         16u
#define UDS_APP_DATA_SIZE     0xC8u  /* application_data in NetworkInfo */
#define UDS_NETINFO_SIZE      0x108u /* a packed NetworkInfo image */
#define UDS_BEACON_NODE_SIZE  0x1Eu  /* one BeaconNodeInfo (big-endian) */
#define UDS_NODEINFO_SIZE     40u    /* one NodeInfo (little-endian) */
#define UDS_ENC_CUTOFF        0xFAu  /* bytes in the first EncryptedData tag */
#define UDS_LLC_SIZE          8u
#define UDS_SECDATA_SIZE      14u    /* SecureDataHeader */

/* EtherTypes carried over the Nintendo LLC/SNAP header. */
#define UDS_ETHER_SECUREDATA  0x876Du
#define UDS_ETHER_EAPOL       0x888Eu

/* EAPoL logon magics and wire sizes (payload after the LLC header). */
#define UDS_EAPOL_START_MAGIC  0x0201u
#define UDS_EAPOL_LOGOFF_MAGIC 0x0202u
#define UDS_EAPOL_START_SIZE   0x30u
#define UDS_EAPOL_LOGOFF_SIZE  0x298u

/* Connection types in an EAPoL Start (and the association id magic/mask). */
#define UDS_CONN_CLIENT     1u
#define UDS_CONN_SPECTATOR  2u
#define UDS_ASSOC_ID_MAGIC  0xC000u
#define UDS_ASSOC_ID_MASK   0x3FFFu

/* The Nintendo vendor OUI and the oui_type values of its beacon tags. */
extern const uint8_t UDS_NINTENDO_OUI[3]; /* 00 1F 32 */
#define UDS_TAG_VENDOR       221u
#define UDS_TAG_SSID         0u
#define UDS_NTAG_DUMMY       20u
#define UDS_NTAG_NETINFO     21u
#define UDS_NTAG_ENCDATA0    24u
#define UDS_NTAG_ENCDATA1    25u

/* A node (player), host-endian. username is UTF-16 code units. */
typedef struct {
  uint64_t friend_code_seed;
  uint16_t username[10];
  uint16_t network_node_id; /* 1..max_nodes; 0 = none/spectator */
} UdsNodeInfo;

/* A network, host-endian. The host MAC is the beacon's source. */
typedef struct {
  uint8_t host_mac[6];
  uint8_t channel;
  uint32_t wlan_comm_id;
  uint8_t id;
  uint16_t attributes;
  uint32_t network_id;
  uint8_t total_nodes;
  uint8_t max_nodes;
  uint8_t app_data_size;
  uint8_t app_data[UDS_APP_DATA_SIZE];
} UdsNetworkInfo;

/* --- primitives --- */

/* MD5 (RFC 1321): used by the beacon block hash and the data-frame CTR. */
void uds_md5(uint8_t out[16], const uint8_t *p, uint32_t n);

/* AES-128 in counter mode (the counter is a 16-byte big-endian block that
 * increments by one per block). Encrypt and decrypt are the same operation;
 * in and out may alias. */
void uds_aes_ctr(const uint8_t key[16], const uint8_t ctr[16],
                 const uint8_t *in, uint8_t *out, uint32_t n);

/* --- NetworkInfo image --- */

/* Pack/unpack the 0x108-byte on-air NetworkInfo (big-endian fields, fixed
 * Nintendo OUI and NetInfo oui_type). unpack returns 1 on a sane image. */
void uds_netinfo_pack(uint8_t out[UDS_NETINFO_SIZE], const UdsNetworkInfo *ni);
int uds_netinfo_unpack(UdsNetworkInfo *ni, const uint8_t in[UDS_NETINFO_SIZE]);

/* --- beacon --- */

/* The 16-byte AES-CTR counter for the beacon's encrypted node list: the raw
 * bytes of {host_mac, wlan_comm_id(LE), id, pad, network_id(LE)}. */
void uds_beacon_ctr(uint8_t ctr[16], const UdsNetworkInfo *ni);

/* Build the Nintendo vendor tags of a beacon (Dummy, NetworkInfo with its
 * SHA-1, and one or two EncryptedData tags holding the MD5-checked, AES-CTR
 * encrypted node list) into out (cap bytes). The SSID and 802.11 fixed
 * parameters are added by the caller/firmware. beacon_key is the 16-byte NWM
 * key. Returns the length, or 0 if it would not fit. */
uint32_t uds_beacon_build(uint8_t *out, uint32_t cap, const UdsNetworkInfo *ni,
                          const UdsNodeInfo *nodes, uint32_t n_nodes,
                          const uint8_t beacon_key[16]);

/* Parse those tags back. host_mac and channel come from the scan (the BSSID
 * and the beacon's channel), since the tags do not carry them; the rest of ni
 * is filled from the NetworkInfo tag. Fills up to max_nodes node entries and
 * sets *n_nodes to how many carried an id. Returns 1 when the NetworkInfo
 * SHA-1 and the node-block MD5 both check. */
int uds_beacon_parse(const uint8_t *tags, uint32_t len,
                     const uint8_t host_mac[6], uint8_t channel,
                     UdsNetworkInfo *ni, UdsNodeInfo *nodes, uint32_t max_nodes,
                     uint32_t *n_nodes, const uint8_t beacon_key[16]);

/* --- data frames (plaintext body; the firmware adds/removes CCMP) --- */

/* The data-frame CCMP CTR = MD5 of {wlan_comm_id(LE), network_id(LE),
 * host_mac, id(LE u16)}. */
void uds_data_ctr(uint8_t ctr[16], const UdsNetworkInfo *ni);

/* Derive the 16-byte data CCMP key the firmware is given: AES-CTR of
 * MD5(passphrase) with counter uds_data_ctr(), under the UDS data key. On the
 * console key2d is the AES keyslot-0x2D normal key run through the engine;
 * here it is passed in so the derivation is testable off-hardware. */
void uds_data_ccmp_key(uint8_t key[16], const uint8_t key2d[16],
                       const uint8_t *pass, uint32_t plen,
                       const UdsNetworkInfo *ni);

/* Build LLCHeader + SecureDataHeader + data into out (cap bytes); returns the
 * length or 0. data_channel, node ids and sequence number as in the header. */
uint32_t uds_data_build(uint8_t *out, uint32_t cap, const uint8_t *data,
                        uint32_t dlen, uint8_t channel, uint16_t dest_node,
                        uint16_t src_node, uint16_t seq);

/* Parsed SecureData header plus a pointer into the input at the payload. */
typedef struct {
  uint16_t data_channel;
  uint8_t is_management;
  uint16_t sequence_number;
  uint16_t dest_node_id;
  uint16_t src_node_id;
  const uint8_t *payload;
  uint32_t payload_len;
} UdsDataFrame;

/* Parse an LLC+SecureData body. Returns 1 on success and SECUREDATA/EAPoL
 * are told apart by uds_frame_ethertype() first. */
int uds_data_parse(const uint8_t *in, uint32_t len, UdsDataFrame *out);

/* The EtherType in an LLC/SNAP body (UDS_ETHER_*), or 0 if it is not one. */
uint16_t uds_frame_ethertype(const uint8_t *in, uint32_t len);

/* The CCMP nonce (13 bytes) and AAD (22 bytes) for a data frame, for reading
 * captures off-hardware; the console's firmware builds these itself.
 * from_ds/to_ds pick the address order (exactly one is set). */
void uds_ccmp_nonce(uint8_t nonce[13], const uint8_t sender_mac[6], uint16_t seq);
void uds_ccmp_aad(uint8_t aad[22], const uint8_t sender[6],
                  const uint8_t receiver[6], const uint8_t bssid[6],
                  uint16_t frame_control);

/* --- EAPoL logon --- */

/* Build an EAPoL Start (joiner -> host) or Logoff (host -> joiners), each
 * prefixed with the LLC header. Return the length or 0. */
uint32_t uds_eapol_start_build(uint8_t *out, uint32_t cap, uint16_t assoc_id,
                               uint8_t conn_type, const UdsNodeInfo *self);
uint32_t uds_eapol_logoff_build(uint8_t *out, uint32_t cap, uint16_t assigned_id,
                                const uint8_t client_mac[6],
                                const UdsNodeInfo *nodes, uint8_t max_nodes,
                                uint8_t total_nodes);

/* EAPoL frame type (UDS_EAPOL_*_MAGIC) from an LLC+EAPoL body, or 0. */
uint16_t uds_eapol_type(const uint8_t *in, uint32_t len);

/* Parse a Start's assoc id, connection type and node (host side). */
int uds_eapol_start_parse(const uint8_t *in, uint32_t len, uint16_t *assoc_id,
                          uint8_t *conn_type, UdsNodeInfo *node);

/* Parse a Logoff's assigned id, node counts and node table (joiner side).
 * Fills up to UDS_MAX_NODES entries; *n_nodes gets how many had an id. */
int uds_eapol_logoff_parse(const uint8_t *in, uint32_t len, uint16_t *assigned_id,
                           uint8_t *total_nodes, uint8_t *max_nodes,
                           UdsNodeInfo *nodes, uint32_t *n_nodes);

/* --- Download Play --- */

/* The DLP packet checksum over pkt[0..len) with its 4-byte checksum field
 * (at offset 8) treated as zero, mixed by the per-host seed. */
uint32_t uds_dlp_checksum(const uint8_t *pkt, uint32_t len, uint32_t seed);

/* The per-host checksum seed: AES-CTR (under the DLP key, keyslot 0x39 on the
 * console) of four zero bytes, with the counter built from the host MAC XOR a
 * 16-byte module IV. key39 and iv are passed in for off-hardware tests. */
uint32_t uds_dlp_seed(const uint8_t host_mac[6], const uint8_t key39[16],
                      const uint8_t iv[16]);

#endif
