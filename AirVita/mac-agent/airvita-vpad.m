/*
 * airvita-vpad - the Mac itself plays the part of the "AirVita Pad" adapter:
 * a virtual DualShock 4 (IOHIDUserDevice), fed by the Vita over Wi-Fi with the
 * same protocol as the ESP32-S3 adapter, so AirVita on the Vita needs no change.
 *
 *   discovery, Vita -> broadcast:47821  "AVPAD? 2\n"
 *              Mac  -> Vita             "AVPAD! 2 47820 1 <mac name> (Mac)\n"
 *   input,     Vita -> Mac:47820        40-byte signed "AVP2" packet, ~100 per second
 *   status,    Mac  -> Vita (1 per s)   "AVPAD+ 2 usb=1 paired=1\n"
 * (protocol version 2, common/avsec.h)
 *
 * Only Vitas approved by airvita-agent (tokens.txt) are accepted: their key is
 * found by the id in the packet, and the signature and the sequence are checked. While a real
 * AirVita Pad adapter is plugged into the Mac (054C:09CC, serial "AirVita"),
 * this program stays silent and the adapter answers instead.
 *
 * Needs the com.apple.developer.hid.virtual.device entitlement: without
 * Apple's approval macOS refuses it (the program is killed at launch, or
 * exits with code 3), and airvita-agent goes on without it.
 *
 * Started by airvita-agent: airvita-vpad <mac name>
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#import <Foundation/Foundation.h>
#include <IOKit/hid/IOHIDLib.h>
#include <IOKit/hid/IOHIDKeys.h>
#include "avsec.h"
#include <mach/mach_time.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdarg.h>
#include <time.h>

/* IOHIDUserDevice: exported by IOKit.framework, header missing from recent SDKs */
typedef struct __IOHIDUserDevice *IOHIDUserDeviceRef;
typedef IOReturn (^IOHIDUserDeviceGetReportBlock)(IOHIDReportType type, uint32_t reportID,
                                                  uint8_t *report, CFIndex *reportLength);
typedef IOReturn (^IOHIDUserDeviceSetReportBlock)(IOHIDReportType type, uint32_t reportID,
                                                  const uint8_t *report, CFIndex reportLength);
extern IOHIDUserDeviceRef IOHIDUserDeviceCreateWithProperties(CFAllocatorRef allocator,
                                                              CFDictionaryRef properties,
                                                              IOOptionBits options);
extern void IOHIDUserDeviceSetDispatchQueue(IOHIDUserDeviceRef device, dispatch_queue_t queue);
extern void IOHIDUserDeviceRegisterGetReportBlock(IOHIDUserDeviceRef device, IOHIDUserDeviceGetReportBlock block);
extern void IOHIDUserDeviceRegisterSetReportBlock(IOHIDUserDeviceRef device, IOHIDUserDeviceSetReportBlock block);
extern void IOHIDUserDeviceActivate(IOHIDUserDeviceRef device);
extern void IOHIDUserDeviceCancel(IOHIDUserDeviceRef device);
extern IOReturn IOHIDUserDeviceHandleReportWithTimeStamp(IOHIDUserDeviceRef device, uint64_t timestamp,
                                                         const uint8_t *report, CFIndex reportLength);

#define DATA_PORT       47820
#define DISCOVERY_PORT  47821
#define FAILSAFE_MS     900      /* buttons released after this much silence */
#define IDLE_REMOVE_S   60       /* virtual controller removed after this long without a Vita */
#define VIRTUAL_SERIAL  "AirVita-Mac"
#define ADAPTER_SERIAL  "AirVita"

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...)
{
    char ts[32];
    time_t t = time(NULL);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", localtime(&t));
    fprintf(stderr, "%s vpad: ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* ------------------------------------------------------------------ */
/* DualShock 4 (USB), as the ESP32-S3 adapter (esp32-pad/adapter/main/pad.c) */
/* ------------------------------------------------------------------ */

static const uint8_t ds4_descriptor[] = {
    0x05, 0x01, 0x09, 0x05, 0xA1, 0x01,
    0x85, 0x01,
    0x09, 0x30, 0x09, 0x31, 0x09, 0x32, 0x09, 0x35,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x04, 0x81, 0x02,
    0x09, 0x39,
    0x15, 0x00, 0x25, 0x07, 0x35, 0x00, 0x46, 0x3B, 0x01, 0x65, 0x14,
    0x75, 0x04, 0x95, 0x01, 0x81, 0x42,
    0x65, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x0E,
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x0E, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x20,
    0x75, 0x06, 0x95, 0x01, 0x15, 0x00, 0x25, 0x7F, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x33, 0x09, 0x34,
    0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02, 0x81, 0x02,
    0x06, 0x00, 0xFF, 0x09, 0x21, 0x95, 0x36, 0x81, 0x02,
    0x85, 0x05, 0x09, 0x22, 0x95, 0x1F, 0x91, 0x02,
    0x85, 0x04, 0x09, 0x23, 0x95, 0x24, 0xB1, 0x02,
    0x85, 0x02, 0x09, 0x24, 0x95, 0x24, 0xB1, 0x02,
    0x85, 0x08, 0x09, 0x25, 0x95, 0x03, 0xB1, 0x02,
    0x85, 0x10, 0x09, 0x26, 0x95, 0x04, 0xB1, 0x02,
    0x85, 0x11, 0x09, 0x27, 0x95, 0x02, 0xB1, 0x02,
    0x85, 0x12, 0x06, 0x02, 0xFF, 0x09, 0x21, 0x95, 0x0F, 0xB1, 0x02,
    0x85, 0x13, 0x09, 0x22, 0x95, 0x16, 0xB1, 0x02,
    0x85, 0x14, 0x06, 0x05, 0xFF, 0x09, 0x20, 0x95, 0x10, 0xB1, 0x02,
    0x85, 0x15, 0x09, 0x21, 0x95, 0x2C, 0xB1, 0x02,
    0x06, 0x80, 0xFF,
    0x85, 0x81, 0x09, 0x21, 0x95, 0x06, 0xB1, 0x02,
    0x85, 0xA3, 0x09, 0x43, 0x95, 0x30, 0xB1, 0x02,
    0xC0,
};

static const struct { uint8_t id; uint8_t size; } feature_sizes[] = {
    { 0x02, 36 }, { 0x04, 36 }, { 0x08, 3 }, { 0x10, 4 }, { 0x11, 2 }, { 0x12, 15 },
    { 0x13, 22 }, { 0x14, 16 }, { 0x15, 44 }, { 0x81, 6 }, { 0xA3, 48 },
};

static const uint8_t fake_mac[6] = { 0x02, 0xA1, 0x7E, 0x00, 0x4D, 0x5E };

static void put_le16(uint8_t *p, int16_t v) { p[0] = (uint8_t) v; p[1] = (uint8_t) ((uint16_t) v >> 8); }

static int feature_body(uint8_t id, uint8_t *d)
{
    int size = 0;
    for (size_t i = 0; i < sizeof(feature_sizes) / sizeof(feature_sizes[0]); i++)
        if (feature_sizes[i].id == id) size = feature_sizes[i].size;
    if (!size) return 0;
    memset(d, 0, 64);
    switch (id) {
    case 0x02:   /* calibration */
        put_le16(d + 6, 8192);  put_le16(d + 8, -8192);
        put_le16(d + 10, 8192); put_le16(d + 12, -8192);
        put_le16(d + 14, 8192); put_le16(d + 16, -8192);
        put_le16(d + 18, 540);  put_le16(d + 20, 540);
        put_le16(d + 22, 8192); put_le16(d + 24, -8192);
        put_le16(d + 26, 8192); put_le16(d + 28, -8192);
        put_le16(d + 30, 8192); put_le16(d + 32, -8192);
        break;
    case 0x12:
        for (int i = 0; i < 6; i++) d[i] = fake_mac[5 - i];
        d[6] = 0x08; d[7] = 0x25; d[8] = 0x00;
        break;
    case 0x81:
        for (int i = 0; i < 6; i++) d[i] = fake_mac[5 - i];
        break;
    case 0xA3:
        memcpy(d, "Sep 21 2018", 11);
        memcpy(d + 16, "04:50:51", 8);
        d[32] = 0x01; d[40] = 0x01; d[41] = 0x08;
        break;
    }
    return size;
}

/* ------------------------------------------------------------------ */
/* packet from the Vita (src/pad_wifi.c)                               */
/* ------------------------------------------------------------------ */

typedef avsec_pad_packet_t pad_packet_t;   /* "AVP2", signed */

enum {
    VITA_SELECT = 0x0001, VITA_L3 = 0x0002, VITA_R3 = 0x0004, VITA_START = 0x0008,
    VITA_UP = 0x0010, VITA_RIGHT = 0x0020, VITA_DOWN = 0x0040, VITA_LEFT = 0x0080,
    VITA_L = 0x0100, VITA_R = 0x0200, VITA_L1 = 0x0400, VITA_R1 = 0x0800,
    VITA_TRIANGLE = 0x1000, VITA_CIRCLE = 0x2000, VITA_CROSS = 0x4000, VITA_SQUARE = 0x8000,
};
enum {
    TOUCH_ZL = 1 << 0, TOUCH_L3 = 1 << 1, TOUCH_HOME = 1 << 2, TOUCH_CAPTURE = 1 << 3,
    TOUCH_R3 = 1 << 4, TOUCH_ZR = 1 << 5, TOUCH_SWAP_LEFT = 1 << 6, TOUCH_SWAP_RIGHT = 1 << 7,
};

static uint8_t dpad_hat(uint32_t b)
{
    int up = b & VITA_UP, down = b & VITA_DOWN, left = b & VITA_LEFT, right = b & VITA_RIGHT;
    if (up && right) return 1;
    if (down && right) return 3;
    if (down && left) return 5;
    if (up && left) return 7;
    if (up) return 0;
    if (right) return 2;
    if (down) return 4;
    if (left) return 6;
    return 8;
}

static uint8_t report_counter;
static uint16_t sensor_timestamp;

/* 64 bytes: report id 1, then the 63 bytes the ESP32 sends */
static void build_report(uint8_t *out, const pad_packet_t *s, int neutral)
{
    memset(out, 0, 64);
    out[0] = 0x01;
    uint8_t *r = out + 1;
    uint32_t b = neutral ? 0 : s->buttons;
    uint8_t t = neutral ? 0 : s->touch;
    r[0] = neutral ? 128 : s->lx;
    r[1] = neutral ? 128 : s->ly;
    r[2] = neutral ? 128 : s->rx;
    r[3] = neutral ? 128 : s->ry;

    uint8_t b0 = dpad_hat(b);
    if (b & VITA_SQUARE) b0 |= 0x10;
    if (b & VITA_CROSS) b0 |= 0x20;
    if (b & VITA_CIRCLE) b0 |= 0x40;
    if (b & VITA_TRIANGLE) b0 |= 0x80;
    r[4] = b0;

    int l1 = (b & (VITA_L | VITA_L1)) != 0, l2 = (t & TOUCH_ZL) != 0;
    int r1 = (b & (VITA_R | VITA_R1)) != 0, r2 = (t & TOUCH_ZR) != 0;
    if (t & TOUCH_SWAP_LEFT) { int x = l1; l1 = l2; l2 = x; }
    if (t & TOUCH_SWAP_RIGHT) { int x = r1; r1 = r2; r2 = x; }
    uint8_t b1 = 0;
    if (l1) b1 |= 0x01;
    if (r1) b1 |= 0x02;
    if (l2) b1 |= 0x04;
    if (r2) b1 |= 0x08;
    if (b & VITA_SELECT) b1 |= 0x10;
    if (b & VITA_START) b1 |= 0x20;
    if ((b & VITA_L3) || (t & TOUCH_L3)) b1 |= 0x40;
    if ((b & VITA_R3) || (t & TOUCH_R3)) b1 |= 0x80;
    r[5] = b1;

    uint8_t b2 = (uint8_t) (report_counter << 2);
    if (t & TOUCH_HOME) b2 |= 0x01;
    if (t & TOUCH_CAPTURE) b2 |= 0x02;
    r[6] = b2;
    r[7] = l2 ? 0xFF : 0x00;
    r[8] = r2 ? 0xFF : 0x00;
    sensor_timestamp += 750;                    /* 4 ms in 5.33 us units */
    r[9] = (uint8_t) sensor_timestamp;
    r[10] = (uint8_t) (sensor_timestamp >> 8);
    put_le16(r + 19, 8192);                     /* accelerometer: flat, 1 g */
    r[29] = 0x1A;                               /* cable, battery full */
    r[32] = 1;
    r[33] = report_counter;
    r[34] = 0x80;
    r[38] = 0x80;
    report_counter = (report_counter + 1) & 0x3F;
}

/* ------------------------------------------------------------------ */
/* state (everything runs on one serial queue)                         */
/* ------------------------------------------------------------------ */

static dispatch_queue_t q;
static char mac_name[128] = "Mac";
static char tokens_path[1200];

static IOHIDUserDeviceRef dev;
static int adapter_present;          /* a real AirVita Pad is plugged into this Mac */

static pad_packet_t state;
static int have_state;
static uint64_t last_packet_ms, last_status_ms, device_created_ms;
static struct sockaddr_in vita_addr;
static uint8_t vita_id[AVSEC_ID_LEN];

static int data_sock = -1, disc_sock = -1;
static uint64_t reports_sent, reports_failed, packets_ok, packets_unknown, packets_bad;

static uint64_t now_ms(void)
{
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom / 1000000ULL;
}

/* ------------------------------------------------------------------ */
/* approved Vitas (tokens.txt, written by airvita-agent)               */
/* ------------------------------------------------------------------ */

#define MAX_TOKENS 32
static uint8_t known[MAX_TOKENS][AVSEC_KEY_LEN];
static uint8_t known_id[MAX_TOKENS][AVSEC_ID_LEN];
static avsec_replay_t known_replay[MAX_TOKENS];
static int known_count;
static time_t tokens_mtime;

static void load_tokens(void)
{
    struct stat st;
    if (stat(tokens_path, &st) != 0) {
        known_count = 0;
        return;
    }
    if (st.st_mtime == tokens_mtime && known_count) return;
    tokens_mtime = st.st_mtime;
    known_count = 0;
    memset(known_replay, 0, sizeof(known_replay));
    FILE *f = fopen(tokens_path, "r");
    if (!f) return;
    char line[256];
    while (known_count < MAX_TOKENS && fgets(line, sizeof(line), f)) {
        if (strlen(line) < AVSEC_KEY_LEN * 2 || avsec_unhex(line, known[known_count], AVSEC_KEY_LEN)) continue;
        avsec_id(known[known_count], known_id[known_count]);
        known_count++;
    }
    fclose(f);
}

/* index of the approved Vita with that id, or -1 */
static int find_vita(const uint8_t *id)
{
    load_tokens();
    for (int i = 0; i < known_count; i++)
        if (avsec_equal(known_id[i], id, AVSEC_ID_LEN)) return i;
    return -1;
}

/* ------------------------------------------------------------------ */
/* virtual controller                                                  */
/* ------------------------------------------------------------------ */

static IOHIDUserDeviceRef create_device(void)
{
    NSDictionary *props = @{
        @kIOHIDReportDescriptorKey: [NSData dataWithBytes:ds4_descriptor length:sizeof(ds4_descriptor)],
        @kIOHIDVendorIDKey: @0x054C,
        @kIOHIDProductIDKey: @0x09CC,
        @kIOHIDVersionNumberKey: @0x0100,
        @kIOHIDTransportKey: @"USB",
        @kIOHIDManufacturerKey: @"Sony Interactive Entertainment",
        @kIOHIDProductKey: @"Wireless Controller",
        @kIOHIDSerialNumberKey: @VIRTUAL_SERIAL,
    };
    IOHIDUserDeviceRef d = IOHIDUserDeviceCreateWithProperties(kCFAllocatorDefault, (__bridge CFDictionaryRef) props, 0);
    if (!d) return NULL;
    IOHIDUserDeviceSetDispatchQueue(d, q);
    IOHIDUserDeviceRegisterGetReportBlock(d, ^IOReturn(IOHIDReportType type, uint32_t reportID,
                                                       uint8_t *report, CFIndex *reportLength) {
        uint8_t body[64];
        int size = (type == kIOHIDReportTypeFeature) ? feature_body((uint8_t) reportID, body) : 0;
        if (!size || *reportLength < 2) return kIOReturnUnsupported;
        if (size + 1 > *reportLength) size = (int) *reportLength - 1;
        report[0] = (uint8_t) reportID;
        memcpy(report + 1, body, size);
        *reportLength = size + 1;
        return kIOReturnSuccess;
    });
    IOHIDUserDeviceRegisterSetReportBlock(d, ^IOReturn(IOHIDReportType type, uint32_t reportID,
                                                       const uint8_t *report, CFIndex reportLength) {
        return kIOReturnSuccess;   /* rumble / light bar: the Vita has neither */
    });
    IOHIDUserDeviceActivate(d);
    return d;
}

static void remove_device(const char *why)
{
    if (!dev) return;
    IOHIDUserDeviceCancel(dev);
    CFRelease(dev);
    dev = NULL;
    logmsg("virtual controller removed (%s)", why);
}

/* ------------------------------------------------------------------ */
/* a real AirVita Pad adapter on USB: let it answer                    */
/* ------------------------------------------------------------------ */

static IOHIDManagerRef hid_mgr;

static int is_adapter(IOHIDDeviceRef d)
{
    CFTypeRef s = IOHIDDeviceGetProperty(d, CFSTR(kIOHIDSerialNumberKey));
    return s && CFGetTypeID(s) == CFStringGetTypeID() &&
           CFStringCompare((CFStringRef) s, CFSTR(ADAPTER_SERIAL), 0) == kCFCompareEqualTo;
}

/* gone: the device being removed (the removal callback comes before the
 * manager drops it from its set), NULL otherwise */
static void recount_adapters(IOHIDDeviceRef gone)
{
    int n = 0;
    CFSetRef set = IOHIDManagerCopyDevices(hid_mgr);
    if (set) {
        CFIndex count = CFSetGetCount(set);
        const void **items = calloc(count ? count : 1, sizeof(void *));
        CFSetGetValues(set, items);
        for (CFIndex i = 0; i < count; i++)
            if (items[i] != gone && is_adapter((IOHIDDeviceRef) items[i])) n++;
        free(items);
        CFRelease(set);
    }
    int present = n > 0;
    dispatch_async(q, ^{
        if (present == adapter_present) return;
        adapter_present = present;
        if (present) {
            logmsg("AirVita Pad adapter plugged into the Mac: it takes over, virtual controller off");
            remove_device("adapter plugged in");
            have_state = 0;
        } else {
            logmsg("no AirVita Pad adapter on the Mac: virtual controller available");
        }
    });
}

static void hid_added(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d)
{
    (void) ctx; (void) r; (void) sender; (void) d;
    recount_adapters(NULL);
}

static void hid_removed(void *ctx, IOReturn r, void *sender, IOHIDDeviceRef d)
{
    (void) ctx; (void) r; (void) sender;
    recount_adapters(d);
}

static void watch_adapters(void)
{
    hid_mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    NSDictionary *match = @{ @kIOHIDVendorIDKey: @0x054C, @kIOHIDProductIDKey: @0x09CC };
    IOHIDManagerSetDeviceMatching(hid_mgr, (__bridge CFDictionaryRef) match);
    IOHIDManagerRegisterDeviceMatchingCallback(hid_mgr, hid_added, NULL);
    IOHIDManagerRegisterDeviceRemovalCallback(hid_mgr, hid_removed, NULL);
    IOHIDManagerScheduleWithRunLoop(hid_mgr, CFRunLoopGetMain(), kCFRunLoopDefaultMode);
    IOHIDManagerOpen(hid_mgr, kIOHIDOptionsTypeNone);
    recount_adapters(NULL);
    /* and every 5 s, in case a notification is missed */
    dispatch_source_t again = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(again, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC), 5 * NSEC_PER_SEC, NSEC_PER_SEC);
    dispatch_source_set_event_handler(again, ^{ recount_adapters(NULL); });
    dispatch_resume(again);   /* libdispatch keeps an active source alive */
}

/* ------------------------------------------------------------------ */
/* network                                                             */
/* ------------------------------------------------------------------ */

static int udp_socket(int port)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(s, (struct sockaddr *) &sa, sizeof(sa)) < 0) {
        logmsg("cannot listen on UDP %d: %s", port, strerror(errno));
        close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
    return s;
}

static void send_text(int s, const struct sockaddr_in *to, const char *text)
{
    sendto(s, text, strlen(text), 0, (const struct sockaddr *) to, sizeof(*to));
}

static void on_discovery(void)
{
    for (;;) {
        char buf[128];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t r = recvfrom(disc_sock, buf, sizeof(buf) - 1, 0, (struct sockaddr *) &from, &flen);
        if (r <= 0) return;
        buf[r] = 0;
        if (r < 7 || memcmp(buf, "AVPAD? ", 7) || adapter_present) continue;
        char reply[200];
        snprintf(reply, sizeof(reply), "AVPAD! 2 %d 1 %s (Mac)\n", DATA_PORT, mac_name);
        /* answer from the data socket: the Vita sends its buttons back to this address */
        send_text(data_sock, &from, reply);
    }
}

static void on_data(void)
{
    for (;;) {
        uint8_t buf[128];
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t r = recvfrom(data_sock, buf, sizeof(buf), 0, (struct sockaddr *) &from, &flen);
        if (r <= 0) return;
        if (adapter_present) continue;
        if (r != sizeof(pad_packet_t) || memcmp(buf, "AVP2", 4)) continue;   /* AVKEY: keys come from tokens.txt */
        pad_packet_t p;
        memcpy(&p, buf, sizeof(p));
        int k = find_vita(p.id);
        if (k < 0) {
            if (packets_unknown++ % 500 == 0) {
                char ip[32];
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                logmsg("packets from a Vita not approved yet (%s): ignored", ip);
            }
            continue;
        }
        if (!avsec_packet_check(known[k], (const uint8_t *) &p)) {
            if (packets_bad++ % 500 == 0) logmsg("packets with a wrong signature: ignored");
            continue;
        }
        if (!avsec_replay_accept(&known_replay[k], p.session, p.seq)) continue;   /* old or replayed */
        uint64_t now = now_ms();
        int other = have_state && memcmp(vita_id, p.id, sizeof(vita_id));
        if (other && now - last_packet_ms < FAILSAFE_MS) continue;   /* another Vita is playing */
        int moved = !have_state || other || vita_addr.sin_addr.s_addr != from.sin_addr.s_addr ||
                    vita_addr.sin_port != from.sin_port;
        {
            state = p;
            last_packet_ms = now;
            vita_addr = from;
            memcpy(vita_id, p.id, sizeof(vita_id));
            packets_ok++;
            if (moved) {
                char ip[32];
                inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
                logmsg("Vita at %s:%d", ip, ntohs(from.sin_port));
            }
            have_state = 1;
        }
        if (!dev) {
            dev = create_device();
            if (!dev) {
                logmsg("macOS refused the virtual controller");
                exit(3);
            }
            device_created_ms = now;
            logmsg("virtual DualShock 4 created");
        }
    }
}

/* every 4 ms, like a real DS4 */
static void tick(void)
{
    if (getppid() == 1) exit(0);   /* airvita-agent is gone */
    uint64_t now = now_ms();
    if (!have_state) return;

    int alive = now - last_packet_ms < FAILSAFE_MS && (state.flags & 1);
    if (dev) {
        uint8_t r[64];
        build_report(r, &state, !alive);
        if (IOHIDUserDeviceHandleReportWithTimeStamp(dev, mach_absolute_time(), r, sizeof(r)) == kIOReturnSuccess)
            reports_sent++;
        else if (reports_failed++ % 1000 == 0)
            logmsg("report refused by macOS");
    }

    if (now - last_status_ms >= 1000 && now - last_packet_ms < 5000) {
        last_status_ms = now;
        send_text(data_sock, &vita_addr, dev ? "AVPAD+ 2 usb=1 paired=1\n" : "AVPAD+ 2 usb=0 paired=1\n");
    }
    if (dev && now - last_packet_ms > IDLE_REMOVE_S * 1000ULL) {
        remove_device("no Vita for a minute");
        have_state = 0;
        logmsg("%llu packets, %llu reports", packets_ok, reports_sent);
    }
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stderr, NULL, _IOLBF, 0);
        if (argc >= 2 && argv[1][0]) snprintf(mac_name, sizeof(mac_name), "%s", argv[1]);
        const char *home = getenv("HOME");
        snprintf(tokens_path, sizeof(tokens_path), "%s/Library/Application Support/AirVita/tokens.txt",
                 home ? home : "");
        q = dispatch_queue_create("airvita.vpad", DISPATCH_QUEUE_SERIAL);

        /* does macOS allow virtual controllers here? (try once, then remove it) */
        IOHIDUserDeviceRef probe = create_device();
        if (!probe) {
            logmsg("macOS refuses virtual controllers (Apple authorization missing): adapter only");
            return 3;
        }
        IOHIDUserDeviceCancel(probe);
        CFRelease(probe);

        data_sock = udp_socket(DATA_PORT);
        disc_sock = udp_socket(DISCOVERY_PORT);
        if (data_sock < 0 || disc_sock < 0) return 4;

        dispatch_source_t ds = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, data_sock, 0, q);
        dispatch_source_set_event_handler(ds, ^{ on_data(); });
        dispatch_resume(ds);
        dispatch_source_t dd = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, disc_sock, 0, q);
        dispatch_source_set_event_handler(dd, ^{ on_discovery(); });
        dispatch_resume(dd);
        dispatch_source_t timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
        dispatch_source_set_timer(timer, DISPATCH_TIME_NOW, 4 * NSEC_PER_MSEC, NSEC_PER_MSEC);
        dispatch_source_set_event_handler(timer, ^{ tick(); });
        dispatch_resume(timer);

        watch_adapters();
        logmsg("virtual controller ready: the Vita can use \"%s (Mac)\" as its AirVita Pad (UDP %d)",
               mac_name, DATA_PORT);
        CFRunLoopRun();
    }
    return 0;
}
