#ifndef APP_H
#define APP_H

#define APP_VERSION "1.00"

int  app_init(void);
void app_frame(void);      /* one iteration of the main loop */
int  app_needs_redraw(void);

#endif
