#ifndef PROXY_H
#define PROXY_H

#include <stddef.h>

/* Stream relay: the PS4 video player fetches http://127.0.0.1:PORT/r/N.ext
 * and the app fetches the real address itself (following redirects, using the
 * user agent that worked for the playlist, https->http fallback). HLS
 * playlists are rewritten so every segment also goes through the relay. */
int   proxy_start(void);                                  /* returns port or 0 */
int   proxy_url(const char *upstream, char *out, size_t n); /* 1 on success */
void  proxy_new_session(void);                            /* clear the log for a new channel */
const char *proxy_debug(void);                            /* recent requests, for the info overlay */

/* exposed for tests */
char *proxy_rewrite_playlist(const char *text, size_t len, const char *final_url, size_t *out_len);
void  proxy_resolve(const char *base, const char *ref, char *out, size_t n);

#endif
