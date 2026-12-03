#ifndef HTTPD_H
#define HTTPD_H

/* Tiny web server the phone talks to after scanning the QR code. */
/* Phone Xtream logins arrive as XTREAM_MARK "server\nuser\npass" */
#define XTREAM_MARK "\x1EXTREAM\n"

int  httpd_start(void);            /* starts background thread; returns port or 0 */
int  httpd_port(void);
/* If the phone sent something new, returns 1 and hands over a malloc'd string. */
int  httpd_take(char **text);
/* Handle one already-read HTTP request (used by tests). Returns malloc'd response. */
char *httpd_handle_request(const char *req, int reqlen, int *resp_len);

#endif
