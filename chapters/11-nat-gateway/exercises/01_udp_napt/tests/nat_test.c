#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "l3.h"
#include "nat.h"

#define ETH_HLEN 14
#define IP_OFF 14
#define L4_OFF 34
#define FRAME_MAX 128

#define IP4(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | \
     ((uint32_t)(c) << 8) | (uint32_t)(d))

#define H1_IP IP4(192, 168, 10, 11)
#define H2_IP IP4(192, 168, 10, 12)
#define SRV_IP IP4(203, 0, 113, 10)
#define PUB_IP IP4(203, 0, 113, 1)

static uint64_t mock_now;

uint64_t now_ms(void)
{
    return mock_now;
}

static const struct svi test_svis[] = {
    { .vid = 10, .ip = IP4(192, 168, 10, 254), .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x10}, .zone = NAT_ZONE_LAN },
    { .vid = 20, .ip = IP4(192, 168, 20, 254), .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x20}, .zone = NAT_ZONE_LAN },
    { .vid = 30, .ip = PUB_IP, .mask = 0xffffff00,
      .mac = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x30}, .zone = NAT_ZONE_WAN },
};

const struct svi *l3_svi_for_vid(uint16_t vid)
{
    size_t i;

    for (i = 0; i < sizeof(test_svis) / sizeof(test_svis[0]); i++) {
        if (test_svis[i].vid == vid)
            return &test_svis[i];
    }
    return NULL;
}

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "  %s:%d: check failed: %s\n", __FILE__,       \
                    __LINE__, #cond);                                       \
            return 1;                                                       \
        }                                                                   \
    } while (0)

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xff);
    p[2] = (uint8_t)((v >> 8) & 0xff);
    p[3] = (uint8_t)(v & 0xff);
}

static uint32_t sum_bytes(uint32_t sum, const uint8_t *p, size_t n)
{
    size_t i = 0;

    while (i + 1 < n) {
        sum += ((uint32_t)p[i] << 8) | p[i + 1];
        i += 2;
    }
    if (i < n)
        sum += (uint32_t)p[i] << 8;
    return sum;
}

static uint16_t sum_finish(uint32_t sum)
{
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static void fill_ip_checksum(uint8_t *frame)
{
    uint8_t *ip = frame + IP_OFF;
    uint16_t checksum;

    wr16(ip + 10, 0);
    checksum = sum_finish(sum_bytes(0, ip, 20));
    wr16(ip + 10, checksum);
}

static uint16_t compute_udp_checksum(const uint8_t *frame)
{
    const uint8_t *ip = frame + IP_OFF;
    const uint8_t *udp = frame + L4_OFF;
    uint32_t src = rd32(ip + 12);
    uint32_t dst = rd32(ip + 16);
    uint16_t udp_len = rd16(udp + 4);
    uint32_t sum = 0;
    uint16_t checksum;

    sum += (src >> 16) & 0xffff;
    sum += src & 0xffff;
    sum += (dst >> 16) & 0xffff;
    sum += dst & 0xffff;
    sum += (uint32_t)IPPROTO_UDP;
    sum += udp_len;
    /* Skip the UDP checksum field (offset 6): treat it as zero. */
    sum = sum_bytes(sum, udp, 6);
    sum = sum_bytes(sum, udp + 8, (size_t)udp_len - 8);
    checksum = sum_finish(sum);
    if (checksum == 0)
        checksum = 0xffff;
    return checksum;
}

static size_t build_frame(uint8_t *frame, uint8_t proto,
                          uint32_t src_ip, uint32_t dst_ip,
                          uint16_t src_port, uint16_t dst_port,
                          const char *payload, size_t payload_len,
                          int zero_checksum)
{
    static const uint8_t dst_mac[6] = {0x02, 0x00, 0x00, 0x00, 0xfe, 0x10};
    static const uint8_t src_mac[6] = {0x02, 0x00, 0x00, 0x00, 0x10, 0x11};
    uint8_t *ip = frame + IP_OFF;
    uint8_t *l4 = frame + L4_OFF;
    size_t l4_len = (proto == IPPROTO_UDP ? 8u : 20u) + payload_len;
    size_t total_len = 20u + l4_len;
    size_t frame_len = ETH_HLEN + total_len;

    memset(frame, 0, FRAME_MAX);
    memcpy(frame, dst_mac, 6);
    memcpy(frame + 6, src_mac, 6);
    wr16(frame + 12, 0x0800);

    ip[0] = 0x45;
    ip[1] = 0;
    wr16(ip + 2, (uint16_t)total_len);
    wr16(ip + 4, 1);
    wr16(ip + 6, 0);
    ip[8] = 64;
    ip[9] = proto;
    wr16(ip + 10, 0);
    wr32(ip + 12, src_ip);
    wr32(ip + 16, dst_ip);
    fill_ip_checksum(frame);

    if (proto == IPPROTO_UDP) {
        wr16(l4 + 0, src_port);
        wr16(l4 + 2, dst_port);
        wr16(l4 + 4, (uint16_t)l4_len);
        wr16(l4 + 6, 0);
        if (payload_len > 0)
            memcpy(l4 + 8, payload, payload_len);
        if (!zero_checksum)
            wr16(l4 + 6, compute_udp_checksum(frame));
    } else {
        /* Minimal TCP header; unsupported-protocol test only needs proto/TCP. */
        wr16(l4 + 0, src_port);
        wr16(l4 + 2, dst_port);
        wr32(l4 + 4, 0);
        wr32(l4 + 8, 0);
        l4[12] = 0x50; /* data offset = 5 */
        l4[13] = 0x02; /* SYN */
        wr16(l4 + 14, 65535);
        wr16(l4 + 16, 0);
        wr16(l4 + 18, 0);
        if (payload_len > 0)
            memcpy(l4 + 20, payload, payload_len);
    }

    return frame_len;
}

static void init_frame(struct br_frame *f, uint8_t *frame, size_t len,
                       uint16_t vid)
{
    memset(f, 0, sizeof(*f));
    f->data = frame;
    f->len = len;
    f->dst = frame;
    f->src = frame + 6;
    f->vid = vid;
}

static void reset_nat(void)
{
    setenv("NAT_UDP_TIMEOUT_SEC", "5", 1);
    setenv("NAT_PORT_MIN", "41000", 1);
    setenv("NAT_PORT_MAX", "41999", 1);
    nat_init();
}

static int tuple_equal(const struct flow_tuple *a, const struct flow_tuple *b)
{
    return a->proto == b->proto &&
           a->src_ip == b->src_ip && a->dst_ip == b->dst_ip &&
           a->src_port == b->src_port && a->dst_port == b->dst_port;
}

static int find_original(const struct nat_entry *entries, int n,
                         const struct flow_tuple *original)
{
    int i;

    for (i = 0; i < n; i++) {
        if (tuple_equal(&entries[i].original, original))
            return i;
    }
    return -1;
}

static int udp_checksum_valid(const uint8_t *frame)
{
    uint16_t stored = rd16(frame + L4_OFF + 6);

    return stored != 0 && stored == compute_udp_checksum(frame);
}

static int test_port_preserve_and_conflict(void)
{
    uint8_t buf1[FRAME_MAX], buf2[FRAME_MAX];
    struct br_frame f1, f2;
    struct nat_entry entries[8];
    struct flow_tuple key1, key2;
    size_t len1, len2;
    int n, idx;

    reset_nat();
    mock_now = 1000;

    len1 = build_frame(buf1, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9070,
                       "h1-req", 6, 0);
    init_frame(&f1, buf1, len1, 10);
    CHECK(nat_outbound(&f1, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd32(buf1 + IP_OFF + 12) == PUB_IP);
    CHECK(rd16(buf1 + L4_OFF) == 41000);
    CHECK(rd32(buf1 + IP_OFF + 16) == SRV_IP);
    CHECK(rd16(buf1 + L4_OFF + 2) == 9070);

    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    memset(&key1, 0, sizeof(key1));
    key1.proto = IPPROTO_UDP;
    key1.src_ip = H1_IP;
    key1.dst_ip = SRV_IP;
    key1.src_port = 41000;
    key1.dst_port = 9070;
    idx = find_original(entries, n, &key1);
    CHECK(idx >= 0);
    CHECK(entries[idx].translated.src_ip == PUB_IP);
    CHECK(entries[idx].translated.src_port == 41000);
    CHECK(entries[idx].translated.dst_ip == SRV_IP);
    CHECK(entries[idx].translated.dst_port == 9070);

    len2 = build_frame(buf2, IPPROTO_UDP, H2_IP, SRV_IP, 41000, 9070,
                       "h2-req", 6, 0);
    init_frame(&f2, buf2, len2, 10);
    CHECK(nat_outbound(&f2, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd32(buf2 + IP_OFF + 12) == PUB_IP);
    CHECK(rd16(buf2 + L4_OFF) == 41001);
    CHECK(rd32(buf2 + IP_OFF + 16) == SRV_IP);
    CHECK(rd16(buf2 + L4_OFF + 2) == 9070);

    n = nat_snapshot(entries, 8);
    CHECK(n == 2);
    memset(&key2, 0, sizeof(key2));
    key2.proto = IPPROTO_UDP;
    key2.src_ip = H2_IP;
    key2.dst_ip = SRV_IP;
    key2.src_port = 41000;
    key2.dst_port = 9070;
    idx = find_original(entries, n, &key1);
    CHECK(idx >= 0);
    CHECK(entries[idx].translated.src_port == 41000);
    idx = find_original(entries, n, &key2);
    CHECK(idx >= 0);
    CHECK(entries[idx].translated.src_port == 41001);
    return 0;
}

static int test_udp_checksum_and_zero(void)
{
    uint8_t buf[FRAME_MAX], rbuf[FRAME_MAX];
    uint8_t zbuf[FRAME_MAX], rzbuf[FRAME_MAX];
    struct br_frame f, rf, zf, rzf;
    struct nat_entry entries[8];
    struct flow_tuple key;
    size_t len, rlen, zlen, rzlen;
    uint16_t public_port;
    int n, idx;

    /* Normal outbound: UDP checksum is recomputed after IP/port rewrite. */
    reset_nat();
    mock_now = 2000;
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 40001, 9070,
                      "hello", 5, 0);
    CHECK(rd16(buf + L4_OFF + 6) != 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd32(buf + IP_OFF + 12) == PUB_IP);
    CHECK(rd16(buf + L4_OFF) == 41000);
    CHECK(udp_checksum_valid(buf));

    /* Normal inbound: reverse NAT restores dst IP/port and checksum. */
    rlen = build_frame(rbuf, IPPROTO_UDP, SRV_IP, PUB_IP, 9070, 41000,
                       "echo:hello", 10, 0);
    CHECK(rd16(rbuf + L4_OFF + 6) != 0);
    init_frame(&rf, rbuf, rlen, 30);
    CHECK(nat_inbound(&rf));
    CHECK(rd32(rbuf + IP_OFF + 16) == H1_IP);
    CHECK(rd16(rbuf + L4_OFF + 2) == 40001);
    CHECK(udp_checksum_valid(rbuf));

    /* Zero outbound: UDP checksum 0 must remain 0. */
    reset_nat();
    mock_now = 3000;
    zlen = build_frame(zbuf, IPPROTO_UDP, H1_IP, SRV_IP, 41002, 9070,
                       "zero", 4, 1);
    CHECK(rd16(zbuf + L4_OFF + 6) == 0);
    init_frame(&zf, zbuf, zlen, 10);
    CHECK(nat_outbound(&zf, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd32(zbuf + IP_OFF + 12) == PUB_IP);
    CHECK(rd16(zbuf + L4_OFF) == 41002);
    CHECK(rd16(zbuf + L4_OFF + 6) == 0);

    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    memset(&key, 0, sizeof(key));
    key.proto = IPPROTO_UDP;
    key.src_ip = H1_IP;
    key.dst_ip = SRV_IP;
    key.src_port = 41002;
    key.dst_port = 9070;
    idx = find_original(entries, n, &key);
    CHECK(idx >= 0);
    public_port = entries[idx].translated.src_port;
    CHECK(public_port == 41002);

    /* Zero inbound: checksum 0 must remain 0 after reverse NAT too. */
    rzlen = build_frame(rzbuf, IPPROTO_UDP, SRV_IP, PUB_IP, 9070,
                        public_port, "echo:zero", 9, 1);
    CHECK(rd16(rzbuf + L4_OFF + 6) == 0);
    init_frame(&rzf, rzbuf, rzlen, 30);
    CHECK(nat_inbound(&rzf));
    CHECK(rd32(rzbuf + IP_OFF + 16) == H1_IP);
    CHECK(rd16(rzbuf + L4_OFF + 2) == 41002);
    CHECK(rd16(rzbuf + L4_OFF + 6) == 0);
    return 0;
}

static int test_reverse_lookup_and_filter(void)
{
    uint8_t buf[FRAME_MAX], rbuf[FRAME_MAX], bad[FRAME_MAX], copy[FRAME_MAX];
    struct br_frame f, rf, bf;
    struct nat_entry entries[8];
    struct flow_tuple key;
    size_t len, rlen, badlen;
    uint16_t public_port;
    int n, idx;

    reset_nat();
    mock_now = 4000;
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 40000, 9070,
                      "hello", 5, 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    memset(&key, 0, sizeof(key));
    key.proto = IPPROTO_UDP;
    key.src_ip = H1_IP;
    key.dst_ip = SRV_IP;
    key.src_port = 40000;
    key.dst_port = 9070;
    idx = find_original(entries, n, &key);
    CHECK(idx >= 0);
    public_port = entries[idx].translated.src_port;
    CHECK(public_port == 41000);

    /* Exact reply tuple: server -> public IP/public port, hits and restores. */
    rlen = build_frame(rbuf, IPPROTO_UDP, SRV_IP, PUB_IP, 9070, public_port,
                       "echo:hello", 10, 0);
    init_frame(&rf, rbuf, rlen, 30);
    CHECK(nat_inbound(&rf));
    CHECK(rd32(rbuf + IP_OFF + 16) == H1_IP);
    CHECK(rd16(rbuf + L4_OFF + 2) == 40000);
    CHECK(udp_checksum_valid(rbuf));

    /* Wrong remote source port: must miss and leave the frame untouched. */
    badlen = build_frame(bad, IPPROTO_UDP, SRV_IP, PUB_IP, 9071, public_port,
                         "spoof", 5, 0);
    memcpy(copy, bad, badlen);
    init_frame(&bf, bad, badlen, 30);
    CHECK(!nat_inbound(&bf));
    CHECK(memcmp(bad, copy, badlen) == 0);

    /* Wrong remote source IP: must miss and leave the frame untouched. */
    badlen = build_frame(bad, IPPROTO_UDP, SRV_IP + 1, PUB_IP, 9070,
                         public_port, "spoof", 5, 0);
    memcpy(copy, bad, badlen);
    init_frame(&bf, bad, badlen, 30);
    CHECK(!nat_inbound(&bf));
    CHECK(memcmp(bad, copy, badlen) == 0);

    /* Wrong public destination port: must miss as well. */
    badlen = build_frame(bad, IPPROTO_UDP, SRV_IP, PUB_IP, 9070,
                         (uint16_t)(public_port + 1), "spoof", 5, 0);
    memcpy(copy, bad, badlen);
    init_frame(&bf, bad, badlen, 30);
    CHECK(!nat_inbound(&bf));
    CHECK(memcmp(bad, copy, badlen) == 0);
    return 0;
}

static int test_timeout_releases_port(void)
{
    uint8_t buf[FRAME_MAX], rbuf[FRAME_MAX], buf2[FRAME_MAX];
    struct br_frame f, rf, f2;
    struct nat_entry entries[8];
    struct flow_tuple key;
    size_t len, rlen, len2;
    int n, idx;

    reset_nat();
    mock_now = 10000;
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9070,
                      "before", 6, 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    CHECK(entries[0].translated.src_port == 41000);

    /* Advance beyond the 5 second timeout and run the aging scan. */
    mock_now = 10000 + 5001;
    nat_age(mock_now);
    n = nat_snapshot(entries, 8);
    CHECK(n == 0);

    /* The reply mapping is gone from the reverse index too. */
    rlen = build_frame(rbuf, IPPROTO_UDP, SRV_IP, PUB_IP, 9070, 41000,
                       "echo:late", 10, 0);
    init_frame(&rf, rbuf, rlen, 30);
    CHECK(!nat_inbound(&rf));

    /* Rebuilding the same flow reuses the released port 41000. */
    len2 = build_frame(buf2, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9070,
                       "after", 5, 0);
    init_frame(&f2, buf2, len2, 10);
    CHECK(nat_outbound(&f2, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd16(buf2 + L4_OFF) == 41000);
    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    memset(&key, 0, sizeof(key));
    key.proto = IPPROTO_UDP;
    key.src_ip = H1_IP;
    key.dst_ip = SRV_IP;
    key.src_port = 41000;
    key.dst_port = 9070;
    idx = find_original(entries, n, &key);
    CHECK(idx >= 0);
    CHECK(entries[idx].translated.src_port == 41000);
    return 0;
}

static int test_unsupported_proto_drops(void)
{
    uint8_t tbuf[FRAME_MAX], ubuf[FRAME_MAX], copy[FRAME_MAX];
    struct br_frame tf, uf;
    struct nat_entry entries[8];
    size_t tlen, ulen;
    int n;

    reset_nat();
    mock_now = 5000;

    tlen = build_frame(tbuf, IPPROTO_TCP, H1_IP, SRV_IP, 42000, 8080,
                       "x", 1, 0);
    memcpy(copy, tbuf, tlen);
    init_frame(&tf, tbuf, tlen, 10);
    CHECK(!nat_outbound(&tf, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(memcmp(tbuf, copy, tlen) == 0);
    n = nat_snapshot(entries, 8);
    CHECK(n == 0);

    /* Positive control: UDP still creates a mapping in the same table. */
    ulen = build_frame(ubuf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9070,
                       "h1-req", 6, 0);
    init_frame(&uf, ubuf, ulen, 10);
    CHECK(nat_outbound(&uf, NAT_ZONE_LAN, NAT_ZONE_WAN));
    n = nat_snapshot(entries, 8);
    CHECK(n == 1);
    CHECK(entries[0].original.proto == IPPROTO_UDP);
    return 0;
}

static int test_zone_guard_no_nat(void)
{
    uint8_t buf[FRAME_MAX], copy[FRAME_MAX];
    struct br_frame f;
    struct nat_entry entries[4];
    size_t len;

    reset_nat();
    mock_now = 5500;

    /* LAN -> LAN must not be translated even if handed to nat_outbound(). */
    len = build_frame(buf, IPPROTO_UDP, H1_IP, IP4(192, 168, 20, 13),
                      41000, 9070, "lan-lan", 7, 0);
    memcpy(copy, buf, len);
    init_frame(&f, buf, len, 10);
    CHECK(!nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_LAN));
    CHECK(memcmp(buf, copy, len) == 0);
    CHECK(nat_snapshot(entries, 4) == 0);
    return 0;
}

static int test_port_exhaustion(void)
{
    uint8_t buf[FRAME_MAX], copy[FRAME_MAX];
    struct br_frame f;
    struct nat_entry entries[4];
    size_t len;

    reset_nat();
    setenv("NAT_PORT_MIN", "41000", 1);
    setenv("NAT_PORT_MAX", "41001", 1);
    nat_init();
    mock_now = 7000;

    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9070,
                      "one", 3, 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd16(buf + L4_OFF) == 41000);

    len = build_frame(buf, IPPROTO_UDP, H2_IP, SRV_IP, 41000, 9070,
                      "two", 3, 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(rd16(buf + L4_OFF) == 41001);

    /* Range is exhausted: a third mapping fails and leaves the frame intact. */
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 9071,
                      "three", 5, 0);
    memcpy(copy, buf, len);
    init_frame(&f, buf, len, 10);
    CHECK(!nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(memcmp(buf, copy, len) == 0);
    CHECK(nat_snapshot(entries, 4) == 2);
    return 0;
}

static int test_table_full_and_cleanup(void)
{
    uint8_t buf[FRAME_MAX], copy[FRAME_MAX];
    struct br_frame f;
    struct nat_entry entries[NAT_MAX_ENTRIES];
    size_t len;
    int i, n;

    reset_nat();
    mock_now = 8000;
    for (i = 0; i < NAT_MAX_ENTRIES; i++) {
        len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000,
                          (uint16_t)(10000 + i), "f", 1, 0);
        init_frame(&f, buf, len, 10);
        CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    }
    n = nat_snapshot(entries, NAT_MAX_ENTRIES);
    CHECK(n == NAT_MAX_ENTRIES);

    /* Table full rejects a new flow without modifying frame or table. */
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 20000,
                      "full", 4, 0);
    memcpy(copy, buf, len);
    init_frame(&f, buf, len, 10);
    CHECK(!nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    CHECK(memcmp(buf, copy, len) == 0);
    n = nat_snapshot(entries, NAT_MAX_ENTRIES);
    CHECK(n == NAT_MAX_ENTRIES);

    /* Once the mappings expire, the full table is cleaned before insertion. */
    mock_now = 8000 + 5001;
    len = build_frame(buf, IPPROTO_UDP, H1_IP, SRV_IP, 41000, 20001,
                      "new", 3, 0);
    init_frame(&f, buf, len, 10);
    CHECK(nat_outbound(&f, NAT_ZONE_LAN, NAT_ZONE_WAN));
    n = nat_snapshot(entries, NAT_MAX_ENTRIES);
    CHECK(n == 1);
    return 0;
}

typedef int (*test_fn)(void);

static int run_test(const char *name, test_fn fn)
{
    int rc = fn();

    if (rc == 0) {
        printf("ok - %s\n", name);
    } else {
        fprintf(stderr, "not ok - %s\n", name);
    }
    return rc;
}

int main(void)
{
    int failed = 0;

    failed += run_test("test_port_preserve_and_conflict",
                       test_port_preserve_and_conflict);
    failed += run_test("test_udp_checksum_and_zero",
                       test_udp_checksum_and_zero);
    failed += run_test("test_reverse_lookup_and_filter",
                       test_reverse_lookup_and_filter);
    failed += run_test("test_timeout_releases_port",
                       test_timeout_releases_port);
    failed += run_test("test_unsupported_proto_drops",
                       test_unsupported_proto_drops);
    failed += run_test("test_zone_guard_no_nat",
                       test_zone_guard_no_nat);
    failed += run_test("test_port_exhaustion",
                       test_port_exhaustion);
    failed += run_test("test_table_full_and_cleanup",
                       test_table_full_and_cleanup);

    if (failed != 0) {
        fprintf(stderr, "%d test(s) failed\n", failed);
        return 1;
    }
    printf("nat test ok\n");
    return 0;
}
