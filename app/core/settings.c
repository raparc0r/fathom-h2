/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#define _DEFAULT_SOURCE   /* getline, strdup (musl, glibc) */
#include "core/settings.h"
#include "core/fsafe.h"

#include <errno.h>
#include <limits.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The file is a few KB. One far over that is not ours as we wrote it (a size
 * damaged on the card: hundreds of MB, and no line break in them, were read
 * into memory at every start): not read, and never saved over. */
#define SETTINGS_MAX (256 * 1024)

/* As many entries, keys and values as long, as the file has: a fixed table
 * once dropped what didn't fit, and the next save erased it from the file. */
typedef struct { char *key, *value; } entry_t;
static entry_t *g_e;
static int g_n, g_cap, g_dirty;
/* The file couldn't be read whole: never saved over. SHORT_READ (a read or an
 * open that failed, an entry that couldn't be held for want of memory) is
 * tried again at each save, and merged once it reads; SHORT_SIZE (far bigger
 * than settings are: damaged) never. */
enum { SHORT_NO, SHORT_READ, SHORT_SIZE };
static int g_short;
static unsigned g_changed_ms;
static unsigned g_retry_ms;  /* after an autosave that failed: no other try sooner than this (0: none failed) */
static char g_path[512];

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    size_t l = strlen(s);
    while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r' || s[l - 1] == '\n')) s[--l] = '\0';
    return s;
}

/* A value that starts or ends with what a read trims (an EQ file named
 * "My EQ .txt"), or that is itself in quotes, is written in quotes, and read
 * back without them; every other value as it is (the file as it always was). */
static int needs_quotes(const char *v)
{
    size_t l = strlen(v);
    if (!l) return 0;
    if (v[0] == ' ' || v[0] == '\t') return 1;
    char e = v[l - 1];
    if (e == ' ' || e == '\t' || e == '\r' || e == '\n') return 1;
    return l >= 2 && v[0] == '"' && e == '"';
}

static char *unquote(char *v)
{
    size_t l = strlen(v);
    if (l < 2 || v[0] != '"' || v[l - 1] != '"') return v;
    v[l - 1] = '\0';
    return v + 1;
}

static int find(const char *key)
{
    for (int i = 0; i < g_n; i++)
        if (!strcmp(g_e[i].key, key)) return i;
    return -1;
}

static void clear(void)
{
    for (int i = 0; i < g_n; i++) free(g_e[i].key), free(g_e[i].value);
    g_n = 0;
}

/* key = value: replaced, or added. 0, or -1 (out of memory: unchanged). */
static int put(const char *key, const char *value)
{
    char *v = strdup(value);
    if (!v) return -1;
    int i = find(key);
    if (i >= 0) { free(g_e[i].value); g_e[i].value = v; return 0; }
    if (g_n == g_cap) {
        int cap = g_cap ? g_cap * 2 : 64;
        entry_t *e = realloc(g_e, (size_t)cap * sizeof *e);
        if (!e) { free(v); return -1; }
        g_e = e, g_cap = cap;
    }
    char *k = strdup(key);
    if (!k) { free(v); return -1; }
    g_e[g_n++] = (entry_t){k, v};
    return 0;
}

/* The file's entries put in the table. Merging (a file that couldn't be read
 * whole at the load, read again), only the keys the table hasn't: those it has
 * were set this session, or read from the file at the load (the same value).
 * (Merging never replaces a value: settings_get's pointers stay good.)
 * SHORT_NO, or what kept it from being read whole. */
static int read_file(const char *path, int merge)
{
    FILE *f = fopen(path, "re");
    if (!f) {
        /* None yet (a first start): the defaults. There but unreadable (the
         * card's reads failing, no memory, no handles): not to be taken for
         * none, or the next save would write a file with only what was set
         * since, over the owner's settings. (Gone when read again: not taken
         * for none either.) */
        return errno == ENOENT && !merge ? SHORT_NO : SHORT_READ;
    }
    struct stat st;
    if (fstat(fileno(f), &st)) {
        fclose(f);
        return SHORT_READ;
    }
    if (st.st_size > SETTINGS_MAX) {
        fclose(f);
        return SHORT_SIZE;
    }
    int got = SHORT_NO;
    char *line = NULL;
    size_t cap = 0;
    int first = 1;
    while (getline(&line, &cap, f) >= 0) {
        /* (a byte-order mark, as Notepad's "UTF-8" saves one: not part of the first key) */
        char *s = trim(first && !strncmp(line, "\xEF\xBB\xBF", 3) ? line + 3 : line);
        first = 0;
        if (!*s || *s == ';' || *s == '#' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = trim(s), *v = unquote(trim(eq + 1));
        if (!*k || (merge && find(k) >= 0)) continue;
        if (put(k, v)) got = SHORT_READ;
    }
    /* Ended by a read that failed (the card, no memory for a line), not by
     * the file's end: what was read is not all of it, so it is not saved over. */
    if (ferror(f) || !feof(f)) got = SHORT_READ;
    free(line);
    fclose(f);
    return got;
}

int settings_load(const char *path)
{
    snprintf(g_path, sizeof g_path, "%s", path);
    clear();
    g_dirty = 0;
    g_retry_ms = 0;
    g_short = read_file(path, 0);
    if (g_short) fprintf(stderr, "settings: %s couldn't be %s: changes not saved until it can\n", path,
                         g_short == SHORT_SIZE ? "used (far too big)" : "read");
    return 0;
}

/* A file that couldn't be read whole at the load: read again, and merged.
 * 0 once it has been (or it was all along). */
static int read_again(void)
{
    if (g_short != SHORT_READ || !g_path[0]) return g_short ? -1 : 0;
    if (read_file(g_path, 1)) return -1;
    g_short = SHORT_NO;
    fprintf(stderr, "settings: %s read now: saved as usual\n", g_path);
    return 0;
}

int settings_unsaved(void)
{
    read_again();
    return g_short != SHORT_NO;
}

const char *settings_get(const char *key, const char *def)
{
    int i = find(key);
    return i >= 0 ? g_e[i].value : def;
}

long long settings_get_i64(const char *key, long long def)
{
    const char *v = settings_get(key, NULL);
    if (!v || !*v) return def;
    char *end;
    errno = 0;
    long long n = strtoll(v, &end, 10);
    return *end || errno ? def : n;
}

int settings_get_int(const char *key, int def)
{
    long long n = settings_get_i64(key, def);
    return n >= INT_MIN && n <= INT_MAX ? (int)n : def;
}

void settings_set(const char *key, const char *value)
{
    int i = find(key);
    if (i >= 0 && !strcmp(g_e[i].value, value)) return;
    if (put(key, value)) return;
    g_dirty = 1;
    g_changed_ms = 0;   /* settings_autosave() starts its quiet period from here */
}

int settings_replace(const char *prefix, const char *from, const char *to)
{
    size_t pl = strlen(prefix);
    int changed = 0;
    for (int i = 0; i < g_n; i++) {
        if (strncmp(g_e[i].key, prefix, pl) || strcmp(g_e[i].value, from)) continue;
        char *v = strdup(to);
        if (!v) continue;
        free(g_e[i].value);
        g_e[i].value = v;
        changed++;
    }
    if (changed) {
        g_dirty = 1;
        g_changed_ms = 0;
    }
    return changed;
}

void settings_set_int(const char *key, int value) { settings_set_i64(key, value); }

void settings_set_i64(const char *key, long long value)
{
    char v[24];
    snprintf(v, sizeof v, "%lld", value);
    settings_set(key, v);
}

int settings_save(void)
{
    if (!g_dirty || !g_path[0]) return 0;
    if (read_again()) return -1;
    char tmp[600];
    if (file_tmp_name(tmp, sizeof tmp, g_path)) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    fprintf(f, "; Fathom settings. Edit with the player off; unknown keys are kept.\n");
    for (int i = 0; i < g_n; i++)
        fprintf(f, needs_quotes(g_e[i].value) ? "%s = \"%s\"\n" : "%s = %s\n", g_e[i].key, g_e[i].value);
    if (file_commit(f, 1, tmp, g_path)) return -1;
    g_dirty = 0;
    g_retry_ms = 0;
    return 0;
}

int settings_reset(void)
{
    clear();
    g_dirty = 1;
    g_short = 0;
    return settings_save();
}

/* A save that fails (a full card, one gone read-only) is not tried again at
 * every tick: a file made and removed on the UI thread each second, for good.
 * The quiet period starts again, and is this long at least. */
#define SAVE_RETRY_MS 30000u

void settings_autosave(unsigned now_ms, unsigned quiet_ms)
{
    if (!g_dirty) return;
    if (!g_changed_ms) { g_changed_ms = now_ms ? now_ms : 1; return; }
    if (now_ms - g_changed_ms < (quiet_ms > g_retry_ms ? quiet_ms : g_retry_ms)) return;
    if (settings_save()) {
        g_changed_ms = now_ms ? now_ms : 1;
        g_retry_ms = SAVE_RETRY_MS;
    }
}
