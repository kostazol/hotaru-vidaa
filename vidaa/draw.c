/* vidaa/draw.c - software UI. All geometry uses a 1280x720 design grid. */
#include "hotaru.h"
#include "version.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned pos; int x, y, w, h, advance; } Glyph;
typedef struct { unsigned color, n; } Run;
#include "resources.h"

enum { BG = 0x0b172b, TILE = 0x1b304a, FOCUS = 0x81f5ce, INK = 0xf2f6ff, MUTED = 0xb4c9df, AMBER = 0xffc686 };
enum { BODY, LABEL, TITLE, HERO };
static int g_w, g_h;
static uint32_t *g_pixels;

static int px(int x) { return x * g_w / 1280; }

static void box(int x, int y, int w, int h, int r, unsigned color) {
    int width = px(w), height = px(h), radius = px(r);
    for (int j = 0; j < height; j++) {
        int dy = j < radius ? radius - j : j >= height - radius ? j - height + radius + 1 : 0;
        int inset = 0;
        while ((radius-inset)*(radius-inset) + dy*dy > radius*radius) ++inset;
        uint32_t *row = g_pixels + (px(y)+j)*g_w + px(x);
        for (int i = inset; i < width-inset; ++i) row[i] = 0xff000000u | color;
    }
}

static const Glyph *next_char(const char **s, int font) {
    const unsigned char *p = (const unsigned char *)*s;
    int c = *p++;
    if (c >= 192) {
        int n = c >= 224 ? 2 : 1;
        c &= n == 1 ? 31 : 15;
        while (n-- && *p) c = (c << 6) + (*p++ & 63);
    }
    *s = (const char *)p;
    int i = c >= 32 && c <= 126 ? c-32 : c >= 1040 && c <= 1103 ? 95+c-1040 :
            c == 1025 ? 159 : c == 1105 ? 160 : c == 8226 ? 161 : '?' - 32;
    return &glyphs[((g_w == 1920 ? 4 : 0) + font)*162 + i];
}

static int measure(const char *s, int font) {
    int w = 0;
    while (*s) w += next_char(&s, font)->advance;
    return w;
}

static void text(int x, int baseline, int width, int font, unsigned color, const char *s, bool center) {
    int limit = px(width), len = measure(s, font);
    while (font > BODY && len > limit) len = measure(s, --font);
    int left = px(x) + (center ? (limit-len)/2 : 0);
#ifdef HOTARU_LAYOUT_TEST
    if (len > limit || left < 0 || left + len > g_w) {
        fprintf(stderr, "Overflow %d/%d: %s\n", len, limit, s);
        abort();
    }
#endif
    while (*s) {
        const Glyph *a = next_char(&s, font);
        for (int j = 0; j < a->h; ++j) {
            int y = px(baseline) + a->y + j;
            for (int i = 0; i < a->w; ++i) {
                int col = left + a->x + i;
                if ((unsigned)col >= (unsigned)g_w || (unsigned)y >= (unsigned)g_h) continue;
                unsigned alpha = atlas[a->pos + j*a->w+i];
                if (!alpha) continue;
                uint32_t *dst = g_pixels + y*g_w + col;
                uint32_t rgb = 0xff000000u;
                for (int k = 0; k < 24; k += 8)
                    rgb |= ((((color >> k)&255)*alpha + ((*dst >> k)&255)*(255-alpha))/255) << k;
                *dst = rgb;
            }
        }
        left += a->advance;
    }
}

static void button(int x, int y, int w, int h, bool active, const char *s) {
    if (active) box(x-5, y-5, w+10, h+10, 17, FOCUS);
    if (active) box(x-3, y-3, w+6, h+6, 15, BG);
    box(x, y, w, h, 12, active ? FOCUS : TILE);
    text(x+10, y+h/2+8, w-20, LABEL, active ? BG : INK, s, true);
}

static const char *const notes[][2] = {
    [HINT] = {"Включите дистанционную игру на PS5.", "Enable Remote Play on your PS5."},
    [NO_REPLY] = {"Нет ответа. Введите локальный IP консоли.", "No reply. Enter the local IP of your PS5."},
    [ASLEEP] = {"Включите PS5, чтобы связать устройства.", "Turn on your PS5 to pair it."},
    [NETWORK] = {"Проверьте подключение к локальной сети.", "Check your local network connection."},
    [INVALID] = {"Проверьте введённое значение.", "Check the entered value."},
    [FAILED] = {"Нет связи или код устарел. Повторите попытку.", "No reply or expired code. Please try again."},
    [LINKED] = {"Устройства связаны. Можно играть.", "Paired. Ready to play."},
    [OFFLINE] = {"Проверьте сеть и питание PS5.", "Check your network and PS5 power."},
    [NO_VIDEO] = {"Видеопоток недоступен. Сеанс завершён.", "Video unavailable. Session ended."},
    [NO_STORE] = {"Настройки действуют до выхода.", "Settings apply until you exit."},
    [NO_DECODER] = {"Видеодекодер занят или недоступен.", "Video decoder busy or unavailable."},
    [TRY_PIN] = {"Код входа не принят. Попробуйте снова.", "Passcode rejected. Please try again."},
    [LINK_TEMP] = {"Сопряжение действует до выхода.", "Pairing applies until you exit."},
    [CLEARED] = {"Сопряжение удалено.", "Pairing removed."},
    [FOUND] = {"Консоль найдена.", "Console found."},
    [CANNOT_SAVE] = {"Не удалось обновить сохранённые данные.", "Could not update the saved data."},
    [AWAKE] = {"Консоль включена. Выберите Играть.", "Already awake. Select Play."},
    [WRONG_HOST] = {"Другая консоль по этому IP. Проверьте адрес.", "Different PS5 at this IP. Check the address."},
    [CHECK_PAIR] = {"Нет сеанса. Проверьте сеть и привязку PS5.", "No session. Check the network and pairing."},
    [WOKE] = {"Запрос отправлен. Подождите и выберите Играть.", "Request sent. Wait, then select Play."}
};

static void gamepad(void) {
    const Run *r = g_w == 1920 ? controller1 : controller0;
    unsigned remaining = r->n;
    for (int y = 0; y < px(380); y++) {
        uint32_t *row = g_pixels + (px(150)+y)*g_w+px(667);
        for (int x = 0; x < px(500); x++) {
            if (!remaining) remaining = (++r)->n;
            row[x] = r->color | 0xff000000u;
            --remaining;
        }
    }
}

#define TR(ru, en) (english ? (en) : (ru))
static void home(const Model *m, bool english) {
    bool paired = m->settings.paired;
    const char *controls[] = {
        paired ? TR("Играть", "Play") : TR("Найти PS5", "Find PS5"),
        paired ? TR("Разбудить PS5", "Wake PS5") : TR("Ввести IP вручную", "Enter IP manually"),
        TR("Язык   /   English", "Language   /   Русский"),
        TR("Забыть консоль", "Forget console"), TR("Связать заново", "Pair again")};
    gamepad();
    text(80, 196, 570, HERO, INK, paired ? TR("Ваша PS5", "Your PS5") : TR("Подключить PS5", "Connect PS5"), false);
    const char *status = paired && m->notice == HINT ? m->settings.pair.ip : notes[m->notice][english];
    char summary[128];
    if (m->notice == NO_REPLY && m->searched) {
        snprintf(summary, sizeof summary, TR("Нет ответа. Запросов по IP: %u", "No reply. Direct requests: %u"), m->searched);
        status = summary;
    }
    if (paired && m->notice == ASLEEP) status = TR("PS5 в режиме покоя. Разбудите консоль.", "Your PS5 is in rest mode. Select Wake PS5.");
    text(80, 243, 577, BODY, m->notice == HINT ? MUTED : AMBER, status, false);
    for (int i = 0; i < (paired ? 5 : 3); i++) {
        int h = paired ? 51 : 66;
        button(82, 288+i*(h+15), 480, h, i == m->focus, controls[i]);
    }
    text(647, 562, 540, BODY, MUTED, TR("Локальная сеть   /   720p   /   60 кадров/с", "Local network   /   720p   /   60 fps"), true);
}

static void form(const Model *m, bool english) {
    bool address = m->page == ADDRESS, account = m->page == ACCOUNT, pin = m->page == PIN;
    const char *heading = address ? TR("Адрес PS5", "PS5 address") : account ? "PSN Account ID" :
                          pin ? TR("Код сопряжения", "Pairing code") : TR("Код входа", "Login passcode");
    text(80, 206, 620, HERO, INK, heading, false);
    const char *first = address ? TR("Нужен IPv4 из вашей домашней сети.", "Use an IPv4 address on your home network.") :
        account ? TR("Введите числовой идентификатор аккаунта.", "Enter the decimal ID of your PSN account.") :
        pin ? TR("На PS5 откройте Настройки > Система >", "On PS5, open Settings > System >") :
        TR("Введите четыре цифры для входа в профиль.", "Enter your four-digit console login passcode.");
    const char *second = address ? TR("На PS5 откройте Настройки > Сеть.", "On PS5, open Settings > Network.") :
        account ? TR("Сетевое имя и пароль здесь не нужны.", "Your online name and password are not needed.") :
        pin ? TR("Дистанционная игра > Связать устройство.", "Remote Play > Link Device.") : "";
    text(80, 268, 643, BODY, MUTED, first, false);
    text(80, 303, 643, BODY, MUTED, second, false);
    char masked[65] = "";
    size_t n = strlen(m->digits);
    for (size_t i = 0; i < n; ++i) strcat(masked, "•");
    const char *placeholder = address ? "___ . ___ . ___ . ___" : account ? TR("До 20 цифр", "Up to 20 digits") :
                              pin ? TR("8 цифр", "8 digits") : TR("4 цифры", "4 digits");
    box(80, 355, 618, 81, 13, TILE);
    text(100, 406, 578, TITLE, n ? INK : MUTED, !n ? placeholder : address || account ? m->digits : masked, false);
    if (m->notice != HINT)
        text(80, 488, 644, BODY, m->notice == FOUND ? FOCUS : AMBER, notes[m->notice][english], false);
    else if (address)
        text(80, 488, 644, BODY, MUTED,
             TR("Цифры на пульте, OK после каждой группы.", "Use remote digits and press OK after each group."), false);
    if (m->target.ip[0] && !address) text(80, 552, 615, LABEL, FOCUS, m->target.ip, false);
    for (int i = 0; i < 12; ++i) {
        char digit[2] = {"123456789.0X"[i],0};
        const char *key = i == 11 ? "<" : i == 9 && !address ? "C" : digit;
        button(790 + (i%3)*137, 159 + (i/3)*86, 119, 68, m->focus == i, key);
    }
    button(790, 507, 393, 68, m->focus == 12, pin || m->page == LOGIN ? TR("Подтвердить", "Confirm") : TR("Далее", "Next"));
}

void vidaa_draw(const Model *m, uint32_t *pixels, int width, int height) {
    bool english = m->settings.english;
    g_pixels = pixels;
    g_w = width;
    g_h = height;
    if (m->page == PLAYING) {
        memset(pixels, 0, (size_t)width*height*4);
        return;
    }
    box(0, 0, 1280, 720, 0, BG);
    box(80, 63, 30, 10, 3, FOCUS);
    box(90, 53, 10, 30, 3, FOCUS);
    box(117, 60, 10, 10, 5, INK);
    box(130, 70, 10, 10, 5, INK);
    text(155, 78, 640, TITLE, INK, VIDAA_NAME, false);
    text(890, 76, 310, BODY, MUTED, TR("Для VIDAA", "For VIDAA"), true);
    box(80, 110, 1120, 2, 0, TILE);
    if (m->page == HOME) home(m, english);
    else if (m->page == FORGET) {
        text(100, 285, 1080, HERO, INK, TR("Забыть эту PS5?", "Forget this PS5?"), true);
        text(100, 345, 1080, LABEL, MUTED, TR("Для подключения понадобится новый код.", "You will need a new pairing code."), true);
        button(280, 420, 345, 68, !m->focus, TR("Отмена", "Cancel"));
        button(655, 420, 345, 68, m->focus, TR("Забыть", "Forget"));
    } else if (m->page == SCANNING || m->page == CONNECTING || m->page == LINKING || m->page == VERIFYING) {
        const char *msg = m->page == SCANNING ? TR("Поиск PS5 в сети...", "Looking for PS5...") :
                          m->page == VERIFYING ? TR("Проверка PS5...", "Checking PS5...") :
                          m->page == LINKING ? TR("Сопряжение с PS5...", "Pairing with PS5...") :
                          TR("Подключение...", "Connecting...");
        text(80, 330, 1120, HERO, FOCUS, msg, true);
        char progress[160];
        const char *hint = TR("Назад для отмены", "Press Back to cancel");
        if (m->page == SCANNING && m->searched) {
            snprintf(progress, sizeof progress, TR("Адресных запросов: %u     Назад для отмены",
                                                   "Direct requests: %u     Press Back to cancel"), m->searched);
            hint = progress;
        }
        text(80, 404, 1120, LABEL, MUTED, hint, true);
    } else form(m, english);
    box(80, 629, 1120, 2, 0, TILE);
    text(80, 673, 1120, BODY, MUTED, m->page == HOME ?
        TR("Стрелки   Выбор         OK   Открыть         Назад   Выход", "Arrows   Navigate         OK   Select         Back   Exit") :
        TR("Стрелки   Выбор         OK   Подтвердить         Назад   Вернуться", "Arrows   Navigate         OK   Confirm         Back   Return"), false);
}
