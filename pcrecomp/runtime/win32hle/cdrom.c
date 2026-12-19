/*
 * cdrom.c - a CD in the drive: a disc folder (tools/macport/disc.py) mounted
 * as a drive letter that reports itself as a CD-ROM, and its audio tracks.
 *
 * The folder has files/ (the data track's files, with any copy-protection
 * decoys rebuilt), the image (.cue and .bin) and disc.json (the label, the
 * serial number Windows would report, the table of contents). Mounted:
 *
 *   - the letter maps to files/; GetDriveTypeA says DRIVE_CDROM,
 *     GetVolumeInformationA gives the disc's label and serial and "CDFS", and
 *     GetLogicalDrives lists it (kernel32_ext.c, kernel32_crt.c ask here);
 *   - the audio tracks play from the image through runtime/cdda, mixed into
 *     win32hle's sound (dsound.c's host streams) by a thread of their own. The
 *     calls a game makes for them (Miles' AIL_redbook_*, MCI's cdaudio) are
 *     answered on hle_cd_*.
 *
 * Positions are milliseconds from sector 0 (00:02:00), as a track's start and
 * end come back from hle_cd_track_ms: a game asks for a track's range and
 * plays it, so the scale only has to agree with itself.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "win32hle.h"
#include "../cdda/cdda.h"

static char g_letter;                       /* 0: no CD */
static char g_label[64] = "CDROM";
static uint32_t g_serial = 0x12345678u;
static int g_audio;                         /* cdda has a disc with audio */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_stream = -1;
static float g_volume = 1.0f;

/* A string or number at the top level of a small JSON file: enough for disc.json. */
static int json_get(const char *json, const char *key, char *out, size_t n) {
    char pat[80];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return 0;
    p = strchr(p + strlen(pat), ':');
    if (!p) return 0;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    size_t k = 0;
    if (*p == '"') {
        for (p++; *p && *p != '"' && k + 1 < n; p++) {
            if (*p == '\\' && p[1] == 'u' && p[2] && p[3] && p[4] && p[5]) {   /* \uXXXX: ASCII kept, a NUL ends it */
                char hex[5] = { p[2], p[3], p[4], p[5], 0 };
                unsigned c = (unsigned)strtoul(hex, NULL, 16);
                p += 5;
                if (!c) break;
                out[k++] = c < 0x80 ? (char)c : '?';
                continue;
            }
            if (*p == '\\' && p[1]) p++;
            out[k++] = *p;
        }
    } else {
        while (*p && *p != ',' && *p != '}' && *p != '\n' && k + 1 < n) out[k++] = *p++;
    }
    out[k] = 0;
    return 1;
}

static void *feeder(void *arg) {
    (void)arg;
    enum { CHUNK = 1024, AHEAD = 4410 };     /* keep 100 ms queued */
    static int16_t buf[CHUNK * 2];
    for (;;) {
        pthread_mutex_lock(&g_lock);
        int playing = cdda_playing(), queued = g_stream >= 0 ? hle_audio_stream_queued(g_stream) : AHEAD;
        if (playing && queued < AHEAD) {
            memset(buf, 0, sizeof buf);
            cdda_mix(buf, CHUNK, 44100);
            pthread_mutex_unlock(&g_lock);
            hle_audio_stream_push(g_stream, buf, CHUNK);
            continue;
        }
        pthread_mutex_unlock(&g_lock);
        struct timespec t = { 0, 10 * 1000000L };
        nanosleep(&t, NULL);
    }
    return NULL;
}

int hle_cdrom_mount(char letter, const char *disc_dir) {
    char path[1200], json[1 << 16];
    snprintf(path, sizeof path, "%s/disc.json", disc_dir);
    FILE *f = fopen(path, "r");
    if (!f) { fprintf(stderr, "[cdrom] %s: not there (make the folder with tools/macport/disc.py)\n", path); return 0; }
    size_t n = fread(json, 1, sizeof json - 1, f);
    fclose(f);
    json[n] = 0;
    char v[1024], files[1024] = "files";
    if (json_get(json, "label", v, sizeof v)) {
        size_t k = strlen(v);
        while (k && v[k - 1] == ' ') v[--k] = 0;
        snprintf(g_label, sizeof g_label, "%s", v);
    }
    if (json_get(json, "serial", v, sizeof v)) g_serial = (uint32_t)strtoul(v, NULL, 16);
    json_get(json, "files", files, sizeof files);
    snprintf(path, sizeof path, "%s/%s", disc_dir, files);
    hle_set_drive(letter, path);
    g_letter = (char)(letter & ~0x20);
    if (json_get(json, "cue", v, sizeof v)) {
        snprintf(path, sizeof path, "%s/%s", disc_dir, v);
        pthread_mutex_lock(&g_lock);
        g_audio = cdda_open(path);
        pthread_mutex_unlock(&g_lock);
    }
    int audio_tracks = 0;
    for (int t = 1; g_audio && t <= cdda_tracks(); t++) audio_tracks += cdda_track_audio(t);
    fprintf(stderr, "[cdrom] %c: is the CD \"%s\" (serial %04X-%04X), %d tracks, %d of them audio\n", g_letter, g_label,
            g_serial >> 16, g_serial & 0xFFFF, g_audio ? cdda_tracks() : 0, audio_tracks);
    if (g_audio) {
        pthread_t t;
        pthread_create(&t, NULL, feeder, NULL);
        pthread_detach(t);
    }
    return 1;
}

int hle_cdrom_is(char letter) { return g_letter && (letter & ~0x20) == g_letter; }
char hle_cdrom_letter(void) { return g_letter; }
const char *hle_cdrom_label(void) { return g_label; }
uint32_t hle_cdrom_serial(void) { return g_serial; }

/* ---- the audio tracks ---- */

int hle_cd_tracks(void) { return g_audio ? cdda_tracks() : 0; }
int hle_cd_track_audio(int t) { return g_audio && cdda_track_audio(t); }
int hle_cd_track_ms(int t, uint32_t *start_ms, uint32_t *end_ms) {
    if (!g_audio || t < 1 || t > cdda_tracks()) return 0;
    uint32_t a = cdda_track_start(t), b = cdda_track_start(t + 1);
    if (start_ms) *start_ms = (uint32_t)((uint64_t)a * 1000 / 75);
    if (end_ms) *end_ms = (uint32_t)((uint64_t)b * 1000 / 75);
    return 1;
}
void hle_cd_play_ms(uint32_t from_ms, uint32_t to_ms) {
    if (!g_audio) return;
    uint32_t a = (uint32_t)((uint64_t)from_ms * 75 / 1000), b = (uint32_t)((uint64_t)to_ms * 75 / 1000);
    pthread_mutex_lock(&g_lock);
    if (g_stream < 0) {
        g_stream = hle_audio_stream_open(44100, 2);
        if (g_stream >= 0) hle_audio_stream_gain(g_stream, g_volume);
    }
    cdda_play(a, b > a ? b - a : 0);
    pthread_mutex_unlock(&g_lock);
    fprintf(stderr, "[cdrom] play track %d, %u-%u ms\n", cdda_track_of(a), from_ms, to_ms);
}
void hle_cd_stop(void) {
    if (!g_audio) return;
    pthread_mutex_lock(&g_lock);
    if (cdda_playing()) cdda_stop();                     /* cdda's first stop pauses: the play is over */
    pthread_mutex_unlock(&g_lock);
}
void hle_cd_resume(void) {
    if (!g_audio) return;
    pthread_mutex_lock(&g_lock);
    cdda_resume();
    pthread_mutex_unlock(&g_lock);
}
int hle_cd_playing(void) { return g_audio && cdda_playing(); }
uint32_t hle_cd_position_ms(void) { return g_audio ? (uint32_t)((uint64_t)cdda_pos() * 1000 / 75) : 0; }
void hle_cd_volume(float gain) {
    g_volume = gain;
    if (g_stream >= 0) hle_audio_stream_gain(g_stream, gain);
}
