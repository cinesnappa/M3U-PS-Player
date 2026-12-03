#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdint.h>

/* Growable byte buffer */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} Buf;

int   buf_reserve(Buf *b, size_t extra);
int   buf_append(Buf *b, const void *p, size_t n);
int   buf_append_str(Buf *b, const char *s);
void  buf_free(Buf *b);

/* UTF-8 decode one codepoint, advances *s. Returns 0 at end of string. */
uint32_t utf8_next(const char **s);
/* Encode a UTF-16 string (0 terminated) as UTF-8 into out. */
void  utf16_to_utf8(const uint16_t *in, char *out, size_t outsz);
/* Encode UTF-8 into UTF-16 (0 terminated). */
void  utf8_to_utf16(const char *in, uint16_t *out, size_t outcount);

int   str_starts_with_ci(const char *s, const char *prefix);
const char *str_find_ci(const char *hay, const char *needle);
char *str_dup(const char *s);
char *str_ndup(const char *s, size_t n);
void  str_trim_inplace(char *s);
void  url_decode_inplace(char *s);       /* application/x-www-form-urlencoded */
int   read_whole_file(const char *path, char **out, size_t *outlen, size_t maxlen);
int   write_whole_file(const char *path, const void *data, size_t len);

/* Start a thread with a generous stack (the PS4 default is only 64 KB). */
#include <pthread.h>
int   thread_start(pthread_t *t, void *(*fn)(void *), void *arg, size_t stack_bytes);

#endif
