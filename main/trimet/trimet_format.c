#include "trimet_format.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define PAST_GRACE_MS 30000

static const struct {
    const char *name;
    uint32_t    color;
} MAX_LINE_COLORS[] = {
    { "Blue",   0x084C8D },
    { "Green",  0x008852 },
    { "Orange", 0xD05F27 },
    { "Red",    0xD81526 },
    { "Yellow", 0xFFC52F },
};

static void copy_n(char *dst, size_t dst_len, const char *src, size_t n)
{
    if (dst_len == 0) {
        return;
    }
    if (n >= dst_len) {
        n = dst_len - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* Case-insensitive search for needle in haystack. */
static const char *find_ci(const char *haystack, const char *needle)
{
    size_t n = strlen(needle);
    for (; *haystack; haystack++) {
        if (strncasecmp(haystack, needle, n) == 0) {
            return haystack;
        }
    }
    return NULL;
}

static int ends_with(const char *s, size_t len, const char *suffix)
{
    size_t n = strlen(suffix);
    return len >= n && strncmp(s + len - n, suffix, n) == 0;
}

void trimet_split_sign(const trimet_arrival_t *a,
                       char *badge, size_t badge_len,
                       char *dest, size_t dest_len)
{
    const char *sign = a->short_sign[0] ? a->short_sign : a->full_sign;
    const char *to;
    const char *line = sign;
    size_t line_len;

    to = find_ci(sign, " to ");
    if (!to) {
        snprintf(badge, badge_len, "%u", a->route);
        copy_n(dest, dest_len, sign, strlen(sign));
        return;
    }

    if (strncmp(line, "Portland Streetcar ", 19) == 0) {
        line += 19;
    }
    if (strncmp(line, "MAX ", 4) == 0) {
        line += 4;
    }
    line_len = (size_t)(to - line);
    if (ends_with(line, line_len, " Line")) {
        line_len -= 5;
    } else if (ends_with(line, line_len, " Loop")) {
        line_len -= 5;
    }

    if (line_len == 0) {
        snprintf(badge, badge_len, "%u", a->route);
    } else {
        copy_n(badge, badge_len, line, line_len);
    }
    copy_n(dest, dest_len, to + 4, strlen(to + 4));
}

uint32_t trimet_badge_color(const trimet_arrival_t *a, const char *badge)
{
    if (a->mode == TRIMET_MODE_LIGHT_RAIL) {
        for (size_t i = 0; i < sizeof(MAX_LINE_COLORS) / sizeof(MAX_LINE_COLORS[0]); i++) {
            if (strcmp(badge, MAX_LINE_COLORS[i].name) == 0) {
                return MAX_LINE_COLORS[i].color;
            }
        }
    }
    return a->route_color;
}

int trimet_color_is_light(uint32_t rgb)
{
    unsigned r = (rgb >> 16) & 0xFF, g = (rgb >> 8) & 0xFF, b = rgb & 0xFF;
    /* Rec. 601 luma; threshold picks black text for yellow, white for the rest. */
    return (299 * r + 587 * g + 114 * b) / 1000 > 160;
}

int trimet_parse_id_list(const char *csv, uint32_t *ids, int max)
{
    int n = 0;

    while (csv && *csv && n < max) {
        char *end;
        unsigned long v;

        while (*csv == ',' || isspace((unsigned char)*csv)) {
            csv++;
        }
        if (!*csv) {
            break;
        }
        v = strtoul(csv, &end, 10);
        if (end == csv) {
            /* Not a number: skip to the next comma. */
            while (*csv && *csv != ',') {
                csv++;
            }
            continue;
        }
        if (v > 0) {
            ids[n++] = (uint32_t)v;
        }
        csv = end;
    }
    return n;
}

int trimet_select(const trimet_arrivals_t *all, uint32_t loc_id, trimet_mode_t mode,
                  int64_t now_ms, int max_minutes,
                  const trimet_arrival_t **out, int max)
{
    int n = 0;
    int64_t latest = now_ms + (int64_t)max_minutes * 60000;

    /* all->arrivals is sorted soonest first. */
    for (int i = 0; i < all->arrival_count && n < max; i++) {
        const trimet_arrival_t *a = &all->arrivals[i];
        if (a->loc_id != loc_id || a->mode != mode) {
            continue;
        }
        if (a->time_ms < now_ms - PAST_GRACE_MS || a->time_ms > latest) {
            continue;
        }
        out[n++] = a;
    }
    return n;
}

void trimet_format_eta(const trimet_arrival_t *a, int64_t now_ms, char *buf, size_t len)
{
    int64_t mins;

    if (a->status == TRIMET_STATUS_CANCELED) {
        snprintf(buf, len, "Canceled");
        return;
    }
    mins = (a->time_ms - now_ms) / 60000;
    if (mins < 1) {
        snprintf(buf, len, "Due");
    } else {
        snprintf(buf, len, "%" PRId64 " min", mins);
    }
}

void trimet_format_stop_name(const trimet_arrivals_t *all, uint32_t loc_id, char *buf, size_t len)
{
    const trimet_location_t *loc = trimet_find_location(all, loc_id);
    size_t n;

    if (!loc || !loc->desc[0]) {
        snprintf(buf, len, "Stop %" PRIu32, loc_id);
        return;
    }
    n = strlen(loc->desc);
    if (ends_with(loc->desc, n, " MAX Stn")) {
        n -= 8;
    } else if (ends_with(loc->desc, n, " MAX Station")) {
        n -= 12;
    }
    copy_n(buf, len, loc->desc, n);
}

bool trimet_time_in_window(int now_min, int start_min, int end_min)
{
    if (start_min == end_min) {
        return false;
    }
    if (start_min < end_min) {
        return now_min >= start_min && now_min < end_min;
    }
    return now_min >= start_min || now_min < end_min;   /* wraps past midnight */
}

/* Days since 1970-01-01 in the proleptic Gregorian calendar (Howard
 * Hinnant's days_from_civil). */
static long days_from_civil(int y, int m, int d)
{
    long era, yoe, doy;

    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

int trimet_days_between(int from_y, int from_m, int from_d, int to_y, int to_m, int to_d)
{
    return (int)(days_from_civil(to_y, to_m, to_d) - days_from_civil(from_y, from_m, from_d));
}

/* "v1.2.3" -> 1.2.3 packed into one comparable number; 0 if not a version. */
static uint32_t version_key(const char *v)
{
    uint32_t key = 0;

    if (*v != 'v' && *v != 'V') {
        return 0;
    }
    v++;
    for (int part = 0; part < 3; part++) {
        char *end;
        unsigned long n;

        if (!isdigit((unsigned char)*v)) {
            return 0;
        }
        n = strtoul(v, &end, 10);
        if (n > 1023 || (part < 2 ? *end != '.' : (*end != '\0' && *end != '-'))) {
            return 0;
        }
        key = key << 10 | (uint32_t)n;
        v = end + (part < 2);
    }
    return key;
}

bool trimet_version_valid(const char *v)
{
    return version_key(v) != 0;
}

bool trimet_version_is_newer(const char *latest, const char *running)
{
    return version_key(latest) > version_key(running);
}

void trimet_format_time_of_day(int minutes, char *buf, size_t len)
{
    int h = (minutes / 60) % 24, m = minutes % 60;
    int h12 = h % 12 == 0 ? 12 : h % 12;

    snprintf(buf, len, "%d:%02d %s", h12, m, h < 12 ? "AM" : "PM");
}
