/* The car on the infotainment CAN bus: the ignition lock, the steering
 * wheel's keys and the radio's lines in the instrument cluster (the API
 * and what is established about each frame: include/rnse.h and
 * docs/car-bus.md). */
#include "rnse.h"

#define WHEEL_ID 0x5c3
#define WHEEL_KIND 0x39 /* the only first byte the stock software takes */
#define WHEEL_LOST 500  /* ms without a frame before a held key is let go */
#define REPEAT_FIRST 500
#define REPEAT_NEXT 200

void (*car_other)(u16 id, const u8 *data, int len);
int car_wheel_panel = 1;
u16 car_cluster_id = 0x363;

static int ignition = -1;
static u32 ignition_seen;
static u8 wheel;
static u32 wheel_seen, repeat_at;
static u8 queue[8];
static u32 q_head, q_tail;
static int cluster_on;
static u8 cluster[2][8];
static u32 cluster_due;

static void to_panel(u8 code, int down)
{
    if (!car_wheel_panel)
        return;
    switch (code) {
    case WHEEL_SEEK_UP:
        panel_put_key(KEY_NEXT, down);
        break;
    case WHEEL_SEEK_DOWN:
        panel_put_key(KEY_PREV, down);
        break;
    case WHEEL_VOLUME_UP:
        if (down)
            panel_put_knob(KNOB_VOLUME, 1);
        break;
    case WHEEL_VOLUME_DOWN:
        if (down)
            panel_put_knob(KNOB_VOLUME, -1);
        break;
    default:
        break;
    }
}

static void wheel_set(u8 code)
{
    if (code == wheel)
        return;
    if (wheel)
        to_panel(wheel, 0);
    wheel = code;
    if (!code)
        return;
    if (q_head - q_tail < 8) {
        queue[q_head & 7] = code;
        q_head++;
    }
    repeat_at = millis() + REPEAT_FIRST;
    to_panel(code, 1);
}


/* The lighting from the car's dimming message, 0x635, as the 193's stock
 * software makes it (its six levels of the faceplate's command 0x06,
 * read off the software V575 0350 running on the emulator with the
 * message's first two bytes stepped through, 2026-11-25; the third byte
 * changed nothing).  Byte 0, 6..100, sets levels 0 and 1 (tables below,
 * for every second value) and 3 and 4 as what is left of 5518 and 2480;
 * byte 1, 1..100 (below 6 as 6), sets level 5 and 2 as what is left of
 * 12400, and follows byte 0 when it is itself out of range.  Out of
 * range (0: no lights on): the levels of the day.  Which level is which
 * light is not established. */
static const u16 light_a[48] = {
    165, 209, 253, 297, 342, 386, 460, 535, 610, 684, 759, 834,
    908, 983, 1058, 1132, 1207, 1282, 1356, 1431, 1506, 1580, 1655, 1809,
    1964, 2118, 2273, 2427, 2582, 2736, 2891, 3045, 3200, 3354, 3509, 3663,
    3818, 3972, 4127, 4281, 4436, 4590, 4745, 4899, 5054, 5208, 5363, 5518
};
static const u16 light_b[48] = {
    49, 104, 158, 213, 267, 322, 369, 416, 466, 513, 562, 610,
    657, 706, 753, 803, 850, 897, 947, 994, 1041, 1091, 1140, 1192,
    1247, 1299, 1354, 1408, 1460, 1515, 1567, 1621, 1676, 1728, 1783, 1835,
    1889, 1944, 1996, 2050, 2103, 2157, 2212, 2264, 2318, 2370, 2425, 2480
};
static const u16 light_c[48] = {
    868, 1103, 1351, 1599, 1847, 2083, 2331, 2579, 2827, 3075, 3310, 3558,
    3806, 4054, 4290, 4538, 4786, 5034, 5282, 5518, 5766, 6014, 6262, 6510,
    6745, 6993, 7241, 7489, 7737, 7973, 8221, 8469, 8717, 8952, 9200, 9448,
    9696, 9944, 10180, 10428, 10676, 10924, 11172, 11408, 11656, 11904, 12152, 12400
};

static u16 light_at(const u16 *t, int v)
{
    int i = (v - 6) / 2;
    if (i >= 47)
        return t[47];
    return (u16)(t[i] + (t[i + 1] - t[i]) * ((v - 6) & 1) / 2);
}

void car_lighting_levels(int dim, int keys, u16 level[6])
{
    int ok0 = dim >= 6 && dim <= 100, ok1 = keys >= 1 && keys <= 100;
    u16 a = ok0 ? light_at(light_a, dim) : 3972, b = ok0 ? light_at(light_b, dim) : 1944;
    u16 c = ok1 ? light_at(light_c, keys < 6 ? 6 : keys) : ok0 ? light_at(light_c, dim) : 9944;
    level[0] = a;
    level[1] = b;
    level[2] = (u16)(12400 - c);
    level[3] = (u16)(5518 - a);
    level[4] = (u16)(2480 - b);
    level[5] = c;
}

int car_lighting;
static u8 light_was[2] = { 0xff, 0xff };

int car_frame(u16 id, const u8 *data, int len)
{
    if (id == 0x635 && len >= 2 && car_lighting && screen_width != 400) {
        /* (Not kept from car_other: a program may want it too.) */
        if (data[0] != light_was[0] || data[1] != light_was[1]) {
            u16 level[6];
            light_was[0] = data[0];
            light_was[1] = data[1];
            car_lighting_levels(data[0], data[1], level);
            panel_lighting(level);
        }
        return 0;
    }
    if ((id == 0x271 || id == 0x2c3) && len >= 1) {
        ignition = data[0] & (CAR_KEY_IN | CAR_IGNITION);
        ignition_seen = millis();
        return 1;
    }
    if (id == WHEEL_ID && len >= 2) {
        wheel_seen = millis();
        wheel_set(data[0] == WHEEL_KIND ? data[1] : 0);
        return 1;
    }
    return 0;
}

static void send_cluster(void)
{
    /* Short waits: a cluster that is not there must not hold the
     * program up. */
    can_send_for(car_cluster_id, cluster[0], 8, 5000);
    can_send_for((u16)(car_cluster_id + 2), cluster[1], 8, 5000);
}

void car_poll(void)
{
    u16 id;
    u8 data[8];
    int len;
    u32 now;
    while ((len = can_receive(&id, data)) >= 0)
        if (!car_frame(id, data, len) && car_other)
            car_other(id, data, len);
    now = millis();
    if (wheel && now - wheel_seen > WHEEL_LOST)
        wheel_set(0);
    if (car_wheel_panel && (wheel == WHEEL_VOLUME_UP || wheel == WHEEL_VOLUME_DOWN) && (s32)(now - repeat_at) >= 0) {
        repeat_at = now + REPEAT_NEXT;
        panel_put_knob(KNOB_VOLUME, wheel == WHEEL_VOLUME_UP ? 1 : -1);
    }
    if (cluster_on && car_ignition() >= 0 && (s32)(now - cluster_due) >= 0) {
        cluster_due = now + 1000;
        send_cluster();
    }
}

void car_init(void)
{
    /* (can_attach: on the 193 can_init left a unit's bus silent.) */
    can_attach();
    ignition = -1;
    light_was[0] = light_was[1] = 0xff;
    wheel = 0;
    q_head = q_tail = 0;
    panel_service_hook = car_poll;
}

int car_wheel(void)
{
    return wheel;
}

int car_wheel_next(void)
{
    u8 code;
    if (q_tail == q_head)
        return 0;
    code = queue[q_tail & 7];
    q_tail++;
    return code;
}

int car_ignition(void)
{
    if (ignition < 0 || millis() - ignition_seen > 1000)
        return -1;
    return ignition;
}

void car_cluster_text(const char *line1, const char *line2)
{
    const char *line[2];
    int i, j;
    if (!line1 && !line2) {
        cluster_on = 0;
        return;
    }
    line[0] = line1 ? line1 : "";
    line[1] = line2 ? line2 : "";
    for (i = 0; i < 2; i++) {
        for (j = 0; j < 8 && line[i][j]; j++)
            cluster[i][j] = (u8)line[i][j];
        for (; j < 8; j++)
            cluster[i][j] = ' ';
    }
    cluster_on = 1;
    cluster_due = millis(); /* at once */
}
