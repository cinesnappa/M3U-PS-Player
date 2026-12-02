#ifndef M3U_H
#define M3U_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t name;   /* offsets into Playlist.arena */
    uint32_t url;
    uint32_t logo;
    uint16_t group;  /* index into Playlist.groups */
    uint16_t flags;
} Channel;

typedef struct {
    uint32_t name;   /* offset into arena */
    int      count;
} Group;

typedef struct {
    char    *arena;
    size_t   arena_len, arena_cap;
    Channel *ch;
    int      count, ch_cap;
    Group   *groups;
    int      group_count, group_cap;
    char     title[256];
} Playlist;

enum {
    M3U_OK = 0,
    M3U_IS_STREAM = 1,     /* text is an HLS media/master playlist: play URL directly */
    M3U_EMPTY = -1,
    M3U_NOMEM = -2
};

/* Parse playlist text. base is the playlist location (URL or file path) used to
 * resolve relative entries; may be NULL. */
int  m3u_parse(Playlist *pl, const char *text, size_t len, const char *base);
/* Build a one channel playlist for a direct stream URL. */
int  m3u_single(Playlist *pl, const char *url, const char *name);
void m3u_free(Playlist *pl);

static inline const char *pl_str(const Playlist *pl, uint32_t off) { return pl->arena + off; }

/* Detects whether text is an HLS stream (rather than a channel list) */
int  m3u_looks_like_hls(const char *text, size_t len);

#endif
