#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pico/stdlib.h"
#include "tusb.h"

#include "serial_link.h"

// Reads/writes the CDC interface directly via TinyUSB (tud_cdc_*)
// instead of the Pico SDK's stdio_usb redirection (getchar_timeout_us(),
// printf()) this file used before adding the MSC (mass storage)
// interface -- pico_enable_stdio_usb() vendors its own fixed CDC-only
// USB descriptor set that can't coexist with a second class, so this
// project hand-rolls composite descriptors instead (see usb/usb_descriptors.c),
// same as the sibling cyberdeck project already does for its own CDC+HID
// composite device.

#define LINE_MAX 160
static char s_line[LINE_MAX];
static size_t s_line_len = 0;
static bool s_line_overflowed = false; // true while discarding the remainder of an over-long line
static bool s_restart_requested = false;

static const char *s_btn_code[] = {
    [SL_BTN_CPU]         = "CPU",
    [SL_BTN_RAM]         = "RAM",
    [SL_BTN_DISK]        = "DISK",
    [SL_BTN_DISKIO]      = "DISKIO",
    [SL_BTN_NET]         = "NET",
    [SL_BTN_ENERGY]      = "ENERGY",
    [SL_BTN_MEMPRESSURE] = "MEMPRESSURE",
};

// Splits `line` in place on '|', writing up to `max_fields` start
// pointers into `fields` (each '|' becomes the '\0' terminating the
// field before it). Same trick strtok uses, without strtok's global
// state -- there's nothing reentrant about it here since s_line is a
// single reused buffer, but avoiding strtok keeps this file's only
// static mutable string state in one obvious place.
static int split_fields(char *line, char *fields[], int max_fields)
{
    int n = 0;
    char *p = line;
    fields[n++] = p;
    while (*p && n < max_fields) {
        if (*p == '|') {
            *p = '\0';
            fields[n++] = p + 1;
        }
        p++;
    }
    return n;
}

static void copy_field(char *dst, size_t dst_size, const char *src)
{
    snprintf(dst, dst_size, "%s", src);
}

// Parses one complete line (already stripped of its trailing newline).
// Expected grammar, all fields pre-formatted strings from the Mac
// companion (see activity_bridge.py's build_line()):
//   S|<cpu>|<ram>|<disk>|<dread>|<dwrite>|<nread>|<nwrite>|<app>|<energy>|<mempressure>|<alertbits>
// Anything else -- wrong tag, wrong field count, or line noise seen
// before the Mac daemon attaches -- is silently dropped. There's no ack
// channel, so a bad line just means the dashboard keeps showing its
// last-known-good values until the next valid one arrives.
static bool parse_line(char *line, sys_stats_t *out)
{
    // "R|RESTART" -- manual trigger for the PMIC hardware restart, see
    // serial_link_take_restart_request(). Checked before the stats-line
    // grammar below since it's a different message type entirely.
    if (strcmp(line, "R|RESTART") == 0) {
        s_restart_requested = true;
        return false; // not a stats update -- nothing to write to *out
    }
    if (line[0] != 'S' || line[1] != '|') {
        return false;
    }
    char *fields[11];
    if (split_fields(line + 2, fields, 11) != 11) {
        return false;
    }
    // split_fields() stops splitting once it has produced 11 fields, so
    // any '|' beyond the 11th is left as a literal character inside
    // fields[10] instead of being reported -- without this check, a line
    // with MORE than 11 fields (e.g. two lines spliced together after a
    // buffer-overflow resync) would still pass the count check above.
    if (strchr(fields[10], '|') != NULL) {
        return false;
    }
    copy_field(out->cpu_pct,      sizeof(out->cpu_pct),      fields[0]);
    copy_field(out->ram_pct,      sizeof(out->ram_pct),      fields[1]);
    copy_field(out->disk_pct,     sizeof(out->disk_pct),     fields[2]);
    copy_field(out->disk_read,    sizeof(out->disk_read),    fields[3]);
    copy_field(out->disk_write,   sizeof(out->disk_write),   fields[4]);
    copy_field(out->net_read,     sizeof(out->net_read),     fields[5]);
    copy_field(out->net_write,    sizeof(out->net_write),    fields[6]);
    copy_field(out->energy_app,   sizeof(out->energy_app),   fields[7]);
    copy_field(out->energy_val,   sizeof(out->energy_val),   fields[8]);
    copy_field(out->mem_pressure, sizeof(out->mem_pressure), fields[9]);
    out->alert_bits = (uint8_t)strtoul(fields[10], NULL, 10);
    return true;
}

void serial_link_init(void)
{
    s_line_len = 0;
    s_line_overflowed = false;
    s_restart_requested = false;
}

bool serial_link_take_restart_request(void)
{
    bool requested = s_restart_requested;
    s_restart_requested = false;
    return requested;
}

bool serial_link_poll(sys_stats_t *out)
{
    bool got_update = false;
    // Batched into a chunk buffer rather than one tud_cdc_read() call per
    // byte -- this runs every iteration of main.c's superloop whether or
    // not data is even pending, so the per-call FIFO overhead of a
    // byte-at-a-time read adds up on the single hottest path in the
    // firmware. The line-framing logic below is still strictly
    // character-by-character; only the read granularity changed.
    uint8_t chunk[64];
    uint32_t chunk_len;
    while ((chunk_len = tud_cdc_read(chunk, sizeof(chunk))) > 0) {
        for (uint32_t ci = 0; ci < chunk_len; ci++) {
            uint8_t c = chunk[ci];
            if (c == '\r') {
                continue;
            }
            if (c == '\n') {
                // An over-long line's remainder is discarded entirely, not
                // parsed as if it were a fresh line -- otherwise the tail
                // end of a corrupted/over-long line could start with "S|"
                // and enough '|' characters to pass parse_line()'s checks,
                // splicing together fragments of two unrelated messages.
                if (s_line_overflowed) {
                    s_line_overflowed = false;
                } else if (s_line_len > 0) {
                    s_line[s_line_len] = '\0';
                    if (parse_line(s_line, out)) {
                        got_update = true;
                    }
                }
                s_line_len = 0;
                continue;
            }
            if (s_line_len < LINE_MAX - 1) {
                s_line[s_line_len++] = (char)c;
            } else {
                // Line too long -- discard everything already buffered AND
                // everything up to the next newline, rather than letting
                // the overflow point become a false line boundary.
                s_line_len = 0;
                s_line_overflowed = true;
            }
        }
    }
    return got_update;
}

void serial_link_send_button(sl_button_t btn)
{
    if (!tud_cdc_connected()) {
        return;
    }
    char buf[32];
    int len = snprintf(buf, sizeof(buf), "B|%s\n", s_btn_code[btn]);
    if (len <= 0) {
        return;
    }
    // tud_cdc_write() can queue fewer bytes than requested if the TX FIFO
    // is nearly full, silently truncating this frame (dropping its
    // trailing '\n') with no boundary before the next message -- checking
    // available room first means a press is cleanly skipped under FIFO
    // pressure instead of corrupting the stream for this and the next send.
    if (tud_cdc_write_available() < (uint32_t)len) {
        return;
    }
    tud_cdc_write(buf, (uint32_t)len);
    tud_cdc_write_flush();
}
