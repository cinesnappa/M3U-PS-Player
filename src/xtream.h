#ifndef XTREAM_H
#define XTREAM_H

#include <stddef.h>

/* Many IPTV links are "Xtream Codes" style:
 *   http://host:port/get.php?username=U&password=P&type=m3u_plus&output=ts
 * When the provider won't hand out the M3U file, the same account can be read
 * through player_api.php (the way IPTV Smarters / TiviMate log in). */

typedef struct {
    char base[512];   /* "http://host:port/" */
    char user[256];
    char pass[256];
} XtreamLogin;

/* Returns 1 if url looks like an Xtream get.php / player_api.php link. */
int   xtream_from_url(const char *url, XtreamLogin *x);
void  xtream_api_url(const XtreamLogin *x, const char *action, char *out, size_t n);
/* Turn get_live_categories + get_live_streams JSON into M3U text (malloc'd). */
char *xtream_to_m3u(const XtreamLogin *x, const char *cats, size_t cats_len,
                    const char *streams, size_t streams_len, size_t *out_len, int *count);

#endif
