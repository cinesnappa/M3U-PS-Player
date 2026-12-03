#include "util.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int buf_reserve(Buf *b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return 1;
    size_t ncap = b->cap ? b->cap : 4096;
    while (ncap < b->len + extra + 1) ncap *= 2;
    char *n = (char *)realloc(b->data, ncap);
    if (!n) return 0;
    b->data = n;
    b->cap = ncap;
    return 1;
}

int buf_append(Buf *b, const void *p, size_t n) {
    if (!buf_reserve(b, n)) return 0;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    b->data[b->len] = 0;
    return 1;
}

int buf_append_str(Buf *b, const char *s) { return buf_append(b, s, strlen(s)); }

void buf_free(Buf *b) {
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

uint32_t utf8_next(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    uint32_t c = s[0];
    if (c == 0) return 0;
    if (c < 0x80) { *ps += 1; return c; }
    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *ps += 2;
        return ((c & 0x1F) << 6) | (s[1] & 0x3F);
    }
    if ((c & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *ps += 3;
        return ((c & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
    }
    if ((c & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *ps += 4;
        return ((c & 0x07) << 18) | ((s[1] & 0x3F) << 12) | ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
    }
    *ps += 1; /* invalid byte: show as replacement */
    return 0xFFFD;
}

static size_t utf8_put(char *out, size_t pos, size_t outsz, uint32_t c) {
    char tmp[4];
    size_t n;
    if (c < 0x80) { tmp[0] = (char)c; n = 1; }
    else if (c < 0x800) { tmp[0] = (char)(0xC0 | (c >> 6)); tmp[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
    else if (c < 0x10000) {
        tmp[0] = (char)(0xE0 | (c >> 12)); tmp[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (c & 0x3F)); n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (c >> 18)); tmp[1] = (char)(0x80 | ((c >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((c >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (c & 0x3F)); n = 4;
    }
    if (pos + n + 1 > outsz) return pos;
    memcpy(out + pos, tmp, n);
    return pos + n;
}

void utf16_to_utf8(const uint16_t *in, char *out, size_t outsz) {
    size_t pos = 0;
    if (outsz == 0) return;
    while (*in) {
        uint32_t c = *in++;
        if (c >= 0xD800 && c <= 0xDBFF && *in >= 0xDC00 && *in <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (*in++ - 0xDC00);
        }
        size_t np = utf8_put(out, pos, outsz, c);
        if (np == pos) break;
        pos = np;
    }
    out[pos] = 0;
}

void utf8_to_utf16(const char *in, uint16_t *out, size_t outcount) {
    size_t pos = 0;
    if (outcount == 0) return;
    uint32_t c;
    while ((c = utf8_next(&in)) != 0 && pos + 2 < outcount) {
        if (c >= 0x10000) {
            c -= 0x10000;
            out[pos++] = (uint16_t)(0xD800 + (c >> 10));
            out[pos++] = (uint16_t)(0xDC00 + (c & 0x3FF));
        } else {
            out[pos++] = (uint16_t)c;
        }
    }
    out[pos] = 0;
}

int str_starts_with_ci(const char *s, const char *prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

const char *str_find_ci(const char *hay, const char *needle) {
    if (!*needle) return hay;
    for (; *hay; hay++) {
        if (str_starts_with_ci(hay, needle)) return hay;
    }
    return NULL;
}

char *str_ndup(const char *s, size_t n) {
    char *r = (char *)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, s, n);
    r[n] = 0;
    return r;
}

char *str_dup(const char *s) { return s ? str_ndup(s, strlen(s)) : NULL; }

void str_trim_inplace(char *s) {
    size_t n = strlen(s);
    size_t a = 0;
    while (a < n && isspace((unsigned char)s[a])) a++;
    while (n > a && isspace((unsigned char)s[n - 1])) n--;
    if (a) memmove(s, s + a, n - a);
    s[n - a] = 0;
}

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

void url_decode_inplace(char *s) {
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '+') { *w++ = ' '; continue; }
        if (*r == '%' && hexval(r[1]) >= 0 && hexval(r[2]) >= 0) {
            *w++ = (char)(hexval(r[1]) * 16 + hexval(r[2]));
            r += 2;
            continue;
        }
        *w++ = *r;
    }
    *w = 0;
}

int read_whole_file(const char *path, char **out, size_t *outlen, size_t maxlen) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    Buf b = {0};
    const size_t TMP = 65536;
    char *tmp = (char *)malloc(TMP);
    if (!tmp) { fclose(f); return 0; }
    size_t n;
    while ((n = fread(tmp, 1, TMP, f)) > 0) {
        if (b.len + n > maxlen || !buf_append(&b, tmp, n)) {
            fclose(f);
            free(tmp);
            buf_free(&b);
            return 0;
        }
    }
    free(tmp);
    fclose(f);
    if (!b.data) buf_append(&b, "", 0);
    *out = b.data;
    *outlen = b.len;
    return 1;
}

int write_whole_file(const char *path, const void *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    size_t w = fwrite(data, 1, len, f);
    fclose(f);
    return w == len;
}

int thread_start(pthread_t *t, void *(*fn)(void *), void *arg, size_t stack_bytes) {
    pthread_attr_t a;
    if (pthread_attr_init(&a) != 0) return pthread_create(t, NULL, fn, arg);
    pthread_attr_setstacksize(&a, stack_bytes);
    int r = pthread_create(t, &a, fn, arg);
    pthread_attr_destroy(&a);
    return r;
}
