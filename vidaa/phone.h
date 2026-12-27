/* vidaa/phone.h - One-shot nickname entry while the phone QR screen is visible. */
#pragma once
#include <stdbool.h>

typedef enum { PHONE_WAIT, PHONE_READY, PHONE_ERROR } PhoneResult;
bool phone_begin(const char *console_ip, bool english, char url[128]);
PhoneResult phone_poll(char name[17]);
/* Call on timeout, loss of app focus or leaving the QR screen. */
void phone_close(void);
