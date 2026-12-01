#define _POSIX_C_SOURCE 200809L

#include "core.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include <gtk/gtk.h>
#include <gst/gst.h>
#include <gst/pbutils/pbutils.h>

/* ── Audio extensions (sorted ASCII lowercase for bsearch) ──────────────── */

static const char *const AUDIO_EXTS[] = {
    "aac", "aif", "aiff", "alac", "ape", "flac", "m4a", "mka", "mp3",
    "mpc", "oga", "ogg",  "opus", "wav", "webm", "wma", "wv",
};

static int cmp_str_ptr(const void *a, const void *b) {
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    return strcmp(sa, sb);
}

bool sur_is_audio_path(const char *path) {
    if (!path) return false;
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash) || !dot[1]) return false;
    char ext[16];
    size_t i = 0;
    for (const char *p = dot + 1; *p && i < sizeof(ext) - 1; p++, i++)
        ext[i] = (char)g_ascii_tolower(*p);
    if (dot[1 + i] != '\0') return false;
    ext[i] = '\0';
    const char *key = ext;
    return bsearch(&key, AUDIO_EXTS, G_N_ELEMENTS(AUDIO_EXTS), sizeof(char *), cmp_str_ptr) != NULL;
}

int sur_natural_cmp(const char *a, const char *b) {
    while (*a && *b) {
        if (g_ascii_isdigit(*a) && g_ascii_isdigit(*b)) {
            const char *as = a, *bs = b;
            while (g_ascii_isdigit(*a)) a++;
            while (g_ascii_isdigit(*b)) b++;
            const char *at = as, *bt = bs;
            while (at < a && *at == '0') at++;
            while (bt < b && *bt == '0') bt++;
            size_t al = (size_t)(a - at), bl = (size_t)(b - bt);
            if (al != bl) return al < bl ? -1 : 1;
            int c = memcmp(at, bt, al);
            if (c != 0) return c < 0 ? -1 : 1;
            size_t araw = (size_t)(a - as), braw = (size_t)(b - bs);
            if (araw != braw) return araw < braw ? -1 : 1;
        } else {
            int ca = g_ascii_tolower(*a++);
            int cb = g_ascii_tolower(*b++);
            if (ca != cb) return ca < cb ? -1 : 1;
        }
    }
    return (*a ? 1 : 0) - (*b ? 1 : 0);
}

static int cmp_path_natural(const void *a, const void *b) {
    const char *pa = *(const char *const *)a;
    const char *pb = *(const char *const *)b;
    const char *na = strrchr(pa, '/');
    const char *nb = strrchr(pb, '/');
    int r = sur_natural_cmp(na ? na + 1 : pa, nb ? nb + 1 : pb);
    return r != 0 ? r : strcmp(pa, pb);
}

char *sur_title_from_path(const char *path) {
    char *base = g_path_get_basename(path);
    char *dot = strrchr(base, '.');
    if (dot && dot != base) *dot = '\0';
    for (char *p = base; *p; p++) {
        if (*p == '_') *p = ' ';
    }
    g_strstrip(base);
    if (!base[0]) {
        g_free(base);
        return g_strdup("Unknown Track");
    }
    return base;
}

char *sur_codec_from_path(const char *path) {
    const char *dot = strrchr(path, '.');
    const char *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash) || !dot[1]) return NULL;
    return g_ascii_strup(dot + 1, -1);
}

const char *sur_short_codec_name(const char *raw) {
    if (!raw) return NULL;
    char *lo = g_ascii_strdown(raw, -1);
    const char *res = NULL;
    if (strstr(lo, "flac")) res = "FLAC";
    else if (strstr(lo, "opus")) res = "OPUS";
    else if (strstr(lo, "vorbis")) res = "OGG";
    else if (strstr(lo, "mp3") || strstr(lo, "mpeg-1 layer 3")) res = "MP3";
    else if (strstr(lo, "aac") || strstr(lo, "mpeg-4") || strstr(lo, "mp4a")) res = "M4A";
    else if (strstr(lo, "alac")) res = "ALAC";
    else if (strstr(lo, "pcm") || strstr(lo, "wav")) res = "WAV";
    g_free(lo);
    return res;
}

void sur_format_time(int64_t total_secs, char *buf, size_t len) {
    if (total_secs < 0) total_secs = 0;
    int64_t h = total_secs / 3600;
    int64_t m = (total_secs / 60) % 60;
    int64_t s = total_secs % 60;
    if (h > 0) snprintf(buf, len, "%lld:%02lld:%02lld", (long long)h, (long long)m, (long long)s);
    else snprintf(buf, len, "%lld:%02lld", (long long)m, (long long)s);
}

bool sur_looks_like_url(const char *s) {
    if (!s) return false;
    while (*s && g_ascii_isspace(*s)) s++;
    return g_str_has_prefix(s, "http://") || g_str_has_prefix(s, "https://");
}

static char *folder_label(const char *path) {
    char *dir = g_path_get_dirname(path);
    const char *home = g_get_home_dir();
    if (home && strcmp(dir, home) == 0) {
        g_free(dir);
        return g_strdup("Home");
    }
    char *base = g_path_get_basename(dir);
    g_free(dir);
    return base;
}

/* ── Folder scanning ────────────────────────────────────────────────────── */

GPtrArray *sur_scan_dir(const char *dir, GCancellable *cancel) {
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(dir, 0, NULL);
    if (!d) return paths;
    const char *name;
    while ((name = g_dir_read_name(d)) != NULL) {
        if (cancel && g_cancellable_is_cancelled(cancel)) break;
        if (!sur_is_audio_path(name)) continue;
        char *full = g_build_filename(dir, name, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_REGULAR))
            g_ptr_array_add(paths, full);
        else
            g_free(full);
    }
    g_dir_close(d);
    g_ptr_array_sort(paths, cmp_path_natural);
    return paths;
}

GPtrArray *sur_expand_selection(GFile **files, int n_files, GCancellable *cancel, int *out_start) {
    if (out_start) *out_start = 0;
    GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
    if (n_files == 1) {
        char *p = g_file_get_path(files[0]);
        if (!p) return paths;
        if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
            g_ptr_array_unref(paths);
            paths = sur_scan_dir(p, cancel);
            g_free(p);
            return paths;
        }
        char *dir = g_path_get_dirname(p);
        g_ptr_array_unref(paths);
        paths = sur_scan_dir(dir, cancel);
        g_free(dir);
        bool found = false;
        for (guint i = 0; i < paths->len; i++) {
            if (strcmp(g_ptr_array_index(paths, i), p) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            g_ptr_array_add(paths, g_strdup(p));
            g_ptr_array_sort(paths, cmp_path_natural);
        }
        for (guint i = 0; i < paths->len; i++) {
            if (strcmp(g_ptr_array_index(paths, i), p) == 0) {
                if (out_start) *out_start = (int)i;
                break;
            }
        }
        g_free(p);
        return paths;
    }

    for (int i = 0; i < n_files; i++) {
        if (cancel && g_cancellable_is_cancelled(cancel)) break;
        char *p = g_file_get_path(files[i]);
        if (!p) continue;
        if (g_file_test(p, G_FILE_TEST_IS_DIR)) {
            GPtrArray *sub = sur_scan_dir(p, cancel);
            for (guint j = 0; j < sub->len; j++)
                g_ptr_array_add(paths, g_strdup(g_ptr_array_index(sub, j)));
            g_ptr_array_unref(sub);
            g_free(p);
        } else if (g_file_test(p, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_add(paths, p);
        } else {
            g_free(p);
        }
    }
    g_ptr_array_sort(paths, cmp_path_natural);
    /* Deduplicate sorted array */
    for (guint i = 1; i < paths->len; ) {
        if (strcmp(g_ptr_array_index(paths, i - 1), g_ptr_array_index(paths, i)) == 0)
            g_ptr_array_remove_index(paths, i);
        else
            i++;
    }
    return paths;
}

typedef struct {
    char *path;
    time_t mtime;
} TimedPath;

static int cmp_timed_desc(const void *a, const void *b) {
    const TimedPath *ta = a, *tb = b;
    if (ta->mtime != tb->mtime) return ta->mtime > tb->mtime ? -1 : 1;
    return cmp_path_natural(&ta->path, &tb->path);
}

GPtrArray *sur_downloaded_list(void) {
    char *dir = sur_download_dir();
    GPtrArray *raw = sur_scan_dir(dir, NULL);
    g_free(dir);
    if (raw->len <= 1) return raw;

    TimedPath *arr = g_new(TimedPath, raw->len);
    for (guint i = 0; i < raw->len; i++) {
        const char *p = g_ptr_array_index(raw, i);
        struct stat st;
        arr[i].path = g_strdup(p);
        arr[i].mtime = (stat(p, &st) == 0) ? st.st_mtime : 0;
    }
    guint n = raw->len;
    g_ptr_array_unref(raw);
    qsort(arr, n, sizeof(TimedPath), cmp_timed_desc);

    GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
    for (guint i = 0; i < n; i++) g_ptr_array_add(out, arr[i].path);
    g_free(arr);
    return out;
}

/* ── Track & Queue ──────────────────────────────────────────────────────── */

SurTrack *sur_track_new_local(const char *path) {
    SurTrack *t = g_new0(SurTrack, 1);
    t->is_online = false;
    t->path_or_url = g_strdup(path);
    char *ddir = sur_download_dir();
    t->is_downloaded = (ddir && path && g_str_has_prefix(path, ddir));
    g_free(ddir);
    t->title = sur_title_from_path(path);
    t->codec = sur_codec_from_path(path);
    t->duration_secs = -1;
    return t;
}

SurTrack *sur_track_new_online(const char *url, const char *title, const char *artist,
                               int64_t duration_secs, const char *thumbnail) {
    SurTrack *t = g_new0(SurTrack, 1);
    t->is_online = true;
    t->is_downloaded = false;
    t->path_or_url = g_strdup(url);
    t->page_url = g_strdup(url);
    t->title = g_strdup(title && title[0] ? title : "Online Track");
    t->artist = (artist && artist[0]) ? g_strdup(artist) : NULL;
    t->thumbnail = (thumbnail && thumbnail[0]) ? g_strdup(thumbnail) : NULL;
    t->codec = g_strdup("STREAM");
    t->duration_secs = duration_secs;
    return t;
}

SurTrack *sur_track_copy(const SurTrack *src) {
    if (!src) return NULL;
    SurTrack *t = g_new0(SurTrack, 1);
    t->is_online = src->is_online;
    t->is_downloaded = src->is_downloaded;
    t->path_or_url = g_strdup(src->path_or_url);
    t->page_url = g_strdup(src->page_url);
    t->thumbnail = g_strdup(src->thumbnail);
    t->title = g_strdup(src->title);
    t->artist = g_strdup(src->artist);
    t->album = g_strdup(src->album);
    t->codec = g_strdup(src->codec);
    t->duration_secs = src->duration_secs;
    return t;
}

void sur_track_free(SurTrack *t) {
    if (!t) return;
    g_free(t->path_or_url);
    g_free(t->page_url);
    g_free(t->thumbnail);
    g_free(t->title);
    g_free(t->artist);
    g_free(t->album);
    g_free(t->codec);
    g_free(t);
}

char *sur_track_subtitle(const SurTrack *t) {
    if (!t) return g_strdup("");
    bool has_a = t->artist && t->artist[0];
    bool has_b = t->album && t->album[0];
    /* Avoid redundant "Artist — Title" when album tag matches track title */
    if (has_b && t->title && g_ascii_strcasecmp(t->album, t->title) == 0) has_b = false;
    if (has_a && has_b) return g_strdup_printf("%s · %s", t->artist, t->album);
    if (has_a) return g_strdup(t->artist);
    if (has_b) return g_strdup(t->album);
    return t->is_online ? g_strdup("Online Stream") : folder_label(t->path_or_url);
}

static uint64_t rng_next(SurQueue *q) {
    uint64_t x = q->rng ? q->rng : 1;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    q->rng = x;
    return x * 0x2545f4914f6cdd1dULL;
}

static void rebuild_shuffled(SurQueue *q, int keep_first) {
    g_array_set_size(q->order, 0);
    for (guint i = 0; i < q->tracks->len; i++) g_array_append_val(q->order, i);
    if (q->order->len <= 1) return;
    guint *o = (guint *)q->order->data;
    if (keep_first >= 0 && (guint)keep_first < q->order->len) {
        guint tmp = o[0];
        o[0] = (guint)keep_first;
        o[keep_first] = tmp;
    }
    guint start = keep_first >= 0 ? 1 : 0;
    for (guint i = q->order->len - 1; i > start; i--) {
        guint j = start + (guint)(rng_next(q) % (i - start + 1));
        guint tmp = o[i];
        o[i] = o[j];
        o[j] = tmp;
    }
}

void sur_queue_init(SurQueue *q) {
    memset(q, 0, sizeof(*q));
    q->tracks = g_ptr_array_new_with_free_func((GDestroyNotify)sur_track_free);
    q->order = g_array_new(FALSE, FALSE, sizeof(guint));
    q->pos = -1;
    q->rng = ((uint64_t)g_get_real_time() ^ 0xa0761d6478bd642fULL) | 1ULL;
}

void sur_queue_clear(SurQueue *q) {
    if (q->tracks) g_ptr_array_unref(q->tracks);
    if (q->order) g_array_unref(q->order);
    q->tracks = NULL;
    q->order = NULL;
    q->pos = -1;
}

void sur_queue_set_tracks(SurQueue *q, GPtrArray *tracks, int start_index) {
    g_ptr_array_unref(q->tracks);
    q->tracks = tracks;
    g_array_set_size(q->order, 0);
    if (q->tracks->len == 0) {
        q->pos = -1;
        return;
    }
    if (start_index < 0) start_index = 0;
    if ((guint)start_index >= q->tracks->len) start_index = (int)q->tracks->len - 1;
    if (q->shuffle) {
        rebuild_shuffled(q, start_index);
        q->pos = 0;
    } else {
        for (guint i = 0; i < q->tracks->len; i++) g_array_append_val(q->order, i);
        q->pos = start_index;
    }
}

void sur_queue_append(SurQueue *q, SurTrack *track) {
    guint idx = q->tracks->len;
    g_ptr_array_add(q->tracks, track);
    g_array_append_val(q->order, idx);
    if (q->pos < 0) q->pos = 0;
}

int sur_queue_current_track_index(const SurQueue *q) {
    if (q->pos < 0 || (guint)q->pos >= q->order->len) return -1;
    return (int)g_array_index(q->order, guint, (guint)q->pos);
}

SurTrack *sur_queue_current(const SurQueue *q) {
    int idx = sur_queue_current_track_index(q);
    return (idx >= 0 && (guint)idx < q->tracks->len) ? g_ptr_array_index(q->tracks, (guint)idx) : NULL;
}

void sur_queue_set_shuffle(SurQueue *q, bool enabled) {
    if (q->shuffle == enabled) return;
    q->shuffle = enabled;
    int cur = sur_queue_current_track_index(q);
    if (enabled) {
        rebuild_shuffled(q, cur);
        q->pos = q->tracks->len > 0 ? 0 : -1;
    } else {
        g_array_set_size(q->order, 0);
        for (guint i = 0; i < q->tracks->len; i++) g_array_append_val(q->order, i);
        q->pos = cur;
    }
}

SurRepeatMode sur_queue_cycle_repeat(SurQueue *q) {
    q->repeat = (SurRepeatMode)((q->repeat + 1) % 3);
    return q->repeat;
}

const char *sur_repeat_label(SurRepeatMode m) {
    return m == SUR_REPEAT_ONE ? "Repeat track" : (m == SUR_REPEAT_ALL ? "Repeat queue" : "Repeat off");
}

const char *sur_repeat_icon(SurRepeatMode m) {
    return m == SUR_REPEAT_ONE ? "media-playlist-repeat-song-symbolic" : "media-playlist-repeat-symbolic";
}

const char *sur_repeat_mpris(SurRepeatMode m) {
    return m == SUR_REPEAT_ONE ? "Track" : (m == SUR_REPEAT_ALL ? "Playlist" : "None");
}

SurRepeatMode sur_repeat_from_mpris(const char *s) {
    if (!s) return SUR_REPEAT_OFF;
    if (strcmp(s, "Track") == 0) return SUR_REPEAT_ONE;
    if (strcmp(s, "Playlist") == 0) return SUR_REPEAT_ALL;
    return SUR_REPEAT_OFF;
}

int sur_queue_peek_next(const SurQueue *q, bool manual) {
    if (q->pos < 0 || q->order->len == 0) return -1;
    if (!manual && q->repeat == SUR_REPEAT_ONE) return q->pos;
    if ((guint)(q->pos + 1) < q->order->len) return q->pos + 1;
    if (q->repeat == SUR_REPEAT_ALL || (manual && q->order->len > 1)) return 0;
    return -1;
}

SurTrack *sur_queue_advance(SurQueue *q, bool manual) {
    int nxt = sur_queue_peek_next(q, manual);
    if (nxt < 0) return NULL;
    q->pos = nxt;
    return sur_queue_current(q);
}

SurTrack *sur_queue_previous(SurQueue *q) {
    if (q->pos < 0 || q->order->len == 0) return NULL;
    if (q->pos > 0) q->pos--;
    else if (q->repeat == SUR_REPEAT_ALL || q->order->len > 1) q->pos = (int)q->order->len - 1;
    else return NULL;
    return sur_queue_current(q);
}

SurTrack *sur_queue_jump_order(SurQueue *q, int order_pos) {
    if (order_pos < 0 || (guint)order_pos >= q->order->len) return NULL;
    q->pos = order_pos;
    return sur_queue_current(q);
}

bool sur_queue_can_next(const SurQueue *q) { return sur_queue_peek_next(q, true) >= 0; }
bool sur_queue_can_prev(const SurQueue *q) { return q->order->len > 1; }

/* ── History & Recent ───────────────────────────────────────────────────── */

void sur_history_item_free(SurHistoryItem *item) {
    if (!item) return;
    g_free(item->path_or_url);
    g_free(item->title);
    g_free(item->artist_or_sub);
    g_free(item->thumbnail);
    g_free(item);
}

SurHistoryItem *sur_history_item_copy(const SurHistoryItem *src) {
    if (!src) return NULL;
    SurHistoryItem *c = g_new0(SurHistoryItem, 1);
    c->is_online = src->is_online;
    c->path_or_url = g_strdup(src->path_or_url);
    c->title = g_strdup(src->title);
    c->artist_or_sub = g_strdup(src->artist_or_sub);
    c->thumbnail = g_strdup(src->thumbnail);
    c->duration_secs = src->duration_secs;
    return c;
}

static char *history_file_path(void) {
    return g_build_filename(g_get_user_data_dir(), "sur", "history.tsv", NULL);
}

static char *sanitize_field(const char *raw) {
    if (!raw) return g_strdup("");
    char *s = g_strdup(raw);
    for (char *p = s; *p; p++) {
        if (*p == SUR_SEP || *p == '\n' || *p == '\r') *p = ' ';
    }
    return g_strstrip(s);
}

static char *history_key(const SurHistoryItem *item) {
    return g_strdup_printf("%c:%s", item->is_online ? 'O' : 'L', item->path_or_url);
}

static char *normalize_meta_key(const char *s) {
    if (!s || !s[0]) return g_strdup("");
    GString *out = g_string_new(NULL);
    bool prev_sp = true;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p >= 0x80) {
            g_string_append_c(out, (char)*p);
            prev_sp = false;
        } else if (g_ascii_isalnum((char)*p)) {
            g_string_append_c(out, g_ascii_tolower((char)*p));
            prev_sp = false;
        } else if (!prev_sp) {
            g_string_append_c(out, ' ');
            prev_sp = true;
        }
    }
    if (out->len > 0 && out->str[out->len - 1] == ' ')
        g_string_truncate(out, out->len - 1);
    return g_string_free(out, FALSE);
}

static bool same_history_entry(const SurHistoryItem *a, const SurHistoryItem *b) {
    if (a->path_or_url && b->path_or_url && strcmp(a->path_or_url, b->path_or_url) == 0)
        return true;
    char *ta = normalize_meta_key(a->title);
    char *tb = normalize_meta_key(b->title);
    bool match = false;
    if (ta[0] && strcmp(ta, tb) == 0) {
        char *aa = normalize_meta_key(a->artist_or_sub);
        char *ab = normalize_meta_key(b->artist_or_sub);
        if (!aa[0] || !ab[0] || strcmp(aa, ab) == 0 ||
            strcmp(aa, "sur") == 0 || strcmp(ab, "sur") == 0) {
            match = true;
        }
        g_free(aa);
        g_free(ab);
    }
    g_free(ta);
    g_free(tb);
    return match;
}

char *sur_history_serialize(GPtrArray *items) {
    GString *out = g_string_new(NULL);
    for (guint i = 0; i < items->len; i++) {
        SurHistoryItem *it = g_ptr_array_index(items, i);
        char *p = sanitize_field(it->path_or_url);
        char *t = sanitize_field(it->title);
        char *s = sanitize_field(it->artist_or_sub);
        if (!it->is_online) {
            g_string_append_printf(out, "L%c%s%c%s%c%s\n", SUR_SEP, p, SUR_SEP, t, SUR_SEP, s);
        } else {
            char *th = sanitize_field(it->thumbnail);
            if (it->duration_secs >= 0)
                g_string_append_printf(out, "O%c%s%c%s%c%s%c%lld%c%s\n",
                                       SUR_SEP, p, SUR_SEP, t, SUR_SEP, s, SUR_SEP,
                                       (long long)it->duration_secs, SUR_SEP, th);
            else
                g_string_append_printf(out, "O%c%s%c%s%c%s%c%c%s\n",
                                       SUR_SEP, p, SUR_SEP, t, SUR_SEP, s, SUR_SEP, SUR_SEP, th);
            g_free(th);
        }
        g_free(p);
        g_free(t);
        g_free(s);
    }
    return g_string_free(out, FALSE);
}

GPtrArray *sur_history_parse(const char *text) {
    GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)sur_history_item_free);
    if (!text) return items;
    char sep_str[2] = {SUR_SEP, '\0'};
    char **lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        if (!lines[i][0]) continue;
        char **parts = g_strsplit(lines[i], sep_str, -1);
        guint n = g_strv_length(parts);
        if (n >= 4 && strcmp(parts[0], "L") == 0 && parts[1][0]) {
            SurHistoryItem *it = g_new0(SurHistoryItem, 1);
            it->is_online = false;
            it->path_or_url = g_strdup(parts[1]);
            it->title = parts[2][0] ? g_strdup(parts[2]) : sur_title_from_path(parts[1]);
            it->artist_or_sub = g_strdup(parts[3]);
            it->duration_secs = -1;
            g_ptr_array_add(items, it);
        } else if (n >= 6 && strcmp(parts[0], "O") == 0 && parts[1][0] && parts[2][0]) {
            SurHistoryItem *it = g_new0(SurHistoryItem, 1);
            it->is_online = true;
            it->path_or_url = g_strdup(parts[1]);
            it->title = g_strdup(parts[2]);
            it->artist_or_sub = parts[3][0] ? g_strdup(parts[3]) : NULL;
            it->duration_secs = parts[4][0] ? g_ascii_strtoll(parts[4], NULL, 10) : -1;
            it->thumbnail = parts[5][0] ? g_strdup(parts[5]) : NULL;
            g_ptr_array_add(items, it);
        }
        g_strfreev(parts);
    }
    g_strfreev(lines);
    return items;
}

void sur_history_prepend_file(const char *file_path, SurHistoryItem *entry) {
    char *contents = NULL;
    g_file_get_contents(file_path, &contents, NULL, NULL);
    GPtrArray *items = sur_history_parse(contents);
    g_free(contents);

    for (guint i = 0; i < items->len; ) {
        SurHistoryItem *ex = g_ptr_array_index(items, i);
        if (same_history_entry(ex, entry)) {
            if ((!entry->thumbnail || !entry->thumbnail[0]) && ex->thumbnail && ex->thumbnail[0]) {
                g_free(entry->thumbnail);
                entry->thumbnail = g_strdup(ex->thumbnail);
            }
            if (entry->duration_secs < 0 && ex->duration_secs >= 0)
                entry->duration_secs = ex->duration_secs;
            g_ptr_array_remove_index(items, i);
        } else {
            i++;
        }
    }

    g_ptr_array_insert(items, 0, entry);
    while (items->len > SUR_MAX_HISTORY) g_ptr_array_remove_index(items, items->len - 1);

    char *dir = g_path_get_dirname(file_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);
    char *serialized = sur_history_serialize(items);
    g_file_set_contents(file_path, serialized, -1, NULL);
    g_free(serialized);
    g_ptr_array_unref(items);
}

void sur_history_record_local(const char *path, const char *title, const char *artist) {
    GFile *f = g_file_new_for_path(path);
    char *uri = g_file_get_uri(f);
    g_object_unref(f);
    gtk_recent_manager_add_item(gtk_recent_manager_get_default(), uri);
    g_free(uri);

    SurHistoryItem *it = g_new0(SurHistoryItem, 1);
    it->is_online = false;
    it->path_or_url = g_strdup(path);
    it->title = sanitize_field(title);
    it->artist_or_sub = (artist && artist[0]) ? sanitize_field(artist) : folder_label(path);
    it->duration_secs = -1;

    char *hp = history_file_path();
    sur_history_prepend_file(hp, it);
    g_free(hp);
}

void sur_history_record_online(const char *url, const char *title, const char *artist,
                               int64_t duration_secs, const char *thumbnail) {
    SurHistoryItem *it = g_new0(SurHistoryItem, 1);
    it->is_online = true;
    it->path_or_url = sanitize_field(url);
    it->title = sanitize_field(title);
    it->artist_or_sub = (artist && artist[0]) ? sanitize_field(artist) : NULL;
    it->duration_secs = duration_secs;
    it->thumbnail = (thumbnail && thumbnail[0]) ? sanitize_field(thumbnail) : NULL;

    char *hp = history_file_path();
    sur_history_prepend_file(hp, it);
    g_free(hp);
}

void sur_history_clear(void) {
    char *hp = history_file_path();
    remove(hp);
    g_free(hp);
}

static int cmp_recent_desc(gconstpointer a, gconstpointer b) {
    GDateTime *da = gtk_recent_info_get_modified((GtkRecentInfo *)a);
    GDateTime *db = gtk_recent_info_get_modified((GtkRecentInfo *)b);
    gint64 ta = da ? g_date_time_to_unix(da) : 0;
    gint64 tb = db ? g_date_time_to_unix(db) : 0;
    return ta > tb ? -1 : (ta < tb ? 1 : 0);
}

GPtrArray *sur_history_load(size_t limit, bool include_gnome_recent) {
    char *hp = history_file_path();
    char *contents = NULL;
    g_file_get_contents(hp, &contents, NULL, NULL);
    g_free(hp);

    GPtrArray *items = sur_history_parse(contents);
    g_free(contents);

    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < items->len; ) {
        SurHistoryItem *it = g_ptr_array_index(items, i);
        if (!it->is_online && !g_file_test(it->path_or_url, G_FILE_TEST_IS_REGULAR)) {
            g_ptr_array_remove_index(items, i);
            continue;
        }
        bool dup = false;
        for (guint j = 0; j < i; j++) {
            if (same_history_entry(g_ptr_array_index(items, j), it)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            g_ptr_array_remove_index(items, i);
            continue;
        }
        g_hash_table_add(seen, history_key(it));
        i++;
    }

    if (include_gnome_recent) {
        GList *recent = gtk_recent_manager_get_items(gtk_recent_manager_get_default());
        recent = g_list_sort(recent, cmp_recent_desc);
        for (GList *l = recent; l && items->len < limit; l = l->next) {
            GtkRecentInfo *info = l->data;
            const char *mime = gtk_recent_info_get_mime_type(info);
            if (!mime || !g_str_has_prefix(mime, "audio/") || !gtk_recent_info_exists(info))
                continue;
            GFile *f = g_file_new_for_uri(gtk_recent_info_get_uri(info));
            char *path = g_file_get_path(f);
            g_object_unref(f);
            if (!path) continue;
            char *k = g_strdup_printf("L:%s", path);
            if (!g_hash_table_contains(seen, k)) {
                g_hash_table_add(seen, k);
                SurHistoryItem *it = g_new0(SurHistoryItem, 1);
                it->is_online = false;
                it->path_or_url = path;
                it->title = sur_title_from_path(path);
                it->artist_or_sub = folder_label(path);
                it->duration_secs = -1;
                g_ptr_array_add(items, it);
            } else {
                g_free(k);
                g_free(path);
            }
        }
        g_list_free_full(recent, (GDestroyNotify)gtk_recent_info_unref);
    }

    g_hash_table_unref(seen);
    while (items->len > limit) g_ptr_array_remove_index(items, items->len - 1);
    return items;
}

/* ── Persistent Saved-URL Offline Map ───────────────────────────────────── */

static char *saved_map_file_path(void) {
    return g_build_filename(g_get_user_data_dir(), "sur", "saved_map.tsv", NULL);
}

GHashTable *sur_saved_map_load(void) {
    GHashTable *map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    char *fp = saved_map_file_path();
    char *contents = NULL;
    if (g_file_get_contents(fp, &contents, NULL, NULL) && contents) {
        char sep[2] = {SUR_SEP, '\0'};
        char **lines = g_strsplit(contents, "\n", -1);
        for (int i = 0; lines[i]; i++) {
            if (!lines[i][0]) continue;
            char **parts = g_strsplit(lines[i], sep, 2);
            if (g_strv_length(parts) == 2 && parts[0][0] && parts[1][0] &&
                g_file_test(parts[1], G_FILE_TEST_IS_REGULAR)) {
                g_hash_table_replace(map, g_strdup(parts[0]), g_strdup(parts[1]));
            }
            g_strfreev(parts);
        }
        g_strfreev(lines);
        g_free(contents);
    }
    g_free(fp);
    return map;
}

void sur_saved_map_record(const char *page_url, const char *local_path) {
    if (!page_url || !page_url[0] || !local_path || !local_path[0]) return;
    GHashTable *map = sur_saved_map_load();
    char *cu = sanitize_field(page_url);
    char *cp = sanitize_field(local_path);
    g_hash_table_replace(map, cu, cp);

    GString *out = g_string_new(NULL);
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, map);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        g_string_append_printf(out, "%s%c%s\n", (const char *)k, SUR_SEP, (const char *)v);
    }

    char *fp = saved_map_file_path();
    char *dir = g_path_get_dirname(fp);
    g_mkdir_with_parents(dir, 0755);
    g_file_set_contents(fp, out->str, (gssize)out->len, NULL);
    g_free(dir);
    g_free(fp);
    g_string_free(out, TRUE);
    g_hash_table_unref(map);
}

char *sur_saved_map_resolve(const char *page_url) {
    if (!page_url || !page_url[0]) return NULL;
    GHashTable *map = sur_saved_map_load();
    const char *hit = g_hash_table_lookup(map, page_url);
    char *res = (hit && g_file_test(hit, G_FILE_TEST_IS_REGULAR)) ? g_strdup(hit) : NULL;
    g_hash_table_unref(map);
    return res;
}

/* ── Online yt-dlp integration ──────────────────────────────────────────── */

char *sur_find_yt_dlp(void) {
    char *found = g_find_program_in_path("yt-dlp");
    if (found) return found;
    char *local = g_build_filename(g_get_home_dir(), ".local", "bin", "yt-dlp", NULL);
    if (g_file_test(local, G_FILE_TEST_IS_REGULAR)) return local;
    g_free(local);
    static const char *const FALLBACKS[] = {"/usr/local/bin/yt-dlp", "/usr/bin/yt-dlp"};
    for (size_t i = 0; i < G_N_ELEMENTS(FALLBACKS); i++) {
        if (g_file_test(FALLBACKS[i], G_FILE_TEST_IS_REGULAR))
            return g_strdup(FALLBACKS[i]);
    }
    return NULL;
}

char *sur_download_dir(void) {
    const char *music = g_get_user_special_dir(G_USER_DIRECTORY_MUSIC);
    if (music) return g_build_filename(music, "Sur", NULL);
    return g_build_filename(g_get_home_dir(), "Music", "Sur", NULL);
}

void sur_search_result_free(SurSearchResult *r) {
    if (!r) return;
    g_free(r->title);
    g_free(r->artist);
    g_free(r->page_url);
    g_free(r->thumbnail);
    g_free(r);
}

void sur_resolved_stream_free(SurResolvedStream *r) {
    if (!r) return;
    g_free(r->stream_url);
    g_free(r->title);
    g_free(r->artist);
    g_free(r->thumbnail);
    g_free(r->codec);
    g_free(r);
}

static char *clean_yt_field(const char *raw) {
    if (!raw) return NULL;
    char *s = g_strdup(raw);
    g_strstrip(s);
    if (!s[0] || strcmp(s, "NA") == 0 || strcmp(s, "None") == 0) {
        g_free(s);
        return NULL;
    }
    return s;
}

static int64_t parse_yt_dur(const char *raw) {
    char *c = clean_yt_field(raw);
    if (!c) return -1;
    char *end = NULL;
    double v = g_ascii_strtod(c, &end);
    bool ok = (end && end != c && isfinite(v) && v >= 0.0);
    g_free(c);
    return ok ? (int64_t)llround(v) : -1;
}

GPtrArray *sur_parse_search_output(const char *stdout_str) {
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)sur_search_result_free);
    if (!stdout_str) return out;
    char sep[2] = {SUR_SEP, '\0'};
    char **lines = g_strsplit(stdout_str, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        if (!lines[i][0]) continue;
        char **p = g_strsplit(lines[i], sep, -1);
        guint n = g_strv_length(p);
        if (n >= 4) {
            char *title = clean_yt_field(p[0]);
            char *url = clean_yt_field(p[3]);
            if (title && url) {
                SurSearchResult *r = g_new0(SurSearchResult, 1);
                r->title = title;
                r->artist = clean_yt_field(p[1]);
                if (!r->artist) r->artist = g_strdup("Unknown Artist");
                r->duration_secs = parse_yt_dur(p[2]);
                if (!sur_looks_like_url(url)) {
                    r->page_url = g_strdup_printf("https://www.youtube.com/watch?v=%s", url);
                    g_free(url);
                } else {
                    r->page_url = url;
                }
                r->thumbnail = n >= 5 ? clean_yt_field(p[4]) : NULL;
                g_ptr_array_add(out, r);
            } else {
                g_free(title);
                g_free(url);
            }
        }
        g_strfreev(p);
    }
    g_strfreev(lines);
    return out;
}

SurResolvedStream *sur_parse_resolved_line(const char *line) {
    if (!line || !line[0]) return NULL;
    char sep[2] = {SUR_SEP, '\0'};
    char **p = g_strsplit(line, sep, -1);
    guint n = g_strv_length(p);
    SurResolvedStream *r = NULL;
    if (n >= 2) {
        char *stream_url = clean_yt_field(p[0]);
        if (stream_url && sur_looks_like_url(stream_url)) {
            r = g_new0(SurResolvedStream, 1);
            r->stream_url = stream_url;
            r->title = clean_yt_field(p[1]);
            if (!r->title) r->title = g_strdup("Online Track");
            r->artist = n >= 3 ? clean_yt_field(p[2]) : NULL;
            r->duration_secs = n >= 4 ? parse_yt_dur(p[3]) : -1;
            r->thumbnail = n >= 5 ? clean_yt_field(p[4]) : NULL;
            char *raw_codec = n >= 6 ? clean_yt_field(p[5]) : NULL;
            if (raw_codec) {
                char *dot = strchr(raw_codec, '.');
                if (dot) *dot = '\0';
                const char *sc = sur_short_codec_name(raw_codec);
                r->codec = sc ? g_strdup(sc) : g_ascii_strup(raw_codec, -1);
                g_free(raw_codec);
            }
        } else {
            g_free(stream_url);
        }
    }
    g_strfreev(p);
    return r;
}

static void on_subproc_cancelled(GCancellable *c, gpointer ud) {
    (void)c;
    g_subprocess_force_exit(G_SUBPROCESS(ud));
}

static char *bytes_to_cstr(GBytes *b) {
    if (!b) return NULL;
    gsize len = 0;
    const char *data = g_bytes_get_data(b, &len);
    return g_strndup(data ? data : "", len);
}

static bool run_cmd_capture(const char *const *argv, GCancellable *cancel,
                            char **out_stdout, char **out_stderr) {
    if (out_stdout) *out_stdout = NULL;
    if (out_stderr) *out_stderr = NULL;
    if (cancel && g_cancellable_is_cancelled(cancel)) return false;

    GError *err = NULL;
    GSubprocess *proc = g_subprocess_newv(
        argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &err);
    if (!proc) {
        if (out_stderr) *out_stderr = g_strdup(err ? err->message : "Spawn failed");
        g_clear_error(&err);
        return false;
    }

    gulong hid = 0;
    if (cancel)
        hid = g_cancellable_connect(cancel, G_CALLBACK(on_subproc_cancelled), proc, NULL);

    GBytes *bout = NULL, *berr = NULL;
    bool comm_ok = g_subprocess_communicate(proc, NULL, cancel, &bout, &berr, &err);
    if (cancel && hid) g_cancellable_disconnect(cancel, hid);

    if (out_stdout) *out_stdout = bytes_to_cstr(bout);
    if (out_stderr) *out_stderr = bytes_to_cstr(berr);
    g_clear_pointer(&bout, g_bytes_unref);
    g_clear_pointer(&berr, g_bytes_unref);

    bool ok = comm_ok && g_subprocess_get_successful(proc);
    if (!comm_ok && err) {
        if (out_stderr && (!*out_stderr || !(*out_stderr)[0])) {
            g_free(*out_stderr);
            *out_stderr = g_strdup(err->message);
        }
        g_clear_error(&err);
    }
    g_object_unref(proc);
    return ok;
}

static char *last_line_or(const char *stderr_str, const char *fallback) {
    if (!stderr_str || !stderr_str[0]) return g_strdup(fallback);
    char *copy = g_strdup(stderr_str);
    g_strchomp(copy);
    char *nl = strrchr(copy, '\n');
    char *res = g_strdup(nl ? nl + 1 : copy);
    g_strstrip(res);
    g_free(copy);
    return res[0] ? res : (g_free(res), g_strdup(fallback));
}

GPtrArray *sur_online_search(const char *query, GCancellable *cancel, char **out_err) {
    char *ytdlp = sur_find_yt_dlp();
    if (!ytdlp) {
        if (out_err) *out_err = g_strdup("yt-dlp not found. Install yt-dlp to search online.");
        return NULL;
    }
    char *trimmed = g_strstrip(g_strdup(query));
    char *target = sur_looks_like_url(trimmed)
        ? g_strdup(trimmed)
        : g_strdup_printf("ytsearch10:%s", trimmed);
    char *tmpl = g_strdup_printf(
        "%%(title)s%c%%(channel,uploader,artist)s%c%%(duration)s%c%%(webpage_url,url)s%c%%(thumbnail)s",
        SUR_SEP, SUR_SEP, SUR_SEP, SUR_SEP);
    const char *argv[] = {
        ytdlp, "-4", "--socket-timeout", "10",
        "--flat-playlist", "--no-warnings", "--ignore-errors", "--print", tmpl, target, NULL
    };
    char *out = NULL, *err = NULL;
    bool ok = run_cmd_capture(argv, cancel, &out, &err);
    GPtrArray *results = sur_parse_search_output(out);
    if (results->len == 0 && !ok) {
        if (out_err) *out_err = last_line_or(err, "Online search failed");
        g_ptr_array_unref(results);
        results = NULL;
    }
    g_free(out);
    g_free(err);
    g_free(tmpl);
    g_free(target);
    g_free(trimmed);
    g_free(ytdlp);
    return results;
}

typedef struct {
    SurResolvedStream *stream;
    gint64 fetched_us;
} CachedResolve;

static GMutex g_resolve_cache_lock;
static GHashTable *g_resolve_cache = NULL;

static void cached_resolve_free(gpointer d) {
    CachedResolve *c = d;
    if (!c) return;
    sur_resolved_stream_free(c->stream);
    g_free(c);
}

static SurResolvedStream *resolved_stream_copy(const SurResolvedStream *s) {
    if (!s) return NULL;
    SurResolvedStream *c = g_new0(SurResolvedStream, 1);
    c->stream_url = g_strdup(s->stream_url);
    c->title = g_strdup(s->title);
    c->artist = g_strdup(s->artist);
    c->thumbnail = g_strdup(s->thumbnail);
    c->codec = g_strdup(s->codec);
    c->duration_secs = s->duration_secs;
    return c;
}

SurResolvedStream *sur_online_resolve(const char *page_url, GCancellable *cancel, char **out_err) {
    gint64 now = g_get_monotonic_time();
    g_mutex_lock(&g_resolve_cache_lock);
    if (g_resolve_cache) {
        CachedResolve *hit = g_hash_table_lookup(g_resolve_cache, page_url);
        if (hit && (now - hit->fetched_us) < (30LL * 60 * 1000000)) {
            SurResolvedStream *copy = resolved_stream_copy(hit->stream);
            g_mutex_unlock(&g_resolve_cache_lock);
            return copy;
        }
    }
    g_mutex_unlock(&g_resolve_cache_lock);

    char *ytdlp = sur_find_yt_dlp();
    if (!ytdlp) {
        if (out_err) *out_err = g_strdup("yt-dlp not found.");
        return NULL;
    }
    char *tmpl = g_strdup_printf(
        "%%(url)s%c%%(title)s%c%%(artist,channel,uploader)s%c%%(duration)s%c%%(thumbnail)s%c%%(acodec,ext)s",
        SUR_SEP, SUR_SEP, SUR_SEP, SUR_SEP, SUR_SEP);
    const char *argv[] = {
        ytdlp, "-4", "--socket-timeout", "10",
        "-f", "bestaudio[ext=opus]/bestaudio[ext=webm]/bestaudio[ext=m4a]/bestaudio/best",
        "--no-playlist", "--no-warnings", "--print", tmpl, page_url, NULL
    };
    char *out = NULL, *err = NULL;
    bool ok = run_cmd_capture(argv, cancel, &out, &err);
    SurResolvedStream *res = NULL;
    if (ok && out) {
        char *nl = strchr(out, '\n');
        if (nl) *nl = '\0';
        res = sur_parse_resolved_line(out);
    }
    if (res) {
        g_mutex_lock(&g_resolve_cache_lock);
        if (!g_resolve_cache)
            g_resolve_cache = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, cached_resolve_free);
        if (g_hash_table_size(g_resolve_cache) > 48)
            g_hash_table_remove_all(g_resolve_cache);
        CachedResolve *cr = g_new0(CachedResolve, 1);
        cr->stream = resolved_stream_copy(res);
        cr->fetched_us = g_get_monotonic_time();
        g_hash_table_replace(g_resolve_cache, g_strdup(page_url), cr);
        g_mutex_unlock(&g_resolve_cache_lock);
    }
    if (!res && out_err) *out_err = last_line_or(err, "Could not resolve audio stream");
    g_free(out);
    g_free(err);
    g_free(tmpl);
    g_free(ytdlp);
    return res;
}

char *sur_online_download(const char *page_url, const char *dest_dir, GCancellable *cancel, char **out_err) {
    char *ytdlp = sur_find_yt_dlp();
    if (!ytdlp) {
        if (out_err) *out_err = g_strdup("yt-dlp not found.");
        return NULL;
    }
    g_mkdir_with_parents(dest_dir, 0755);
    char *tmpl = g_build_filename(dest_dir, "%(title)s.%(ext)s", NULL);
    const char *argv[] = {
        ytdlp, "-4", "--socket-timeout", "15",
        "-N", "4", "--http-chunk-size", "512K",
        "-f", "bestaudio[ext=m4a]/bestaudio[ext=opus]/bestaudio[ext=webm]/bestaudio",
        "-x", "--audio-format", "best", "--embed-thumbnail", "--add-metadata",
        "--parse-metadata", "title:%(album)s",
        "--no-playlist", "--no-warnings", "--print", "after_move:filepath",
        "-o", tmpl, page_url, NULL
    };
    char *out = NULL, *err = NULL;
    bool ok = run_cmd_capture(argv, cancel, &out, &err);
    char *saved = NULL;
    if (ok && out) {
        g_strchomp(out);
        char *nl = strrchr(out, '\n');
        const char *last = nl ? nl + 1 : out;
        if (last[0]) saved = g_strdup(last);
    }
    if (!saved && out_err) *out_err = last_line_or(err, "Download failed");
    g_free(out);
    g_free(err);
    g_free(tmpl);
    g_free(ytdlp);
    return saved;
}

static char *extract_yt_video_id(const char *url) {
    if (!url) return NULL;
    const char *p = strstr(url, "v=");
    if (p) {
        p += 2;
    } else if ((p = strstr(url, "youtu.be/")) != NULL) {
        p += 9;
    } else if ((p = strstr(url, "/shorts/")) != NULL) {
        p += 8;
    } else {
        return NULL;
    }
    size_t n = 0;
    while (p[n] && (g_ascii_isalnum(p[n]) || p[n] == '-' || p[n] == '_') && n < 16) n++;
    return n >= 8 ? g_strndup(p, n) : NULL;
}

GPtrArray *sur_online_related(const char *page_url, GCancellable *cancel) {
    char *vid = extract_yt_video_id(page_url);
    if (!vid) return g_ptr_array_new_with_free_func((GDestroyNotify)sur_search_result_free);
    char *ytdlp = sur_find_yt_dlp();
    if (!ytdlp) {
        g_free(vid);
        return g_ptr_array_new_with_free_func((GDestroyNotify)sur_search_result_free);
    }
    char *mix_url = g_strdup_printf("https://www.youtube.com/watch?v=%s&list=RD%s", vid, vid);
    char *tmpl = g_strdup_printf(
        "%%(title)s%c%%(channel,uploader,artist)s%c%%(duration)s%c%%(webpage_url,url)s%c%%(thumbnail)s",
        SUR_SEP, SUR_SEP, SUR_SEP, SUR_SEP);
    const char *argv[] = {
        ytdlp, "-4", "--socket-timeout", "10",
        "--flat-playlist", "--playlist-end", "12",
        "--no-warnings", "--ignore-errors", "--print", tmpl, mix_url, NULL
    };
    char *out = NULL, *err = NULL;
    run_cmd_capture(argv, cancel, &out, &err);
    GPtrArray *results = sur_parse_search_output(out);
    /* Filter out the seed video itself and very short/long non-music clips */
    for (guint i = 0; i < results->len; ) {
        SurSearchResult *r = g_ptr_array_index(results, i);
        if ((r->page_url && strstr(r->page_url, vid) != NULL) ||
            (r->duration_secs > 0 && (r->duration_secs < 30 || r->duration_secs > 1200))) {
            g_ptr_array_remove_index(results, i);
        } else {
            i++;
        }
    }
    g_free(out);
    g_free(err);
    g_free(tmpl);
    g_free(mix_url);
    g_free(ytdlp);
    g_free(vid);
    return results;
}

/* ── Synced Lyrics (LRCLIB) ─────────────────────────────────────────────── */

void sur_lyrics_line_free(SurLyricsLine *l) {
    if (!l) return;
    g_free(l->text);
    g_free(l);
}

void sur_lyrics_free(SurLyrics *ly) {
    if (!ly) return;
    g_clear_pointer(&ly->synced, g_ptr_array_unref);
    g_free(ly->plain);
    g_free(ly);
}

static int cmp_lyric_time(const void *a, const void *b) {
    const SurLyricsLine *la = *(const SurLyricsLine *const *)a;
    const SurLyricsLine *lb = *(const SurLyricsLine *const *)b;
    return (la->time_ms > lb->time_ms) - (la->time_ms < lb->time_ms);
}

GPtrArray *sur_lyrics_parse_lrc(const char *lrc_text) {
    GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)sur_lyrics_line_free);
    if (!lrc_text || !lrc_text[0]) return out;
    char **lines = g_strsplit(lrc_text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        const char *p = lines[i];
        int64_t times[8];
        int nt = 0;
        while (*p == '[' && nt < 8) {
            const char *q = p + 1;
            if (!g_ascii_isdigit(*q)) break;
            char *end1 = NULL;
            long mins = strtol(q, &end1, 10);
            if (!end1 || *end1 != ':') break;
            char *end2 = NULL;
            long secs = strtol(end1 + 1, &end2, 10);
            if (!end2) break;
            long ms = 0;
            if (*end2 == '.' || *end2 == ':') {
                const char *f = end2 + 1;
                int digits = 0;
                while (g_ascii_isdigit(f[digits]) && digits < 3) {
                    ms = ms * 10 + (f[digits] - '0');
                    digits++;
                }
                while (digits < 3) { ms *= 10; digits++; }
                while (g_ascii_isdigit(*f)) f++;
                end2 = (char *)f;
            }
            if (*end2 != ']') break;
            times[nt++] = (int64_t)mins * 60000LL + (int64_t)secs * 1000LL + (int64_t)ms;
            p = end2 + 1;
        }
        if (nt == 0) continue;
        char *txt = g_strstrip(g_strdup(p));
        if (txt[0]) {
            for (int k = 0; k < nt; k++) {
                SurLyricsLine *ln = g_new0(SurLyricsLine, 1);
                ln->time_ms = times[k];
                ln->text = g_strdup(txt);
                g_ptr_array_add(out, ln);
            }
        }
        g_free(txt);
    }
    g_strfreev(lines);
    if (out->len > 1) g_ptr_array_sort(out, cmp_lyric_time);
    return out;
}

static char *json_extract_string(const char *json, const char *key) {
    if (!json || !key) return NULL;
    char *needle = g_strdup_printf("\"%s\"", key);
    const char *p = strstr(json, needle);
    g_free(needle);
    if (!p) return NULL;
    p += strlen(key) + 2;
    while (*p && g_ascii_isspace(*p)) p++;
    if (*p != ':') return NULL;
    p++;
    while (*p && g_ascii_isspace(*p)) p++;
    if (*p != '"') return NULL; /* null or non-string */
    p++;
    GString *out = g_string_new(NULL);
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case 'n': g_string_append_c(out, '\n'); break;
                case 'r': break;
                case 't': g_string_append_c(out, '\t'); break;
                case '"': g_string_append_c(out, '"'); break;
                case '\\': g_string_append_c(out, '\\'); break;
                case '/': g_string_append_c(out, '/'); break;
                case 'u': {
                    if (p[1] && p[2] && p[3] && p[4]) {
                        char hex[5] = {p[1], p[2], p[3], p[4], '\0'};
                        gunichar ch = (gunichar)strtoul(hex, NULL, 16);
                        char ubuf[8];
                        int ulen = g_unichar_to_utf8(ch, ubuf);
                        g_string_append_len(out, ubuf, ulen);
                        p += 4;
                    }
                    break;
                }
                default: g_string_append_c(out, *p); break;
            }
            p++;
        } else {
            g_string_append_c(out, *p++);
        }
    }
    char *res = g_string_free(out, FALSE);
    if (!res[0]) { g_free(res); return NULL; }
    return res;
}

static char *clean_lyric_title(const char *raw) {
    if (!raw) return g_strdup("");
    char *s = g_strdup(raw);
    /* Cut off everything after '|' or '—' or ' - Full' style YouTube suffixes */
    char *pipe = strchr(s, '|');
    if (pipe && pipe > s + 2) *pipe = '\0';
    /* Strip parenthetical/bracketed tags like (Official Video) or [4K] */
    GString *out = g_string_new(NULL);
    int depth_p = 0, depth_b = 0;
    for (const char *p = s; *p; p++) {
        if (*p == '(') { depth_p++; continue; }
        if (*p == ')' && depth_p > 0) { depth_p--; continue; }
        if (*p == '[') { depth_b++; continue; }
        if (*p == ']' && depth_b > 0) { depth_b--; continue; }
        if (depth_p == 0 && depth_b == 0) g_string_append_c(out, *p);
    }
    g_free(s);
    char *res = g_strstrip(g_string_free(out, FALSE));
    return res[0] ? res : (g_free(res), g_strdup(raw));
}

static char *curl_get_text(const char *url, GCancellable *cancel) {
    const char *argv[] = {
        "curl", "-4", "-fsSL", "--max-time", "8", "-A", "Sur/1.1 (https://github.com/dashaneka/Sur)",
        url, NULL
    };
    char *out = NULL, *err = NULL;
    bool ok = run_cmd_capture(argv, cancel, &out, &err);
    g_free(err);
    if (!ok || !out || !out[0]) {
        g_free(out);
        return NULL;
    }
    return out;
}

static SurLyrics *lyrics_from_json(const char *json) {
    if (!json || !json[0]) return NULL;
    char *synced_raw = json_extract_string(json, "syncedLyrics");
    char *plain_raw = json_extract_string(json, "plainLyrics");
    if (!synced_raw && !plain_raw) return NULL;
    SurLyrics *ly = g_new0(SurLyrics, 1);
    ly->synced = sur_lyrics_parse_lrc(synced_raw);
    ly->plain = plain_raw;
    g_free(synced_raw);
    if ((!ly->synced || ly->synced->len == 0) && (!ly->plain || !ly->plain[0])) {
        sur_lyrics_free(ly);
        return NULL;
    }
    return ly;
}

SurLyrics *sur_lyrics_fetch(const char *title, const char *artist, int64_t duration_secs, GCancellable *cancel) {
    if (!title || !title[0]) return NULL;
    char *ct = clean_lyric_title(title);
    char *et = g_uri_escape_string(ct, NULL, TRUE);
    char *ea = (artist && artist[0]) ? g_uri_escape_string(artist, NULL, TRUE) : NULL;

    SurLyrics *ly = NULL;
    if (ea) {
        char *url = duration_secs > 0
            ? g_strdup_printf("https://lrclib.net/api/get?track_name=%s&artist_name=%s&duration=%lld",
                              et, ea, (long long)duration_secs)
            : g_strdup_printf("https://lrclib.net/api/get?track_name=%s&artist_name=%s", et, ea);
        char *body = curl_get_text(url, cancel);
        ly = lyrics_from_json(body);
        g_free(body);
        g_free(url);
    }
    if (!ly && !(cancel && g_cancellable_is_cancelled(cancel))) {
        char *qraw = (artist && artist[0]) ? g_strdup_printf("%s %s", ct, artist) : g_strdup(ct);
        char *eq = g_uri_escape_string(qraw, NULL, TRUE);
        char *url = g_strdup_printf("https://lrclib.net/api/search?q=%s", eq);
        char *body = curl_get_text(url, cancel);
        ly = lyrics_from_json(body);
        g_free(body);
        g_free(url);
        g_free(eq);
        g_free(qraw);
    }
    if (!ly && !(cancel && g_cancellable_is_cancelled(cancel))) {
        char *url = g_strdup_printf("https://lrclib.net/api/search?q=%s", et);
        char *body = curl_get_text(url, cancel);
        ly = lyrics_from_json(body);
        g_free(body);
        g_free(url);
    }
    g_free(ea);
    g_free(et);
    g_free(ct);
    return ly;
}

/* ── Artwork & Adaptive Color Extraction ────────────────────────────────── */

void sur_artwork_free(SurArtwork *art) {
    if (!art) return;
    g_clear_object(&art->texture);
    g_free(art->art_uri);
    g_free(art);
}

void sur_default_palette(uint8_t accent[3], uint8_t tint[3]) {
    accent[0] = 146; accent[1] = 123; accent[2] = 255;
    tint[0] = 123; tint[1] = 97; tint[2] = 255;
}

static double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static double hue2rgb(double p, double q, double t) {
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static void hsl_to_rgb(double h, double s, double l, uint8_t out[3]) {
    if (s <= 0.0) {
        uint8_t v = (uint8_t)llround(clampd(l * 255.0, 0.0, 255.0));
        out[0] = out[1] = out[2] = v;
        return;
    }
    double q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
    double p = 2.0 * l - q;
    out[0] = (uint8_t)llround(clampd(hue2rgb(p, q, h + 1.0 / 3.0) * 255.0, 0.0, 255.0));
    out[1] = (uint8_t)llround(clampd(hue2rgb(p, q, h) * 255.0, 0.0, 255.0));
    out[2] = (uint8_t)llround(clampd(hue2rgb(p, q, h - 1.0 / 3.0) * 255.0, 0.0, 255.0));
}

void sur_extract_palette(GdkPixbuf *pb, uint8_t accent[3], uint8_t tint[3]) {
    int w = gdk_pixbuf_get_width(pb);
    int h = gdk_pixbuf_get_height(pb);
    int ch = gdk_pixbuf_get_n_channels(pb);
    int stride = gdk_pixbuf_get_rowstride(pb);
    const guchar *pixels = gdk_pixbuf_read_pixels(pb);
    if (!pixels || ch < 3 || w <= 0 || h <= 0) {
        sur_default_palette(accent, tint);
        return;
    }
    int sx = w / 24; if (sx < 1) sx = 1;
    int sy = h / 24; if (sy < 1) sy = 1;
    double sr = 0, sg = 0, sb = 0, tw = 0;
    for (int y = 0; y < h; y += sy) {
        const guchar *row = pixels + y * stride;
        for (int x = 0; x < w; x += sx) {
            const guchar *px = row + x * ch;
            double r = px[0], g = px[1], b = px[2];
            double mx = fmax(r, fmax(g, b));
            double mn = fmin(r, fmin(g, b));
            double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            if (lum < 22.0 || lum > 240.0) continue;
            double c = (mx - mn) / 255.0;
            double wt = 0.2 + c * c * 3.0;
            sr += r * wt; sg += g * wt; sb += b * wt; tw += wt;
        }
    }
    if (tw <= 0.0) {
        sur_default_palette(accent, tint);
        return;
    }
    double r = sr / tw / 255.0, g = sg / tw / 255.0, b = sb / tw / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b));
    double l = (mx + mn) * 0.5;
    double d = mx - mn, hue = 0.0, sat = 0.0;
    if (d > 1e-6) {
        sat = l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
        if (mx == r) hue = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (mx == g) hue = (b - r) / d + 2.0;
        else hue = (r - g) / d + 4.0;
        hue /= 6.0;
    }
    hsl_to_rgb(hue, clampd(sat, 0.45, 0.85), clampd(l, 0.58, 0.72), accent);
    hsl_to_rgb(hue, clampd(sat, 0.35, 0.75), clampd(l, 0.42, 0.56), tint);
}

char *sur_tint_css(const uint8_t accent[3], const uint8_t tint[3]) {
    double lum = 0.2126 * accent[0] + 0.7152 * accent[1] + 0.0722 * accent[2];
    const char *fg = lum > 135.0 ? "#0a0a0f" : "#ffffff";
    return g_strdup_printf(
        "window.sur-window.sur-tinted{background-color:#0a0a0f;"
        "background-image:radial-gradient(circle at 50%% 18%%,rgba(%u,%u,%u,0.38),rgba(10,10,15,0.99) 74%%);}"
        "window.sur-window button.sur-play-button,window.sur-window button.sur-accent-btn{"
        "background-color:rgb(%u,%u,%u);background-image:none;color:%s;border:none;box-shadow:0 6px 18px rgba(0,0,0,0.38);}"
        "window.sur-window button.sur-play-button:hover,window.sur-window button.sur-accent-btn:hover{"
        "background-color:rgba(%u,%u,%u,0.88);background-image:none;color:%s;border:none;}"
        "window.sur-window scale.sur-seek highlight{background-color:rgb(%u,%u,%u);border:none;}"
        "window.sur-window scale.sur-seek slider{background-color:rgb(%u,%u,%u);border:none;}"
        "window.sur-window .sur-toggle-active,window.sur-window .sur-accent-text{color:rgb(%u,%u,%u);}"
        "window.sur-window .sur-mini-bar{background-color:rgba(%u,%u,%u,0.38);background-image:none;}"
        "window.sur-window progressbar.sur-mini-progress progress{background-color:rgb(%u,%u,%u);background-image:none;border:none;}",
        tint[0], tint[1], tint[2],
        accent[0], accent[1], accent[2], fg,
        accent[0], accent[1], accent[2], fg,
        accent[0], accent[1], accent[2],
        accent[0], accent[1], accent[2],
        accent[0], accent[1], accent[2],
        tint[0], tint[1], tint[2],
        accent[0], accent[1], accent[2]);
}

SurArtwork *sur_artwork_from_bytes(const uint8_t *bytes, size_t len, const char *file_uri) {
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    bool ok = gdk_pixbuf_loader_write(loader, bytes, len, NULL);
    ok = gdk_pixbuf_loader_close(loader, NULL) && ok;
    GdkPixbuf *pb = ok ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
    if (!pb) {
        g_object_unref(loader);
        return NULL;
    }
    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(loader);
    if (!oriented) return NULL;

    int w = gdk_pixbuf_get_width(oriented);
    int h = gdk_pixbuf_get_height(oriented);
    if (w <= 0 || h <= 0) {
        g_object_unref(oriented);
        return NULL;
    }
    int side = w < h ? w : h;
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(oriented, (w - side) / 2, (h - side) / 2, side, side);
    GdkPixbuf *scaled = side != 384
        ? gdk_pixbuf_scale_simple(sub, 384, 384, GDK_INTERP_BILINEAR)
        : g_object_ref(sub);
    g_object_unref(sub);
    g_object_unref(oriented);
    if (!scaled) return NULL;

    SurArtwork *art = g_new0(SurArtwork, 1);
    sur_extract_palette(scaled, art->accent, art->tint);
    GBytes *px = gdk_pixbuf_read_pixel_bytes(scaled);
    art->texture = gdk_memory_texture_new(
        gdk_pixbuf_get_width(scaled), gdk_pixbuf_get_height(scaled),
        gdk_pixbuf_get_has_alpha(scaled) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
        px, (gsize)gdk_pixbuf_get_rowstride(scaled));
    g_bytes_unref(px);
    g_object_unref(scaled);
    art->art_uri = g_strdup(file_uri);
    return art;
}

char *sur_find_folder_cover(const char *audio_path) {
    static const char *const NAMES[] = {
        "cover.jpg", "cover.jpeg", "cover.png", "cover.webp",
        "folder.jpg", "folder.jpeg", "folder.png",
        "front.jpg", "front.png", "album.jpg", "album.png"
    };
    char *dir = g_path_get_dirname(audio_path);
    for (size_t i = 0; i < G_N_ELEMENTS(NAMES); i++) {
        char *cand = g_build_filename(dir, NAMES[i], NULL);
        if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
            g_free(dir);
            return cand;
        }
        g_free(cand);
    }
    /* Case-insensitive fallback (e.g. Cover.JPG, Folder.PNG). */
    GDir *d = g_dir_open(dir, 0, NULL);
    if (d) {
        const char *fn;
        while ((fn = g_dir_read_name(d)) != NULL) {
            char *lo = g_ascii_strdown(fn, -1);
            bool matched = false;
            for (size_t i = 0; i < G_N_ELEMENTS(NAMES); i++) {
                if (strcmp(lo, NAMES[i]) == 0) { matched = true; break; }
            }
            g_free(lo);
            if (matched) {
                char *cand = g_build_filename(dir, fn, NULL);
                if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                    g_dir_close(d);
                    g_free(dir);
                    return cand;
                }
                g_free(cand);
            }
        }
        g_dir_close(d);
    }
    g_free(dir);
    return NULL;
}

char *sur_cache_art_bytes(const uint8_t *bytes, size_t len) {
    char *sum = g_compute_checksum_for_data(G_CHECKSUM_SHA256, bytes, len);
    if (!sum) return NULL;
    char *dir = g_build_filename(g_get_user_cache_dir(), "sur", "art", NULL);
    g_mkdir_with_parents(dir, 0755);
    char *name = g_strdup_printf("%s.img", sum);
    char *path = g_build_filename(dir, name, NULL);
    g_free(name);
    g_free(sum);
    if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
        g_file_set_contents(path, (const char *)bytes, (gssize)len, NULL);
        /* Prune cache if it exceeds SUR_MAX_ART_CACHE files */
        GDir *d = g_dir_open(dir, 0, NULL);
        if (d) {
            GArray *entries = g_array_new(FALSE, FALSE, sizeof(TimedPath));
            const char *fn;
            while ((fn = g_dir_read_name(d)) != NULL) {
                char *fp = g_build_filename(dir, fn, NULL);
                struct stat st;
                TimedPath tp = {fp, stat(fp, &st) == 0 ? st.st_mtime : 0};
                g_array_append_val(entries, tp);
            }
            g_dir_close(d);
            if (entries->len > SUR_MAX_ART_CACHE) {
                qsort(entries->data, entries->len, sizeof(TimedPath), cmp_timed_desc);
                for (guint i = SUR_MAX_ART_CACHE; i < entries->len; i++) {
                    TimedPath *tp = &g_array_index(entries, TimedPath, i);
                    remove(tp->path);
                }
            }
            for (guint i = 0; i < entries->len; i++)
                g_free(g_array_index(entries, TimedPath, i).path);
            g_array_unref(entries);
        }
    }
    g_free(dir);
    GFile *f = g_file_new_for_path(path);
    char *uri = g_file_get_uri(f);
    g_object_unref(f);
    g_free(path);
    return uri;
}

GBytes *sur_fetch_url_bytes(const char *url) {
    const char *argv[] = {"curl", "-4", "-fsSL", "--max-time", "8", "--max-filesize", "8388608", url, NULL};
    GSubprocess *proc = g_subprocess_newv(argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
    if (!proc) return NULL;
    GBytes *out = NULL;
    bool ok = g_subprocess_communicate(proc, NULL, NULL, &out, NULL, NULL)
              && g_subprocess_get_successful(proc);
    g_object_unref(proc);
    if (!ok || !out || g_bytes_get_size(out) == 0) {
        g_clear_pointer(&out, g_bytes_unref);
        return NULL;
    }
    return out;
}

/* ── Personal Hero & Public Dynamic 10-Palette Hand-Drawn Vinyl ─────────── */

static const SurVinylPalette VINYL_PALETTES[10] = {
    {{0x26, 0x1F, 0x4D}, {0x12, 0x10, 0x24}, {0xB5, 0x9C, 0xFF}, {0x2B, 0x20, 0x5C}}, /* Midnight Indigo */
    {{0x47, 0x25, 0x1D}, {0x1E, 0x10, 0x0E}, {0xFF, 0xB7, 0x8A}, {0x4A, 0x25, 0x1B}}, /* Warm Terracotta */
    {{0x14, 0x3C, 0x36}, {0x0A, 0x1D, 0x1B}, {0x7C, 0xF2, 0xD2}, {0x15, 0x3D, 0x36}}, /* Deep Emerald */
    {{0x4A, 0x19, 0x31}, {0x1F, 0x0C, 0x17}, {0xFF, 0x92, 0xBE}, {0x4A, 0x1B, 0x33}}, /* Crimson Rose */
    {{0x14, 0x33, 0x47}, {0x0A, 0x18, 0x24}, {0x7C, 0xD6, 0xFF}, {0x16, 0x35, 0x4A}}, /* Ocean Teal */
    {{0x3A, 0x1D, 0x4D}, {0x19, 0x0D, 0x24}, {0xE0, 0x9E, 0xFF}, {0x3C, 0x1F, 0x52}}, /* Royal Plum */
    {{0x1A, 0x29, 0x52}, {0x0C, 0x13, 0x26}, {0x8E, 0xB8, 0xFF}, {0x1B, 0x2B, 0x54}}, /* Cobalt Night */
    {{0x45, 0x30, 0x14}, {0x1E, 0x16, 0x0A}, {0xFF, 0xD0, 0x7A}, {0x47, 0x31, 0x14}}, /* Amber Espresso */
    {{0x21, 0x3D, 0x1C}, {0x0E, 0x1C, 0x0D}, {0xA8, 0xF0, 0x96}, {0x22, 0x3F, 0x1D}}, /* Forest Sage */
    {{0x4D, 0x1E, 0x26}, {0x21, 0x0E, 0x13}, {0xFF, 0x9E, 0x9E}, {0x4D, 0x1F, 0x28}}, /* Sunset Coral */
};

char *sur_personal_hero_path(void) {
    char *p = g_build_filename(g_get_user_data_dir(), "sur", "hero.webp", NULL);
    if (g_file_test(p, G_FILE_TEST_IS_REGULAR)) return p;
    g_free(p);
    return NULL;
}

char *sur_default_vinyl_path(void) {
    char *p1 = g_build_filename(g_get_user_data_dir(), "sur", "default_vinyl.webp", NULL);
    if (g_file_test(p1, G_FILE_TEST_IS_REGULAR)) return p1;
    g_free(p1);
    static const char *const FALLBACKS[] = {
        "/usr/local/share/sur/default_vinyl.webp",
        "/usr/share/sur/default_vinyl.webp",
        "data/sur_default_vinyl.webp",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(FALLBACKS); i++) {
        if (g_file_test(FALLBACKS[i], G_FILE_TEST_IS_REGULAR))
            return g_strdup(FALLBACKS[i]);
    }
    return NULL;
}

void sur_vinyl_palette_for_track(const char *title, const char *artist, SurVinylPalette *out) {
    if (!out) return;
    uint32_t h = 2166136261u;
    bool any = false;
    const char *parts[2] = {title, artist};
    for (int k = 0; k < 2; k++) {
        if (!parts[k]) continue;
        for (const unsigned char *p = (const unsigned char *)parts[k]; *p; p++) {
            unsigned char c = (*p < 0x80) ? (unsigned char)g_ascii_tolower((char)*p) : *p;
            if (g_ascii_isspace((char)c)) continue;
            h ^= c;
            h *= 16777619u;
            any = true;
        }
        h ^= '|';
        h *= 16777619u;
    }
    *out = VINYL_PALETTES[any ? (h % G_N_ELEMENTS(VINYL_PALETTES)) : 0];
}

static GdkTexture *texture_from_pixbuf(GdkPixbuf *pb) {
    if (!pb) return NULL;
    GBytes *px = gdk_pixbuf_read_pixel_bytes(pb);
    GdkTexture *tex = gdk_memory_texture_new(
        gdk_pixbuf_get_width(pb), gdk_pixbuf_get_height(pb),
        gdk_pixbuf_get_has_alpha(pb) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
        px, (gsize)gdk_pixbuf_get_rowstride(pb));
    g_bytes_unref(px);
    return tex;
}

GdkTexture *sur_texture_from_file(const char *path, int max_w, int max_h) {
    if (!path || !path[0]) return NULL;
    GdkPixbuf *pb = (max_w > 0 && max_h > 0)
        ? gdk_pixbuf_new_from_file_at_scale(path, max_w, max_h, TRUE, NULL)
        : gdk_pixbuf_new_from_file(path, NULL);
    if (!pb) return NULL;
    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(pb);
    if (!oriented) return NULL;
    GdkTexture *tex = texture_from_pixbuf(oriented);
    g_object_unref(oriented);
    return tex;
}

SurArtwork *sur_artwork_personal_hero(void) {
    char *hp = sur_personal_hero_path();
    if (!hp) return NULL;
    GdkPixbuf *pb = gdk_pixbuf_new_from_file(hp, NULL);
    if (!pb) {
        g_free(hp);
        return NULL;
    }
    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(pb);
    if (!oriented) {
        g_free(hp);
        return NULL;
    }
    int w = gdk_pixbuf_get_width(oriented);
    int h = gdk_pixbuf_get_height(oriented);
    int side = w < h ? w : h;
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(oriented, (w - side) / 2, 0, side, side);
    GdkPixbuf *scaled = side != 384
        ? gdk_pixbuf_scale_simple(sub, 384, 384, GDK_INTERP_BILINEAR)
        : g_object_ref(sub);
    g_object_unref(sub);
    g_object_unref(oriented);

    GFile *f = g_file_new_for_path(hp);
    char *uri = g_file_get_uri(f);
    g_object_unref(f);
    g_free(hp);

    SurArtwork *art = g_new0(SurArtwork, 1);
    sur_extract_palette(scaled, art->accent, art->tint);
    art->texture = texture_from_pixbuf(scaled);
    art->art_uri = uri;
    g_object_unref(scaled);
    return art;
}

void sur_file_meta_free(SurFileMeta *m) {
    if (!m) return;
    g_free(m->title);
    g_free(m->artist);
    g_clear_object(&m->thumb);
    g_free(m);
}

static GdkTexture *square_thumb_from_bytes(const uint8_t *bytes, size_t len, int target_side) {
    GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
    bool ok = gdk_pixbuf_loader_write(loader, bytes, len, NULL);
    ok = gdk_pixbuf_loader_close(loader, NULL) && ok;
    GdkPixbuf *pb = ok ? gdk_pixbuf_loader_get_pixbuf(loader) : NULL;
    if (!pb) {
        g_object_unref(loader);
        return NULL;
    }
    GdkPixbuf *oriented = gdk_pixbuf_apply_embedded_orientation(pb);
    g_object_unref(loader);
    if (!oriented) return NULL;
    int w = gdk_pixbuf_get_width(oriented);
    int h = gdk_pixbuf_get_height(oriented);
    if (w <= 0 || h <= 0) {
        g_object_unref(oriented);
        return NULL;
    }
    int side = w < h ? w : h;
    GdkPixbuf *sub = gdk_pixbuf_new_subpixbuf(oriented, (w - side) / 2, (h - side) / 2, side, side);
    GdkPixbuf *scaled = gdk_pixbuf_scale_simple(sub, target_side, target_side, GDK_INTERP_BILINEAR);
    g_object_unref(sub);
    g_object_unref(oriented);
    if (!scaled) return NULL;
    GdkTexture *tex = texture_from_pixbuf(scaled);
    g_object_unref(scaled);
    return tex;
}

SurFileMeta *sur_probe_audio_file(const char *path) {
    if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR)) return NULL;
    if (!gst_is_initialized()) gst_init_check(NULL, NULL, NULL);

    SurFileMeta *meta = g_new0(SurFileMeta, 1);
    meta->duration_secs = -1;

    GFile *f = g_file_new_for_path(path);
    char *uri = g_file_get_uri(f);
    g_object_unref(f);

    GstDiscoverer *disc = gst_discoverer_new(3 * GST_SECOND, NULL);
    if (disc) {
        GstDiscovererInfo *info = gst_discoverer_discover_uri(disc, uri, NULL);
        if (info) {
            GstClockTime dur = gst_discoverer_info_get_duration(info);
            if (GST_CLOCK_TIME_IS_VALID(dur) && dur > 0)
                meta->duration_secs = (int64_t)(dur / GST_SECOND);
            const GstTagList *tags = gst_discoverer_info_get_tags(info);
            if (tags) {
                char *val = NULL;
                if (gst_tag_list_get_string(tags, GST_TAG_TITLE, &val) && val && val[0]) {
                    g_strstrip(val);
                    if (val[0]) meta->title = g_strdup(val);
                }
                g_clear_pointer(&val, g_free);
                if (gst_tag_list_get_string(tags, GST_TAG_ARTIST, &val) && val && val[0]) {
                    g_strstrip(val);
                    if (val[0]) meta->artist = g_strdup(val);
                }
                g_clear_pointer(&val, g_free);

                GstSample *sample = NULL;
                if (!gst_tag_list_get_sample(tags, GST_TAG_IMAGE, &sample))
                    gst_tag_list_get_sample(tags, GST_TAG_PREVIEW_IMAGE, &sample);
                if (sample) {
                    GstBuffer *buf = gst_sample_get_buffer(sample);
                    GstMapInfo map;
                    if (buf && gst_buffer_map(buf, &map, GST_MAP_READ)) {
                        meta->thumb = square_thumb_from_bytes(map.data, map.size, 96);
                        gst_buffer_unmap(buf, &map);
                    }
                    gst_sample_unref(sample);
                }
            }
            gst_discoverer_info_unref(info);
        }
        g_object_unref(disc);
    }
    g_free(uri);
    return meta;
}

static GdkPixbuf *load_scaled_vinyl_mask(int size) {
    char *vp = sur_default_vinyl_path();
    if (!vp) return NULL;
    GdkPixbuf *raw = gdk_pixbuf_new_from_file(vp, NULL);
    g_free(vp);
    if (!raw) return NULL;
    GdkPixbuf *with_a = gdk_pixbuf_get_has_alpha(raw) ? g_object_ref(raw) : gdk_pixbuf_add_alpha(raw, FALSE, 0, 0, 0);
    g_object_unref(raw);
    if (!with_a) return NULL;
    GdkPixbuf *scaled = (gdk_pixbuf_get_width(with_a) == size && gdk_pixbuf_get_height(with_a) == size)
        ? g_object_ref(with_a)
        : gdk_pixbuf_scale_simple(with_a, size, size, GDK_INTERP_BILINEAR);
    g_object_unref(with_a);
    return scaled;
}

SurArtwork *sur_artwork_tinted_vinyl(const char *title, const char *artist) {
    const int side = 384;
    GdkPixbuf *mask = load_scaled_vinyl_mask(side);
    if (!mask) return NULL;

    SurVinylPalette pal;
    sur_vinyl_palette_for_track(title, artist, &pal);

    gsize total = (gsize)side * (gsize)side * 4u;
    uint8_t *buf = g_malloc(total);
    const guchar *mp = gdk_pixbuf_read_pixels(mask);
    int mstride = gdk_pixbuf_get_rowstride(mask);
    double cx = side * 0.5, cy = side * 0.45, max_r = side * 0.72;

    for (int y = 0; y < side; y++) {
        const guchar *mrow = mp + y * mstride;
        uint8_t *drow = buf + (size_t)y * (size_t)side * 4u;
        double dy = y - cy;
        for (int x = 0; x < side; x++) {
            double dx = x - cx;
            double t = sqrt(dx * dx + dy * dy) / max_r;
            if (t > 1.0) t = 1.0;
            double br = pal.center[0] + (pal.edge[0] - pal.center[0]) * t;
            double bg = pal.center[1] + (pal.edge[1] - pal.center[1]) * t;
            double bb = pal.center[2] + (pal.edge[2] - pal.center[2]) * t;

            double a = mrow[x * 4 + 3] / 255.0;
            drow[x * 4 + 0] = (uint8_t)llround(br * (1.0 - a) + pal.ink[0] * a);
            drow[x * 4 + 1] = (uint8_t)llround(bg * (1.0 - a) + pal.ink[1] * a);
            drow[x * 4 + 2] = (uint8_t)llround(bb * (1.0 - a) + pal.ink[2] * a);
            drow[x * 4 + 3] = 255;
        }
    }
    g_object_unref(mask);

    GBytes *bytes = g_bytes_new_take(buf, total);
    SurArtwork *art = g_new0(SurArtwork, 1);
    art->texture = gdk_memory_texture_new(side, side, GDK_MEMORY_R8G8B8A8, bytes, (gsize)side * 4u);
    g_bytes_unref(bytes);
    memcpy(art->accent, pal.ink, 3);
    memcpy(art->tint, pal.tint, 3);
    return art;
}

GdkTexture *sur_render_vinyl_badge_texture(const uint8_t ink[3], int size) {
    GdkPixbuf *mask = load_scaled_vinyl_mask(size);
    if (!mask) return NULL;
    gsize total = (gsize)size * (gsize)size * 4u;
    uint8_t *buf = g_malloc(total);
    const guchar *mp = gdk_pixbuf_read_pixels(mask);
    int mstride = gdk_pixbuf_get_rowstride(mask);
    for (int y = 0; y < size; y++) {
        const guchar *mrow = mp + y * mstride;
        uint8_t *drow = buf + (size_t)y * (size_t)size * 4u;
        for (int x = 0; x < size; x++) {
            drow[x * 4 + 0] = ink[0];
            drow[x * 4 + 1] = ink[1];
            drow[x * 4 + 2] = ink[2];
            drow[x * 4 + 3] = mrow[x * 4 + 3];
        }
    }
    g_object_unref(mask);
    GBytes *bytes = g_bytes_new_take(buf, total);
    GdkTexture *tex = gdk_memory_texture_new(size, size, GDK_MEMORY_R8G8B8A8, bytes, (gsize)size * 4u);
    g_bytes_unref(bytes);
    return tex;
}

/* ── Local Wi-Fi Ecosystem Sync & Handoff with Sur for Android ──────────── */

static void json_append_escaped(GString *out, const char *s) {
    g_string_append_c(out, '"');
    if (s) {
        for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
            switch (*p) {
                case '"':  g_string_append(out, "\\\""); break;
                case '\\': g_string_append(out, "\\\\"); break;
                case '\n': g_string_append(out, "\\n");  break;
                case '\r': g_string_append(out, "\\r");  break;
                case '\t': g_string_append(out, "\\t");  break;
                default:
                    if (*p >= 0x20) g_string_append_c(out, (char)*p);
                    break;
            }
        }
    }
    g_string_append_c(out, '"');
}

bool sur_sync_with_phone(const char *base_url, const char *pin, bool handoff, char **out_msg) {
    if (!base_url || !base_url[0] || !pin || !pin[0]) {
        if (out_msg) *out_msg = g_strdup("Usage: sur --sync http://<phone-ip>:8765 --pin <PIN> [--handoff]");
        return false;
    }

    GPtrArray *items = sur_history_load(40, false);
    GString *payload = g_string_new("{\"device\":\"Sur-Desktop\"");

    if (handoff && items) {
        for (guint i = 0; i < items->len; i++) {
            SurHistoryItem *it = g_ptr_array_index(items, i);
            if (it && it->is_online && it->path_or_url && it->path_or_url[0]) {
                g_string_append(payload, ",\"nowPlaying\":{\"title\":");
                json_append_escaped(payload, it->title ? it->title : "Online Track");
                g_string_append(payload, ",\"artist\":");
                json_append_escaped(payload, it->artist_or_sub ? it->artist_or_sub : "");
                g_string_append(payload, ",\"pageUrl\":");
                json_append_escaped(payload, it->path_or_url);
                g_string_append(payload, ",\"isPlaying\":true}");
                break;
            }
        }
    }

    g_string_append(payload, ",\"history\":[");
    bool first = true;
    if (items) {
        for (guint i = 0; i < items->len; i++) {
            SurHistoryItem *it = g_ptr_array_index(items, i);
            if (!it || !it->is_online || !it->path_or_url || !it->path_or_url[0]) continue;
            if (!first) g_string_append_c(payload, ',');
            first = false;
            g_string_append(payload, "{\"id\":");
            char *id = g_strdup_printf("online:%s", it->path_or_url);
            json_append_escaped(payload, id);
            g_free(id);
            g_string_append(payload, ",\"title\":");
            json_append_escaped(payload, it->title ? it->title : "Online Track");
            g_string_append(payload, ",\"artist\":");
            json_append_escaped(payload, it->artist_or_sub ? it->artist_or_sub : "");
            g_string_append(payload, ",\"uri\":\"\",\"isOnline\":true,\"pageUrl\":");
            json_append_escaped(payload, it->path_or_url);
            if (it->thumbnail && it->thumbnail[0]) {
                g_string_append(payload, ",\"artworkUri\":");
                json_append_escaped(payload, it->thumbnail);
            }
            if (it->duration_secs > 0) {
                g_string_append_printf(payload, ",\"durationMs\":%" G_GINT64_FORMAT, it->duration_secs * 1000);
            }
            g_string_append_c(payload, '}');
        }
    }
    g_string_append(payload, "]}");
    if (items) g_ptr_array_unref(items);

    size_t blen = strlen(base_url);
    char *trimmed = g_strndup(base_url, (blen > 0 && base_url[blen - 1] == '/') ? blen - 1 : blen);
    char *endpoint = g_strdup_printf("%s/api/import", trimmed);
    char *pin_hdr = g_strdup_printf("X-Sur-Pin: %s", pin);
    g_free(trimmed);

    const char *argv[] = {
        "curl", "-4", "-fsSL", "--max-time", "12",
        "-X", "POST",
        "-H", "Content-Type: application/json",
        "-H", pin_hdr,
        "--data-binary", "@-",
        endpoint,
        NULL,
    };
    GError *err = NULL;
    GSubprocess *proc = g_subprocess_newv(
        argv,
        G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE,
        &err);
    g_free(endpoint);
    g_free(pin_hdr);

    if (!proc) {
        if (out_msg) *out_msg = g_strdup_printf("Sync failed to launch curl: %s", err ? err->message : "error");
        g_clear_error(&err);
        g_string_free(payload, TRUE);
        return false;
    }

    char *stdout_buf = NULL;
    char *stderr_buf = NULL;
    bool ok = g_subprocess_communicate_utf8(proc, payload->str, NULL, &stdout_buf, &stderr_buf, &err)
              && g_subprocess_get_successful(proc);
    g_object_unref(proc);
    g_string_free(payload, TRUE);

    if (!ok || !stdout_buf || !stdout_buf[0]) {
        if (out_msg) {
            *out_msg = g_strdup_printf("Sync failed (check Wi-Fi & PIN): %s",
                                       (stderr_buf && stderr_buf[0]) ? stderr_buf : (err ? err->message : "connection error"));
        }
        g_clear_error(&err);
        g_free(stdout_buf);
        g_free(stderr_buf);
        return false;
    }
    g_clear_error(&err);
    g_free(stderr_buf);

    /* Save full phone backup JSON (Favorites + Playlists + Play Stats + History) */
    char *dir = g_build_filename(g_get_user_data_dir(), "sur", NULL);
    g_mkdir_with_parents(dir, 0700);
    char *backup_path = g_build_filename(dir, "phone_sync_backup.json", NULL);
    g_file_set_contents(backup_path, stdout_buf, -1, NULL);
    g_free(dir);

    /* Merge incoming online tracks into Desktop Sur history.tsv */
    int imported = 0;
    const char *cursor = stdout_buf;
    while ((cursor = strstr(cursor, "\"pageUrl\"")) != NULL) {
        const char *obj_start = cursor;
        while (obj_start > stdout_buf && *obj_start != '{') obj_start--;
        const char *obj_end = strchr(cursor, '}');
        if (!obj_end) break;
        char *slice = g_strndup(obj_start, (gsize)(obj_end - obj_start + 1));
        char *url = json_extract_string(slice, "pageUrl");
        char *title = json_extract_string(slice, "title");
        char *artist = json_extract_string(slice, "artist");
        char *art = json_extract_string(slice, "artworkUri");
        if (url && sur_looks_like_url(url) && title && title[0]) {
            sur_history_record_online(url, title, artist ? artist : "", -1, art);
            imported++;
        }
        g_free(url);
        g_free(title);
        g_free(artist);
        g_free(art);
        g_free(slice);
        cursor = obj_end + 1;
    }

    char *dev = json_extract_string(stdout_buf, "device");
    if (out_msg) {
        *out_msg = g_strdup_printf("Synced with %s: %d tracks merged · backup saved to %s",
                                   (dev && dev[0]) ? dev : "Sur Android", imported, backup_path);
    }
    g_free(dev);
    g_free(backup_path);
    g_free(stdout_buf);
    return true;
}
