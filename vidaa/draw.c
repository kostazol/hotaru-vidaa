/* vidaa/draw.c - software UI. All geometry uses a 1280x720 design grid. */
#include "hotaru.h"
#include "version.h"
#include "../src/vendor/qrcodegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned pos; int x, y, w, h, advance; } Glyph;
#include "resources.h"

enum { BG = 0x0b172b, TILE = 0x1b304a, FOCUS = 0x81f5ce, INK = 0xf2f6ff, MUTED = 0xb4c9df, AMBER = 0xffc686 };
enum { BODY, LABEL, TITLE, HERO, DISPLAY, FONT_COUNT };
static int g_w, g_h, g_stride;
static uint32_t *g_pixels;

static int px(int x) { return x * g_w / 1280; }

static void box(int x, int y, int w, int h, int r, unsigned color) {
    int width = px(w), height = px(h), radius = px(r);
    for (int j = 0; j < height; j++) {
        int dy = j < radius ? radius - j : j >= height - radius ? j - height + radius + 1 : 0;
        int inset = 0;
        while ((radius-inset)*(radius-inset) + dy*dy > radius*radius) ++inset;
        uint32_t *row = g_pixels + (px(y)+j)*g_stride + px(x);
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
    return &glyphs[((g_w == 1920 ? FONT_COUNT : 0) + font)*162 + i];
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
                uint32_t *dst = g_pixels + y*g_stride + col;
                uint32_t rgb = 0xff000000u;
                for (int k = 0; k < 24; k += 8)
                    rgb |= ((((color >> k)&255)*alpha + ((*dst >> k)&255)*(255-alpha))/255) << k;
                *dst = rgb;
            }
        }
        left += a->advance;
    }
}

static void button_frame(int x, int y, int w, int h, bool active) {
    if (active) box(x-5, y-5, w+10, h+10, 17, FOCUS);
    if (active) box(x-3, y-3, w+6, h+6, 15, BG);
    box(x, y, w, h, 12, active ? FOCUS : TILE);
}

static void button(int x, int y, int w, int h, bool active, const char *s) {
    button_frame(x, y, w, h, active);
    text(x+10, y+h/2+8, w-20, LABEL, active ? BG : INK, s, true);
}

static const char *const notes[][2] = {
    [HINT] = {"Включите дистанционную игру на консоли.", "Enable Remote Play on your console."},
    [NO_REPLY] = {"Нет ответа. Введите локальный IP консоли.", "No reply. Enter your console's local IP."},
    [ASLEEP] = {"Включите консоль для привязки.", "Turn on your console to pair it."},
    [NETWORK] = {"Проверьте подключение к локальной сети.", "Check your local network connection."},
    [INVALID] = {"Проверьте введённое значение.", "Check the entered value."},
    [FAILED] = {"Нет связи или код устарел. Повторите попытку.", "No reply or expired code. Please try again."},
    [LINKED] = {"Привязка сохранена. Можно играть.", "Pairing saved. Ready to play."},
    [OFFLINE] = {"Проверьте сеть и питание консоли.", "Check the network and console power."},
    [NO_VIDEO] = {"Видеопоток недоступен. Сеанс завершён.", "Video unavailable. Session ended."},
    [NO_STORE] = {"Настройки действуют до выхода.", "Settings apply until you exit."},
    [NO_DECODER] = {"Видео не запустилось. Откройте диагностику.", "Video startup failed. Open Diagnostics."},
    [TRY_PIN] = {"Код входа не принят. Попробуйте снова.", "Passcode rejected. Please try again."},
    [LINK_TEMP] = {"Сопряжение действует до выхода.", "Pairing applies until you exit."},
    [CLEARED] = {"Сопряжение удалено.", "Pairing removed."},
    [SIGNED_OUT] = {"Все сеансы PSN на ТВ завершены.", "Signed out of all PSN accounts on this TV."},
    [FOUND] = {"Консоль найдена.", "Console found."},
    [CANNOT_SAVE] = {"Не удалось обновить сохранённые данные.", "Could not update the saved data."},
    [AWAKE] = {"Консоль включена. Выберите Играть.", "Already awake. Select Play."},
    [WRONG_HOST] = {"Другая консоль по этому IP. Проверьте адрес.", "Wrong console. Check the IP address."},
    [CHECK_PAIR] = {"Нет сеанса. Проверьте сеть и привязку.", "No session. Check the network and pairing."},
    [WOKE] = {"Запрос отправлен. Подождите и выберите Играть.", "Request sent. Wait, then select Play."},
    [BAD_NAME] = {"Начните с буквы. Допустимы A-Z, 0-9, - и _.", "Start with a letter. Use A-Z, 0-9, - and _."},
    [NO_NAME] = {"Проверьте ник и видимость профиля.", "Check the name and profile visibility."},
    [LOOKUP_FAILED] = {"Поиск недоступен. Войдите в PSN по QR.", "Lookup offline. Sign in to PSN via QR."},
    [PHONE_FAILED] = {"Проверьте подключение ТВ к сети.", "Check your TV's network connection."},
    [QR_EXPIRED] = {"Время истекло. Откройте новый QR-код.", "Time is up. Open a new QR code."},
    [PHONE_RECEIVED] = {"Проверьте ник и нажмите \"Найти\".", "Check the username and select Find."},
    [SIGNIN_FAILED] = {"Не удалось войти. Повторите вход в PSN.", "Sign-in failed. Sign in to PSN again."},
    [BAD_CODE] = {"Проверьте код и регистр букв.", "Check the code and letter case."},
    [ADDRESS_UPDATED] = {"IP обновлён. Привязка сохранена.", "IP address updated. Pairing kept."},
    [WAKE_TIMEOUT] = {"Пробуждение не подтверждено.", "Could not confirm wake-up."},
    [BUSY_CONSOLE] = {"Консоль занята. Завершите другой сеанс.", "Console busy. End the other session."},
    [REFUSED] = {"Подключение отклонено. Проверьте настройки.", "Connection refused. Check console settings."},
    [INCOMPATIBLE] = {"Версии Remote Play несовместимы.", "Remote Play versions are incompatible."},
    [TIMED_OUT] = {"Время ожидания истекло. Проверьте сеть.", "Connection timed out. Check the network."},
    [REST_FAILED] = {"Не удалось включить режим покоя.", "Could not put the console in rest mode."},
    [REST_SENT] = {"Отправлен запрос на переход в режим покоя.", "Rest mode requested."},
    [REST_CONFIRMED] = {"Консоль перешла в режим покоя.", "Console is now in rest mode."},
    [REST_TIMEOUT] = {"Режим покоя не подтверждён.", "Rest mode not confirmed. Check your console."},
    [WAIT_DECODER] = {"Завершается прошлый сеанс. Повторите позже.", "Previous session is closing. Try again shortly."},
    [SUSPENDED] = {"Сеанс прерван при сворачивании приложения.", "Session interrupted while the app was in the background."}
};

#define TR(ru, en) (english ? (en) : (ru))
/* Soft light behind the console. Compute one scanline per four rows, keeping
 * the framebuffer as the only full-screen allocation on the TV. */
static void backdrop(void) {
    for (int j = 0; j < g_h; j += 4) {
        uint32_t *row = g_pixels + j*g_stride;
        int y = j*720/g_h-170;
        for (int i = 0; i < g_w; ++i) {
            int x = i*1280/g_w-1060;
            int k = 256 - (x*x + 2*y*y)/2750;
            k = k > 0 ? k*k/256 : 0;
            row[i] = 0xff0f2139u + ((k/24)<<16) + ((k/6)<<8) + k/6;
        }
        for (int n = 1; n < 4 && j+n < g_h; ++n)
            memcpy(row+n*g_stride, row, g_w*sizeof *row);
    }
}

enum Icon { I_PLAY, I_USER, I_USERS, I_PAD, I_WIFI, I_CONSOLE, I_NEXT, I_PREV, I_BACK,
            I_SCREEN, I_GEAR, I_MOON, I_PLUS, I_OK, I_NET, I_ADJUST, I_STATS, I_PULSE,
            I_EXIT, I_PHONE, I_EDIT, I_RETRY, I_FIND, I_LOCK, I_ARROWS, I_VERTICAL, I_CROSS, I_INFO };

static void sprite(int x, int y, int width, const unsigned char *src, int w, int h,
                   int stride, bool mask, unsigned color) {
    int dw = px(width), dh = dw*h/w;
    for (int j = 0; j < dh; ++j) {
        const unsigned char *row = src + j*h/dh*stride;
        uint32_t *dst = g_pixels + (px(y)+j)*g_stride + px(x);
        for (int i = 0; i < dw; ++i) {
            int u = i*w/dw;
            unsigned a = mask ? row[u] : row[4*u+3];
            if (!a) continue;
            unsigned rgb = 0xff000000;
            for (int k = 0; k < 3; ++k) {
                unsigned c = mask ? (color >> (8*k)) & 255 : row[4*u+k];
                rgb |= (c*a + ((dst[i] >> (8*k))&255)*(255-a))/255 << (8*k);
            }
            dst[i] = rgb;
        }
    }
}

static void icon(enum Icon id, int x, int y, int size, unsigned color) {
    sprite(x, y, size, icons_pixels + id*icons_h, icons_h, icons_h, icons_w, true, color);
}

static void console_art(bool ps4, int x, int y, int w) {
    if (ps4) sprite(x, y, w, ps4_pixels, ps4_w, ps4_h, 4*ps4_w, false, 0);
    else sprite(x, y, w, ps5_pixels, ps5_w, ps5_h, 4*ps5_w, false, 0);
}

static void avatar(int x, int y, unsigned pos) {
    /* Simple landscape badges match the TV mockup. No PSN pictures
     * need to be fetched or cached on the device. */
    static const unsigned sky[] = {0xf6b38d, 0x9ccaff, 0x99dbcd, 0xc3ace6};
    static const unsigned hill[] = {0xbb5477, 0x4f78ae, 0x307574, 0x724d91};
    int size = px(36);
    for (int j = 0; j < size; ++j) {
        uint32_t *row = g_pixels+(px(y)+j)*g_stride+px(x);
        for (int i = 0; i < size; ++i) {
            int u = (2*i+1)*36/size-36, v = (2*j+1)*36/size-36;
            if (u*u+v*v > 36*36) continue;
            unsigned c = sky[pos%4];
            if ((u-13)*(u-13)+(v+13)*(v+13) < 121) c = 0xfff3c4;
            if (v >= abs(u+11)-15) c = v < -6 ? 0xf3f9ff : hill[pos%4];
            if (v >= 10-abs(u+3)*3/4 && v >= -6+abs(abs(u)-21)/2) c = 0x173456;
            row[i] = 0xff000000u | c;
        }
    }
}

static void menu_chrome(const Model *m, bool english, bool quick) {
    box(64, 54, 29, 9, 3, FOCUS);
    box(74, 44, 9, 29, 3, FOCUS);
    box(99, 45, 7, 7, 3, INK);
    box(106, 57, 7, 7, 3, FOCUS);
    text(124, 68, 340, TITLE, INK, VIDAA_NAME, false);
    if (m->logging != LOG_OFF) {
        text(466, 65, 260, BODY, m->logging == LOG_FAILED ? AMBER : FOCUS,
             m->logging == LOG_ACTIVE ? TR("Журнал на ПК", "PC logging") :
             m->logging == LOG_FAILED ? TR("Нет связи с ПК", "PC unavailable") :
             TR("Подключаем ПК...", "Connecting to PC..."), true);
    }
    icon(m->route == ROUTE_INTERNET ? I_NET : I_WIFI, 755, 46, 24, MUTED);
    text(790, 65, 225, BODY, INK, m->route == ROUTE_INTERNET ? TR("Через интернет", "Internet") :
         m->route == ROUTE_AUTO ? TR("Авто (LAN / WAN)", "Auto (LAN / WAN)") :
         TR("Домашняя сеть", "Home network"), false);
    char pads[64];
    snprintf(pads, sizeof pads, "%u %s", m->pad_count, m->pad_count == 1 ?
             TR("геймпад", "controller") : TR(m->pad_count ? "геймпада" : "геймпадов", "controllers"));
    icon(I_PAD, 1038, 45, 26, MUTED);
    text(1076, 65, 170, BODY, INK, pads, false);

    box(64, 634, 1152, 1, 0, 0x324d65);
    bool console = m->page == PICK_CONSOLE;
    icon(console ? I_ARROWS : I_VERTICAL, 64, 661, 23, MUTED);
    text(96, 680, 102, BODY, INK, TR("Выбор", "Select"), false);
    int x = 200;
    if (quick) {
        icon(I_ARROWS, x, 661, 23, MUTED);
        text(x+30, 680, 105, BODY, INK, TR("Игрок", "Player"), false);
        x += 143;
    }
    box(x, 659, 40, 27, 6, 0x7091ac);
    box(x+1, 660, 38, 25, 5, BG);
    text(x, 680, 40, BODY, INK, "OK", true);
    text(x+50, 680, 112, BODY, INK, m->page == EDIT_NAME ? TR("Ввод", "Enter") : TR("Открыть", "Open"), false);
    icon(I_BACK, x+168, 660, 23, MUTED);
    text(x+200, 680, 155, BODY, INK, m->page == HOME || m->initial_picker ?
         TR("Выход", "Exit") : TR("Назад", "Back"), false);
}

static void rest_confirm_dialog(const Model *m, bool english) {
    box(272, 202, 736, 300, 24, BG);
    text(312, 280, 656, TITLE, INK, m->pair_ps4 ?
         TR("Перевести PS4 в режим покоя?", "Put PS4 in rest mode?") :
         TR("Перевести PS5 в режим покоя?", "Put PS5 in rest mode?"), true);
    text(312, 335, 656, LABEL, MUTED, m->page == HOME ?
         TR("Несохранённый прогресс в играх может быть потерян.", "Unsaved game progress may be lost.") :
         TR("Сеанс Remote Play завершится.", "The Remote Play session will end."), true);
    button(314, 387, 314, 64, m->focus == 0, TR("Отмена", "Cancel"));
    button(652, 387, 314, 64, m->focus == 1, TR("Режим покоя", "Rest mode"));
}

static const char *home_action_label(HomeAction action, ConsoleState state, bool english) {
    switch (action) {
        case HOME_PLAY:
            return state == CONSOLE_STANDBY ? TR("Разбудить", "Wake & play") : TR("Играть", "Play");
        case HOME_REST: return TR("В режим покоя", "Rest mode");
        case HOME_CHECK: return TR("Проверить снова", "Check again");
        case HOME_SWITCH_CONSOLE: return TR("Сменить консоль", "Switch console");
        case HOME_SWITCH_PROFILE: return TR("Сменить профиль", "Switch profile");
        case HOME_ADD_PROFILE: return TR("Добавить профиль", "Add profile");
        case HOME_SETTINGS: return TR("Настройки", "Settings");
        case HOME_NAMES: return TR("Имена на ТВ", "Names on this TV");
        case HOME_MANAGE: return TR("Профили и консоли", "Profiles and consoles");
        case HOME_FIND: return TR("Найти консоль", "Find console");
        case HOME_MANUAL_IP: return TR("Ввести IP вручную", "Enter IP manually");
        case HOME_LANGUAGE: return TR("Язык   /   English", "Language   /   Русский");
        case HOME_FORGET: return TR("Удалить привязку", "Remove pairing");
        case HOME_SIGN_OUT: return TR("Выйти из PSN на ТВ", "Sign out of PSN on this TV");
        case HOME_ADD_CONSOLE: return TR("Добавить консоль", "Add console");
        case HOME_CHANGE_IP: return TR("Сменить IP", "Change IP address");
        case HOME_QUALITY: return TR("Качество игры", "Stream settings");
        case HOME_DIAGNOSTICS: return TR("Диагностика (QR)", "Diagnostics (QR)");
        case HOME_ACTION_COUNT: break;
    }
    return "";
}

/* Keep the ordinal when long names would overflow even at the smallest size.
 * The full name is available in the wider picker. */
static void fit_label(char *line, int width) {
    if (measure(line, BODY) <= px(width)) return;
    int left = px(width) - measure("...", BODY);
    const char *at = line;
    while (*at) {
        const char *next = at;
        left -= next_char(&next, BODY)->advance;
        if (left < 0) break;
        at = next;
    }
    memcpy(line + (at-line), "...", 4);
}

/* Show only names and ordinals. Never display account IDs, MACs or keys. */
static void current_label(const Model *m, bool english, Page picker, int x, int y, int width) {
    bool console = picker == PICK_CONSOLE;
    size_t rows[VIDAA_MAX_CONSOLES];
    int count = vidaa_choices(m, picker, rows);
    for (int i = 0; i < count; ++i) {
        if (rows[i] != m->active_console) continue;
        const SavedConsoleInfo *entry = &m->consoles[rows[i]];
        const char *kind = console ? TR("Консоль", "Console") : TR("Профиль", "Profile");
        const char *name = display_name(entry, console);
        char number[32] = "", line[128];
        if (count > 1) snprintf(number, sizeof number, " %d/%d", i+1, count);
        else if (!*name) strcpy(number, " 1");
        snprintf(line, sizeof line, "%s%s%s%s", kind, number, *name ? "   •   " : "", name);
        fit_label(line, width);
        text(x, y, width, LABEL, console ? INK : FOCUS, line, vidaa_home_menu(m->page) || m->page == FORGET);
        return;
    }
}

/* Scroll at the centre, then let the focus move to the last row. */
static int list_start(int focus, int count, int visible, int x, int y, int height) {
    if (count <= visible) return 0;
    int first = focus - visible/2;
    if (first < 0) first = 0;
    if (first > count-visible) first = count-visible;
    int thumb = height*visible/count;
    box(x, y, 6, height, 3, TILE);
    box(x, y + first*(height-thumb)/(count-visible), 6, thumb, 3, FOCUS);
    return first;
}

static void console_cards(const Model *m, bool english) {
    menu_chrome(m, english, false);
    size_t rows[VIDAA_MAX_CONSOLES];
    int count = vidaa_choices(m, PICK_CONSOLE, rows);
    text(64, 154, 940, HERO, INK, count ? TR("Выберите консоль", "Choose a console") :
         TR("Нет сохранённых консолей", "No saved consoles"), false);
    char line[256];
    if (count > 2) {
        snprintf(line, sizeof line, "%d / %d", m->focus+1, count);
        text(1050, 150, 166, LABEL, MUTED, line, true);
    }
    int start = m->focus >= 0 && m->focus < count ? m->focus/2*2 : 0;
    for (int i = start; i < count && i < start+2; ++i) {
        const SavedConsoleInfo *entry = &m->consoles[rows[i]];
        bool active = m->focus == i;
        int x = 64 + (i-start)*590;
        if (active) box(x-5, 190, 572, 408, 27, 0x28555d);
        box(x, 195, 562, 398, 23, active ? FOCUS : 0x3e5976);
        box(x+3, 198, 556, 392, 21, active ? 0x184155 : 0x1d3652);
        text(x+32, 247, 126, TITLE, active ? FOCUS : INK, entry->ps4 ? "PS4" : "PS5", false);
        if (!m->initial_picker && rows[i] == m->active_console)
            text(x+148, 246, 122, BODY, FOCUS, TR("Текущая", "Current"), false);
        text(x+298, 246, 244, BODY, MUTED, entry->pair.ip, true);
        console_art(entry->ps4, x+144, 254, 274);
        snprintf(line, sizeof line, "%s", *display_name(entry, true) ? display_name(entry, true) : TR("Без имени", "Unnamed"));
        fit_label(line, 420);
        text(x+32, 529, 420, HERO, INK, line, false);
        unsigned n = 0;
        for (size_t j = 0; j < m->console_count; ++j)
            n += vidaa_same_console(&entry->pair, &m->consoles[j].pair);
        snprintf(line, sizeof line, TR("Профилей  %u", "Profiles  %u"), n);
        for (size_t j = 0; j < m->console_count; ++j) {
            const SavedConsoleInfo *profile = &m->consoles[j];
            if (!vidaa_same_console(&entry->pair, &profile->pair) || !*display_name(profile, false)) continue;
            size_t len = strlen(line);
            if (len + strlen(display_name(profile, false)) + 10 >= sizeof line) break;
            snprintf(line+len, sizeof line-len, "   •   %s", display_name(profile, false));
        }
        fit_label(line, 428);
        text(x+32, 564, 428, BODY, MUTED, line, false);
        box(x+482, 506, 48, 48, 24, active ? FOCUS : 0x324f6b);
        icon(I_NEXT, x+492, 516, 28, active ? BG : INK);
    }
}

static void profile_screen(const Model *m, bool english) {
    menu_chrome(m, english, false);
    bool names = m->page == LOCAL_NAMES;
    size_t rows[VIDAA_MAX_CONSOLES];
    int count = vidaa_choices(m, PICK_PROFILE, rows);
    if (!count) {
        text(64, 300, 1152, TITLE, MUTED, TR("Нет профилей", "No profiles"), true);
        return;
    }
    const SavedConsoleInfo *console = &m->consoles[rows[0]];
    const char *name = display_name(console, true);
    char line[160];
    snprintf(line, sizeof line, "%s%s%s", m->pair_ps4 ? "PS4" : "PS5", *name ? "  •  " : "", name);
    fit_label(line, 462);
    text(64, 269, 462, LABEL, FOCUS, line, false);
    text(64, 336, 462, HERO, INK, names ? TR("Имена на ТВ", "Names on this TV") :
         TR("Кто играет?", "Who's playing?"), false);
    text(64, 385, 470, LABEL, MUTED, names ? TR("Выберите консоль или игрока.", "Choose a console or player.") :
         TR("Выберите основного игрока.", "Choose the main player."), false);
    text(64, 420, 470, BODY, MUTED, names ? TR("Имена видны только на этом ТВ.", "Names are local to this TV.") :
         TR("Чтобы сменить его во время игры,", "To switch the main player,"), false);
    text(64, 450, 470, BODY, MUTED, names ? TR("Данные PSN останутся прежними.", "Your PSN details stay the same.") :
         TR("сначала завершите сеанс.", "end the current session first."), false);
    int total = count + (names || m->console_count < VIDAA_MAX_CONSOLES);
    int top = 351 - (total < 6 ? total : 6)*41;
    int first = list_start(m->focus, total, 6, 1235, top, 480);
    for (int i = first; i < total && i < first+6; ++i) {
        int y = top + (i-first)*82;
        bool focused = i == m->focus;
        unsigned fg = focused ? BG : INK, hint = focused ? BG : MUTED;
        button_frame(566, y, 650, 72, focused);
        if (!names && i == count) {
            icon(I_PLUS, 590, y+20, 32, hint);
            text(646, y+31, 542, LABEL, fg, TR("Добавить профиль", "Add profile"), false);
            text(646, y+57, 542, BODY, hint, TR("На эту консоль, без ввода IP", "On this console, without re-entering the IP"), false);
            continue;
        }
        bool device = names && i == 0;
        int pos = names ? i-1 : i;
        size_t index = rows[device ? 0 : pos];
        const SavedConsoleInfo *e = &m->consoles[index];
        const char *label = display_name(e, device);
        if (device) icon(I_CONSOLE, 590, y+20, 32, hint);
        else avatar(588, y+18, pos);
        bool duplicate = false;
        for (int j = 0; !device && j < count; ++j)
            if (j != pos && !strcmp(label, display_name(&m->consoles[rows[j]], false))) duplicate = true;
        if (device && !*label) snprintf(line, sizeof line, "%s", m->pair_ps4 ? "PS4" : "PS5");
        else if (duplicate || !*label) snprintf(line, sizeof line, "%d   %s", pos+1,
            *label ? label : device ? TR("Консоль", "Console") : TR("Игрок", "Player"));
        else snprintf(line, sizeof line, "%s", label);
        fit_label(line, 384);
        text(646, y+(names ? 31 : 44), 384, LABEL, fg, line, false);
        if (names) {
            const char *original = device ? e->name : e->user;
            snprintf(line, sizeof line, "%s%s%s", device ? TR("Консоль", "Console") : TR("Игрок", "Player"),
                     *original && strcmp(original, label) ? "   •   " : "", strcmp(original, label) ? original : "");
            fit_label(line, 490);
            text(646, y+57, 490, BODY, hint, line, false);
            icon(I_EDIT, 1160, y+23, 26, hint);
        } else if (index == m->active_console) {
            icon(I_OK, 1040, y+24, 24, focused ? BG : FOCUS);
            text(1070, y+43, 123, BODY, focused ? BG : FOCUS, TR("Выбран", "Selected"), true);
        } else icon(I_NEXT, 1160, y+23, 26, hint);
    }
}

static void name_editor(const Model *m, bool english) {
    menu_chrome(m, english, false);
    text(72, 131, 1090, HERO, INK, m->name_row ? TR("Имя игрока на ТВ", "Player name on this TV") :
         TR("Название консоли на ТВ", "Console name on this TV"), false);
    box(78, 159, 1124, 66, 14, TILE);
    text(106, 202, 1060, TITLE, *m->alias ? INK : MUTED,
         *m->alias ? m->alias : TR("Исходное имя", "Original name"), false);
    text(80, 259, 1120, BODY, m->notice == HINT ? MUTED : AMBER,
         m->notice == CANNOT_SAVE ? notes[CANNOT_SAVE][english] :
         m->notice == INVALID ? TR("Максимум 24 символа", "Up to 24 characters") :
         TR("Чтобы вернуть исходное имя, сотрите текст и нажмите Сохранить.", "Clear the text and save to restore the original name."), false);
    for (int i = 0; i < NAME_KEYS; ++i) {
        char glyph[3];
        button(80+i%10*113, 286+i/10*55, 102, 43, m->focus == i,
               name_letter(i, m->name_russian, m->uppercase, glyph));
    }
    const char *buttons[] = {m->name_russian ? "ABC" : "АБВ", m->uppercase ? "ab" : "AB",
        TR("Пробел", "Space"), TR("Стереть", "Delete"), TR("Сохранить", "Save")};
    for (int i = 0; i < 5; ++i)
        button(80+i*226, 566, 215, 48, m->focus == NAME_KEYS+i, buttons[i]);
}

static void home_buttons(const Model *m, bool english, bool paired, bool quick, int ordinal) {
    static const enum Icon icons[HOME_ACTION_COUNT] = {
        [HOME_PLAY] = I_PLAY, [HOME_ADD_PROFILE] = I_PLUS, [HOME_SWITCH_PROFILE] = I_USERS,
        [HOME_SWITCH_CONSOLE] = I_CONSOLE, [HOME_QUALITY] = I_SCREEN, [HOME_SETTINGS] = I_GEAR,
        [HOME_ADD_CONSOLE] = I_PLUS, [HOME_CHECK] = I_RETRY, [HOME_REST] = I_MOON,
        [HOME_FIND] = I_FIND, [HOME_MANUAL_IP] = I_EDIT, [HOME_MANAGE] = I_USERS,
        [HOME_NAMES] = I_EDIT, [HOME_FORGET] = I_CROSS, [HOME_CHANGE_IP] = I_EDIT, [HOME_LANGUAGE] = I_NET,
        [HOME_DIAGNOSTICS] = I_PULSE, [HOME_SIGN_OUT] = I_EXIT
    };
    HomeAction actions[HOME_ACTION_COUNT];
    int total = vidaa_home_actions(m, actions);
    for (int i = 0; i < total; ++i) {
        HomeAction a = actions[i];
        const char *label = home_action_label(a, m->console_state, english);
        bool active = i == m->focus && !m->rest_confirm;
        unsigned fg = active ? BG : INK, hint = active ? BG : MUTED;
        if (a == HOME_REST || a == HOME_CHECK) {
            if (active) button_frame(922, 648, 294, 47, true);
            icon(icons[a], 953, 659, 25, fg);
            text(992, 680, 214, LABEL, fg, label, false);
            continue;
        }
        bool play = a == HOME_PLAY, quality = paired && a == HOME_QUALITY;
        int top = paired ? (play ? 231 : 335+(i-1)*70) : total > 6 ? 207+i*59 : 222+i*66;
        int height = play ? 84 : paired ? 60 : total > 6 ? 48 : 54;
        int mid = top+height/2;
        button_frame(64, top, 506, height, active);
        icon(icons[a], 86, mid-14, 28, hint);
        text(128, mid+(play ? 10 : 8), play ? 190 : quality ? 213 : 390,
             play ? TITLE : LABEL, fg, label, false);
        if (!play) icon(I_NEXT, 530, mid-10, 20, hint);
        char value[128];
        if (quality) {
            VideoQuality q = vidaa_effective_quality(m);
            snprintf(value, sizeof value, "%up • %s", quality_height(q), quality_codec_name(q.codec));
            text(341, mid+7, 188, BODY, hint, value, true);
        } else if (play && m->active_console < m->console_count) {
            const char *user = display_name(&m->consoles[m->active_console], false);
            if (quick) {
                icon(I_PREV, 321, mid-13, 26, hint);
                icon(I_NEXT, 530, mid-13, 26, hint);
            }
            avatar(354, mid-18, ordinal);
            bool duplicate = false;
            for (size_t j = 0; quick && j < m->console_count; ++j) {
                if (j != m->active_console && vidaa_same_console(&m->settings.pair, &m->consoles[j].pair) &&
                    !strcmp(display_name(&m->consoles[j], false), user)) duplicate = true;
            }
            if (*user && duplicate) snprintf(value, sizeof value, "%d  %s", ordinal+1, user);
            else if (*user) snprintf(value, sizeof value, "%s", user);
            else snprintf(value, sizeof value, TR("Игрок %d", "Player %d"), ordinal+1);
            fit_label(value, 126);
            text(400, mid+7, 126, LABEL, fg, value, false);
        }
    }
}

static void home(const Model *m, bool english) {
    bool paired = m->page == HOME && m->settings.paired;
    size_t profiles[VIDAA_MAX_CONSOLES];
    int count = paired ? vidaa_choices(m, PICK_PROFILE, profiles) : 0, ordinal = 0;
    for (int i = 0; i < count; ++i)
        if (profiles[i] == m->active_console) ordinal = i;
    menu_chrome(m, english, count > 1);
    bool warning = (paired && m->notice != HINT) || *m->video.failure || m->storage_code;
    console_art(m->settings.paired && m->pair_ps4 && m->page != ADD_CONSOLE,
                warning ? 634 : 583, warning ? 100 : 63, warning ? 511 : 633);
    const char *name = paired && m->active_console < m->console_count ? display_name(&m->consoles[m->active_console], true) : "";
    const char *title = m->page == SETTINGS ? TR("Настройки", "Settings") :
        m->page == MANAGE ? TR("Профили и консоли", "Profiles and consoles") :
        m->page == ADD_CONSOLE ? TR("Добавить консоль", "Add console") :
        !paired ? TR("Подключить PS5 / PS4", "Connect PS5 / PS4") :
        *name ? name : m->pair_ps4 ? "PS4" : "PS5";
    char heading[128];
    snprintf(heading, sizeof heading, "%s", title);
    fit_label(heading, 510);
    text(64, paired ? 195 : 146, 510, paired ? DISPLAY : HERO, INK, heading, false);
    const char *status = notes[m->notice][english];
    char summary[128];
    if (paired) {
        const char *console = m->pair_ps4 ? "PS4" : "PS5";
        char power_buf[64];
        if (m->console_state == CONSOLE_WRONG_HOST) {
            snprintf(power_buf, sizeof power_buf, "%s",
                     m->pair_ps4 ? TR("Другая PS4 по IP", "Different PS4 at IP") :
                                   TR("Другая PS5 по IP", "Different PS5 at IP"));
        } else {
            snprintf(power_buf, sizeof power_buf,
                     m->console_state == CONSOLE_READY ? TR("%s включена", "%s is on") :
                     m->console_state == CONSOLE_STANDBY ? TR("%s в режиме покоя", "%s is in rest mode") :
                     m->console_state == CONSOLE_OFFLINE ? TR("%s не отвечает", "%s is unreachable") :
                     TR("Проверяем %s...", "Checking %s..."), console);
        }
        unsigned power_color = m->console_state == CONSOLE_READY ? FOCUS :
                               m->console_state == CONSOLE_STANDBY ? MUTED :
                               m->console_state == CONSOLE_OFFLINE || m->console_state == CONSOLE_WRONG_HOST ? AMBER : MUTED;
        box(64, 109, 13, 13, 6, power_color);
        text(89, 124, 480, LABEL, power_color, power_buf, false);
        if (m->notice != HINT)
            text(604, 570, 620, BODY, m->notice == REST_CONFIRMED || m->notice == LINKED ?
                 FOCUS : AMBER, status, true);
    } else {
        if (m->notice == HINT && m->page == SETTINGS)
            status = TR("Управление привязками, диагностика и язык.", "Manage pairings, diagnostics and language.");
        else if (m->notice == HINT && m->page == MANAGE) {
            snprintf(summary, sizeof summary, "%s   •   %s", m->pair_ps4 ? "PS4" : "PS5", m->settings.pair.ip);
            status = summary;
        } else if (m->page == ADD_CONSOLE && m->notice == HINT)
            status = TR("Поиск новых PS5 и PS4 в домашней сети.", "Find new PS5 and PS4 consoles on your network.");
        else if (m->page == ADD_CONSOLE && m->notice == NO_REPLY)
            status = TR("Новых консолей нет. Введите IP вручную.", "No new consoles found. Enter the IP manually.");
        else if (m->notice == NO_REPLY && m->searched) {
            snprintf(summary, sizeof summary, TR("Нет ответа. Запросов по IP: %u", "No reply. Direct requests: %u"), m->searched);
            status = summary;
        }
        text(64, 188, 590, BODY, m->notice == HINT ? MUTED : AMBER, status, false);
    }
    home_buttons(m, english, paired, count > 1, ordinal);
    if (m->page != HOME) return;
    if (!strcmp(m->video.failure, "HEVC needs MI")) {
        text(647, 597, 540, BODY, AMBER, TR("Декодер HEVC недоступен. Выберите H.264.",
                                        "HEVC decoder unavailable. Select H.264."), true);
    } else if (m->storage_code) {
        snprintf(summary, sizeof summary, TR("Ошибка хранения %d", "Storage error %d"), m->storage_code);
        text(647, 597, 540, BODY, AMBER, summary, true);
    } else if (*m->video.failure) {
        snprintf(summary, sizeof summary, "%s", m->video.failure);
        fit_label(summary, 580);
        text(620, 600, 580, BODY, AMBER, summary, true);
    }
    if (m->rest_confirm) rest_confirm_dialog(m, english);
}

static void quality_screen(const Model *m, bool english) {
    VideoQuality q = m->draft_quality;
    const char *labels[] = {TR("Разрешение", "Resolution"), TR("Частота кадров", "Frame rate"),
                            TR("Битрейт", "Bitrate"), TR("Сглаживание", "Smooth playback"),
                            TR("Кодек", "Codec"), TR("Маршрут", "Route"),
                            TR("Профиль", "Preset")};
    char values[7][48];
    snprintf(values[0], sizeof values[0], "%up", quality_height(q));
    snprintf(values[1], sizeof values[1], TR("%u кадров/с", "%u fps"), quality_fps(q));
    snprintf(values[2], sizeof values[2], TR("%u Мбит/с", "%u Mbps"), quality_mbps(q));
    if (q.smoothing == QUALITY_AUTO) snprintf(values[3], sizeof values[3], "%s", TR("Авто (до 200)", "Auto (up to 200)"));
    else if (quality_delay(q)) snprintf(values[3], sizeof values[3], TR("%u мс", "%u ms"), quality_delay(q));
    else snprintf(values[3], sizeof values[3], "%s", TR("Выкл.", "Off"));
    snprintf(values[4], sizeof values[4], "%s", quality_codec_name(q.codec));
    snprintf(values[5], sizeof values[5], "%s",
             m->draft_route == ROUTE_AUTO ? TR("Авто (LAN -> WAN)", "Auto (LAN -> WAN)") :
             m->draft_route == ROUTE_INTERNET ? TR("Интернет", "Internet") : TR("Только LAN", "LAN only"));
    if (m->preset) {
        VideoQuality preset = q;
        quality_set_preset(&preset, m->preset);
        snprintf(values[6], sizeof values[6], TR("%up%u  /  %u Мбит/с", "%up%u  /  %u Mbps"),
                 quality_height(preset), quality_fps(preset), quality_mbps(preset));
    } else snprintf(values[6], sizeof values[6], "%s", TR("Вручную", "Custom"));
    text(80, 152, 500, TITLE, INK, TR("Качество игры", "Stream settings"), false);
    bool restart = vidaa_needs_restart(m);
    if (restart) text(615, 151, 560, BODY, AMBER,
        TR("После сохранения сеанс начнётся заново.", "Saving restarts the session."), true);
    for (int i=0; i<7; ++i) {
        int y = 179 + i*54;
        if (i == 4 && m->pair_ps4) {
            text(90, y+28, 490, LABEL, MUTED, labels[i], false);
            text(615, y+28, 560, LABEL, MUTED, "H.264 (PS4)", true);
            continue;
        }
        text(90, y+28, 490, LABEL, INK, labels[i], false);
        char choice[80];
        snprintf(choice, sizeof choice, "<   %.47s   >", values[i]);
        button(615, y, 560, 40, m->focus == i, choice);
    }
    button(615, 560, 560, 46, m->focus == 7, restart ?
           TR("Сохранить и переподключиться", "Save and reconnect") : TR("Сохранить", "Save"));
    text(90, 574, 510, BODY, MUTED, m->focus == 5 ?
         TR("Для интернета нужен вход PSN (QR).", "Internet mode requires PSN sign-in (QR).") :
         m->focus == 6 ? TR("Профиль применяется при сохранении.", "Save to apply the selected preset.") :
         TR("Сглаживание добавляет задержку.", "Smoothing adds input latency."), false);
    if (!m->pair_ps4)
        text(90, 602, 510, BODY, q.codec != STREAM_AVC ? AMBER : MUTED,
             TR("H.265 требует MI, HDR зависит от ТВ.", "H.265 needs MI. HDR depends on your TV."), false);
}

static void form(const Model *m, bool english) {
    bool address = vidaa_ip_field(m->page), account = m->page == ACCOUNT, pin = m->page == PIN;
    bool pc = m->page == LOG_ADDRESS, change = m->page == CHANGE_IP;
    const char *heading = change ? TR("Новый IP консоли", "New console address") :
                          pc ? TR("Адрес ПК", "PC address") : address ? TR("Адрес консоли", "Console address") : account ? "PSN Account ID" :
                          pin ? TR("Код сопряжения", "Pairing code") : TR("Код входа", "Login passcode");
    char seat_heading[48];
    if (!pin && m->page == LOGIN && m->login_seat > 0) {
        snprintf(seat_heading, sizeof seat_heading,
                 TR("Игрок %u: код входа", "Player %u passcode"), m->login_seat + 1);
        heading = seat_heading;
    }
    text(80, 206, 620, HERO, INK, heading, false);
    const char *first = pc ? TR("Журнал на ПК по HTTP до 2 часов или выхода.", "Send logs via HTTP for 2 hours or until exit.") :
        change ? TR("Проверим привязку консоли.", "We will verify the paired console.") :
        address ? TR("Нужен IPv4 из вашей домашней сети.", "Use an IPv4 address on your home network.") :
        account ? TR("Введите числовой идентификатор аккаунта.", "Enter the decimal ID of your PSN account.") :
        pin && m->target_ps4 ? TR("На PS4 откройте настройки дистанционной игры.", "On PS4, open Remote Play Connection Settings.") :
        pin ? TR("На PS5 откройте Настройки > Система >", "On PS5, open Settings > System >") :
        TR("Введите четыре цифры для входа в профиль.", "Enter your four-digit console login passcode.");
    const char *second = pc ? TR("Только для доверенной сети и вашего приёмника.", "Use your own receiver on a trusted network.") :
        address ? TR("На консоли откройте Настройки > Сеть.", "On the console, open Settings > Network.") :
        account ? TR("Сетевое имя и пароль здесь не нужны.", "Your online name and password are not needed.") :
        pin && m->target_ps4 ? TR("Выберите добавление устройства.", "Select Add Device.") :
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
    else if (address && m->replace_ip)
        text(80, 488, 644, BODY, MUTED,
             TR("Введите цифру на пульте, чтобы заменить адрес.", "Press a digit on the remote to replace this address."), false);
    else if (address)
        text(80, 488, 644, BODY, MUTED,
             TR("Цифры на пульте, OK после каждой группы.", "Use remote digits and press OK after each group."), false);
    if (m->target.ip[0] && !address) text(80, 552, 615, LABEL, FOCUS, m->target.ip, false);
    for (int i = 0; i < 12; ++i) {
        char digit[2] = {"123456789.0X"[i],0};
        const char *key = i == 11 ? "<" : i == 9 && !address ? "C" : digit;
        button(790 + (i%3)*137, 159 + (i/3)*86, 119, 68, m->focus == i, key);
    }
    button(790, 507, 393, 68, m->focus == 12, pc ? TR("Включить журнал", "Start logging") :
           change ? TR("Проверить и сохранить", "Verify and save") :
           pin || m->page == LOGIN ? TR("Подтвердить", "Confirm") : TR("Далее", "Next"));
}

static void account_entry(const Model *m, bool english) {
    bool nick = m->page == NICKNAME;
    text(80, 183, 445, HERO, INK, nick && m->adding_profile ? TR("Добавить профиль", "Add profile") :
         nick ? TR("Ник PSN", "PSN username") :
         TR("Код с телефона", "Sign-in code"), false);
    if (nick && m->adding_profile && m->active_console < m->console_count) {
        current_label(m, english, PICK_CONSOLE, 80, 216, 436);
    } else {
        text(80, 216, 445, BODY, MUTED, nick ?
             TR("Сетевое имя из профиля на консоли", "Your online ID from the console profile") :
             TR("Код из адресной строки браузера", "Code from your browser's address bar"), false);
    }

    box(80, 235, 436, 66, 12, TILE);
    if (nick) {
        text(99, 278, 398, TITLE, m->nickname[0] ? INK : MUTED, m->nickname[0] ? m->nickname :
             m->adding_profile ? TR("Ник PSN (3-16 символов)", "PSN name (3-16 characters)") :
             TR("3-16 символов", "3-16 characters"), false);
    } else {
        size_t n = strlen(m->code);
        char masked[64] = "";
        if (n) {
            for (size_t j = 0; j < n && j < 12; ++j) strcat(masked, "•");
            char count[8];
            snprintf(count, sizeof count, "%u", (unsigned)n);
            text(439, 275, 60, BODY, MUTED, count, true);
        }
        text(99, 278, 326, TITLE, n ? INK : MUTED, n ? masked : TR("Код авторизации", "Authorization code"), false);
    }
    if (m->notice != HINT)
        text(80, 334, 454, BODY, m->notice == FOUND || m->notice == PHONE_RECEIVED ? FOCUS : AMBER,
             notes[m->notice][english], false);
    if (nick) {
        text(80, 365, 454, BODY, MUTED, TR("Кнопка \"Найти\" отправит ник в FlipScreen.",
                                         "Find sends your username to FlipScreen."), false);
        const char *other[] = {TR("Ник с телефона (QR)", "Use phone keyboard (QR)"),
                               TR("Войти в PSN (QR)", "Sign in to PSN (QR)"),
                               TR("Числовой Account ID", "Numeric Account ID")};
        for (int i = 0; i < 3; ++i)
            button(80, 397+i*68, 436, 52, m->focus == 41+i, other[i]);
    } else {
        text(80, 388, 454, LABEL, FOCUS, TR("Где найти код", "Where to find the code"), false);
        text(80, 426, 454, BODY, INK, TR("Введите только символы после code=",
                                         "Type only the characters after code="), false);
        text(80, 454, 454, BODY, INK, TR("до знака & или до конца строки.",
                                         "up to & or the end of the address."), false);
        text(80, 500, 454, BODY, MUTED, TR("Соблюдайте регистр букв.",
                                           "Match the upper and lower case letters."), false);
        text(80, 528, 454, BODY, MUTED, TR("Пароль на телевизоре не нужен.",
                                           "Keep your password on the phone."), false);
    }
    for (int i = 0; i < 40; ++i) {
        char key[2] = {vidaa_letter(i, m->uppercase), 0};
        const char *label = i == 38 ? (m->uppercase ? "ab" : "AB") : i == 39 ? "<" : key;
        button(568+(i%8)*80, 154+(i/8)*76, 66, 60, m->focus == i, label);
    }
    button(568, 536, 626, 60, m->focus == 40, nick ? TR("Найти", "Find") : TR("Войти", "Sign in"));
}

/* Work in whole output pixels so the 1.5x UI scale cannot distort the modules. */
static bool qr_image(const char *url) {
    uint8_t data[qrcodegen_BUFFER_LEN_MAX], scratch[qrcodegen_BUFFER_LEN_MAX];
    if (!*url || !qrcodegen_encodeText(url, scratch, data, qrcodegen_Ecc_MEDIUM,
                                       1, qrcodegen_VERSION_MAX, qrcodegen_Mask_AUTO, true)) return false;
    int n = qrcodegen_getSize(data);
    int side = px(448), pitch = side/(n+8);
    int x0 = px(744) + (side-n*pitch)/2, y0 = px(146) + (side-n*pitch)/2;
    box(738, 140, 460, 460, 15, 0xffffff);
    for (int y = 0; y < n; ++y) {
        for (int x = 0; x < n; ++x) {
            if (!qrcodegen_getModule(data, x, y)) continue;
            for (int j = 0; j < pitch; ++j) {
                uint32_t *row = g_pixels + (y0+y*pitch+j)*g_stride + x0 + x*pitch;
                for (int i = 0; i < pitch; ++i) row[i] = 0xff000000u;
            }
        }
    }
    return true;
}

static void diagnostics(const Model *m, bool english) {
    bool github = m->focus != 0;
    text(80, 163, 635, TITLE, INK, github ? TR("Черновик GitHub Issue", "GitHub issue draft") :
         TR("Диагностика", "Diagnostics"), false);
    const char *p = m->report;
    for (int i = 0; i < 12 && *p; ++i) {
        char line[80];
        size_t n = strcspn(p, "\n");
        if (n >= sizeof line) break;
        memcpy(line, p, n);
        line[n] = 0;
        text(80, 198 + 23*i, 640, BODY, i < 7 ? FOCUS : INK, line, false);
        p += n;
        if (*p) ++p;
    }
    if (!qr_image(m->qr_url)) text(736, 360, 460, LABEL, AMBER, TR("Нет QR-кода", "QR unavailable"), true);
    text(80, 488, 640, BODY, github ? AMBER : MUTED, github ?
         TR("Ссылка передаст отчёт GitHub. Нужен вход.", "Opening the link sends this report to GitHub. Sign in.") :
         TR("Сканируйте QR, чтобы скопировать текст.", "Scan the QR code to copy the text."), false);
    char meta[96];
    snprintf(meta, sizeof meta, TR("Маршрут: %s   •   Аккаунтов: %u", "Route: %s   •   Accounts: %u"),
             m->route == ROUTE_AUTO ? "Auto" : m->route == ROUTE_INTERNET ? "WAN" : "LAN",
             (unsigned)m->user_count);
    text(80, 516, 640, BODY, MUTED, meta, false);
    button(80, 540, 568, 60, true, github ? TR("Показать текстовый QR", "Show text QR") :
           TR("Показать QR для GitHub", "Show GitHub QR"));
}

static void account_qr(const Model *m, bool english) {
    bool phone = m->page == PHONE_QR;
    if (!phone && m->core_qr && !*m->qr_url) {
        text(80, 340, 1120, TITLE, FOCUS, TR("Подготовка QR-кода PSN...",
                                              "Preparing PSN QR code..."), true);
        return;
    }
    if (!qr_image(m->qr_url)) {
        text(80, 340, 1120, TITLE, AMBER, TR("QR-код недоступен. Нажмите Назад.",
                                              "QR code unavailable. Press Back."), true);
        return;
    }
    text(80, 205, 630, HERO, INK, phone ? TR("Ник с телефона", "Enter on your phone") :
         TR("Вход в PSN", "Sign in to PSN"), false);
    char approve_step[96];
    if (!phone && m->core_qr && *m->code)
        snprintf(approve_step, sizeof approve_step, TR("Подтвердите код %.15s на телефоне.", "Approve code %.15s on your phone."), m->code);
    else
        snprintf(approve_step, sizeof approve_step, "%s",
                 TR("Найдите code= в адресе страницы.", "Find code= in the final page's address."));
    const char *steps[] = {
        phone ? TR("Телефон и ТВ должны быть в одной сети.", "Connect your phone to the TV's network.") :
                TR("Сканируйте QR-код камерой телефона.", "Scan the QR code with your phone camera."),
        phone ? TR("Сканируйте QR-код и введите ник PSN.", "Scan the QR code and type your PSN name.") :
                TR("Войдите на сайте Sony с аккаунтом PSN.", "Sign in to Sony with your PSN account."),
        phone ? TR("Проверьте ник на ТВ и нажмите \"Найти\".", "Check it on the TV and select Find.") :
                approve_step
    };
    for (int i = 0; i < 3; ++i) {
        char number[2] = {(char)('1'+i), 0};
        int y = 263 + 70*i;
        box(80, y, 42, 42, 21, TILE);
        text(80, y+29, 42, LABEL, FOCUS, number, true);
        text(142, y+29, 570, LABEL, INK, steps[i], false);
    }
    if (phone) {
        text(80, 517, 625, LABEL, FOCUS, TR("QR-код действует 3 минуты.", "This QR code is valid for 3 minutes."), false);
        text(80, 554, 625, BODY, MUTED, TR("На локальной странице нужен только ник.",
                                           "The local page only needs your username."), false);
    } else if (m->core_qr) {
        text(80, 517, 625, LABEL, FOCUS, TR("Вход завершится автоматически после подтверждения.",
                                            "Sign-in completes automatically after approval."), false);
        text(80, 554, 625, BODY, MUTED, TR("Токен сохраняется для игры через интернет.",
                                           "Session is saved for internet Remote Play."), false);
    } else {
        text(80, 486, 625, BODY, MUTED, TR("Страница может быть пустой. Откройте адресную строку.",
                                           "The page may be blank. Tap the browser's address bar."), false);
        button(80, 522, 500, 62, true, TR("Ввести код на ТВ", "Enter code on TV"));
    }
}

static void stream_stats(const VideoWindow *v, bool english) {
    const char *labels[] = {TR("Кадров/с", "FPS"), TR("Мбит/с", "Mbps"), TR("Очередь, мс", "Queue, ms")};
    char values[3][32] = {"-", "-", "-"};
    if (v->ms) {
        char decimal = english ? '.' : ',';
        snprintf(values[0], sizeof values[0], "%u%c%u", v->fps10/10, decimal, v->fps10%10);
        snprintf(values[1], sizeof values[1], "%u%c%u", v->kbps/1000, decimal, v->kbps/100%10);
        snprintf(values[2], sizeof values[2], "%u", v->queue_ms);
    }
    for (int i = 0; i < 3; ++i) {
        text(96+162*i, 465, 152, BODY, MUTED, labels[i], false);
        text(96+162*i, 493, 152, LABEL, FOCUS, values[i], false);
    }
    char lost[16] = "-", dropped[16] = "-", line[64];
    if (v->ms) snprintf(lost, sizeof lost, "%u", v->lost);
    if (v->ms && v->drops_known) snprintf(dropped, sizeof dropped, "%u", v->drops);
    snprintf(line, sizeof line, TR("Потери   %s", "Lost   %s"), lost);
    text(96, 520, 224, BODY, v->lost ? AMBER : MUTED, line, false);
    snprintf(line, sizeof line, TR("Сброс UDP   %s", "UDP drops   %s"), dropped);
    text(326, 520, 246, BODY, v->drops_known && v->drops ? AMBER : MUTED, line, false);
}

static void controller_status(const Model *m, bool english) {
    const PadStatus *pad = &m->controller;
    if (pad->connected && m->pad_count > 1) {
        char line[64];
        snprintf(line, sizeof line, TR("Геймпады подключены (%u/%u)", "Controllers connected (%u/%u)"),
                 m->pad_count, (unsigned)VIDAA_MAX_PADS);
        text(96, 563, 400, BODY, INK, line, false);
    } else {
        text(96, 563, 400, BODY, INK, pad->connected ? TR("Геймпад подключён", "Controller connected") :
             TR("Геймпад не подключён", "No controller connected"), false);
    }
    if (!pad->connected) return;
    if (pad->battery >= 0) {
        char battery[16];
        snprintf(battery, sizeof battery, "%d%%", pad->battery);
        text(498, 563, 74, BODY, pad->battery <= 15 ? AMBER : FOCUS, battery, true);
    }
    const bool enabled[] = {pad->touch && !m->settings.touch_off, pad->motion, pad->rumble && !m->settings.rumble_off};
    const char *names[] = {TR("Тачпад", "Touchpad"), TR("Движение", "Motion"), TR("Вибрация", "Rumble")};
    for (int i = 0; i < 3; ++i) {
        int x = 96+162*i;
        box(x, 584, 20, 20, 6, enabled[i] ? FOCUS : TILE);
        text(x, 600, 20, BODY, enabled[i] ? BG : MUTED, enabled[i] ? "+" : "-", true);
        text(x+28, 601, 124, BODY, enabled[i] ? INK : MUTED, names[i], false);
    }
    if (m->needs_second_account)
        text(96, 627, 476, BODY, AMBER,
             TR("Для 2+ игроков на PS5 нужен второй аккаунт", "PS5 needs a 2nd account for extra players"), false);
    else if (pad->ds.triggers || pad->ds.hd)
        text(96, 627, 476, BODY, FOCUS,
             pad->ds.hd ? TR("Курки и HD отдача доступны", "Triggers + HD haptics available") :
                          TR("Адаптивные курки доступны", "Adaptive triggers available"), false);
}

static void stream_panel(const Model *m, bool english) {
    if (m->rest_confirm) {
        rest_confirm_dialog(m, english);
        return;
    }
    box(64, 24, 540, 654, 24, BG);
    text(96, 76, 218, TITLE, INK, TR("Игра", "Play"), false);
    char mode[64];
    snprintf(mode, sizeof mode, "%s  /  %s  /  %up", m->video.software ? "CPU" : "MI",
             m->video.info.pq && m->video.info.bt2020 ? "HDR PQ" : video_stream_name(m->video.stream), m->video.height);
    text(320, 74, 252, BODY, FOCUS, mode, true);
    char smoothing[96];
    unsigned delay = quality_delay(m->settings.quality);
    if (m->settings.quality.smoothing == QUALITY_AUTO)
        snprintf(smoothing, sizeof smoothing, TR("<   Авто   %u мс   >", "<   Auto   %u ms   >"), m->video.delay_ms);
    else if (delay) snprintf(smoothing, sizeof smoothing, TR("<   Сглаживание   %u мс   >", "<   Smoothing   %u ms   >"), delay);
    else snprintf(smoothing, sizeof smoothing, "%s", TR("<   Сглаживание   Выкл.   >", "<   Smoothing   Off   >"));
    const char *corners[STATS_COUNT] = {
        [STATS_OFF] = TR("Выкл.", "Off"),
        [STATS_TOP_LEFT] = TR("Слева вверху", "Top left"),
        [STATS_TOP_RIGHT] = TR("Справа вверху", "Top right"),
        [STATS_BOTTOM_LEFT] = TR("Слева внизу", "Bottom left"),
        [STATS_BOTTOM_RIGHT] = TR("Справа внизу", "Bottom right")
    };
    unsigned corner = m->settings.stats_corner;
    char stats[96];
    snprintf(stats, sizeof stats, TR("<   Статистика   %s   >", "<   Stats   %s   >"),
             corners[corner < STATS_COUNT ? corner : STATS_OFF]);
    size_t rows[VIDAA_MAX_CONSOLES+1];
    int choices = vidaa_second_choices(m, rows);
    char second[160], name[96];
    int i = m->second_preview;
    if (i > 0 && i < choices) {
        const char *user = display_name(&m->consoles[rows[i]], false);
        snprintf(name, sizeof name, "%d  %s", i, *user ? user : TR("Профиль", "Profile"));
        fit_label(name, 180);
    } else strcpy(name, TR("Авто", "Auto"));
    snprintf(second, sizeof second, TR("<  Игрок 2    %s  >%s", "<  Player 2    %s  >%s"),
             name, i != m->second_choice ? "    OK" : "");
    const char *items[MENU_COUNT] = {
        [MENU_RESUME] = TR("Продолжить", "Resume"),
        [MENU_DELAY] = smoothing,
        [MENU_QUALITY] = TR("Качество игры", "Stream settings"),
        [MENU_STATS] = stats,
        [MENU_RUMBLE] = m->settings.rumble_off ? TR("<   Вибрация   Выкл.   >", "<   Rumble   Off   >") :
                                               TR("<   Вибрация   Вкл.   >", "<   Rumble   On   >"),
        [MENU_TOUCH] = m->settings.touch_off ? TR("<   Тачпад   Выкл.   >", "<   Touchpad   Off   >") :
                                              TR("<   Тачпад   Вкл.   >", "<   Touchpad   On   >"),
        [MENU_SECOND] = second,
        [MENU_RESTART] = TR("Переподключиться", "Reconnect"),
        [MENU_DISCONNECT] = TR("Отключиться", "Disconnect"),
        [MENU_REST] = m->pair_ps4 ? TR("Режим покоя PS4", "Put PS4 in rest mode") :
                                    TR("Режим покоя PS5", "Put PS5 in rest mode")
    };
    for (int i = 0, row = 0; i < MENU_COUNT; ++i) {
        if (i == MENU_SECOND && choices == 1) continue;
        button(96, 90+row*(choices > 1 ? 35 : 39), 476, choices > 1 ? 29 : 32, m->stream_focus == i, items[i]);
        ++row;
    }
    stream_stats(&m->video.window, english);
    box(96, 532, 476, 2, 0, TILE);
    controller_status(m, english);
    Notice warning = m->notice == REST_FAILED ? REST_FAILED : m->storage_error ? NO_STORE : HINT;
    if (m->stream_focus == MENU_SECOND && !warning) {
        text(96, 650, 476, BODY, m->second_busy ? AMBER : MUTED,
             m->second_busy ? TR("Профиль занят или недоступен", "Profile busy or unavailable") :
             TR("Стрелки   Выбор     OK   Применить", "Arrows   Select     OK   Apply"), false);
        return;
    }
    text(96, 650, 476, BODY, warning ? AMBER : MUTED, warning ? notes[warning][english] :
         TR("Назад / Share + Options   •   В игру", "Back / Share + Options   •   Resume"), false);
}

/* Keep the small in-game panel stable during long stalls or a counter reset. */
static void stat_number(char out[8], uint64_t value, char decimal) {
    if (value > (decimal ? 9999u : 999u)) strcpy(out, "999+");
    else if (decimal) snprintf(out, 8, "%u%c%u", (unsigned)value / 10, decimal, (unsigned)value % 10);
    else snprintf(out, 8, "%u", (unsigned)value);
}

static void play_stats(const VideoStatus *v, int x, int y, bool english) {
    const VideoWindow *w = &v->window;
    char fps[8] = "-", rate[8] = "-", lost[8] = "-", rtt[8] = "-", delay[8] = "-";
    if (w->ms) {
        /* Accepted pictures per second, distinct from reception and panel refresh. */
        char decimal = english ? '.' : ',';
        stat_number(fps, ((uint64_t)w->submitted * 10000 + w->ms / 2) / w->ms, decimal);
        stat_number(rate, ((uint64_t)w->kbps + 50) / 100, decimal);
        stat_number(lost, w->lost, 0);
        stat_number(delay, v->delay_ms, 0);
        if (v->core.available && v->core.rtt_present)
            stat_number(rtt, ((uint64_t)v->core.rtt_us + 500) / 1000, 0);
    }
    box(x, y, 440, 78, 14, BG);
    char line[80];
    snprintf(line, sizeof line, TR("Подача  %s кадр/с", "Submitted  %s FPS"), fps);
    text(x+16, y+31, 232, BODY, FOCUS, line, false);
    snprintf(line, sizeof line, TR("%s Мбит/с", "%s Mbps"), rate);
    text(x+264, y+31, 160, BODY, INK, line, true);
    snprintf(line, sizeof line, TR("Потери %s", "Lost %s"), lost);
    text(x+16, y+61, 132, BODY, w->ms && w->lost ? AMBER : MUTED, line, false);
    snprintf(line, sizeof line, TR("RTT %s мс", "RTT %s ms"), rtt);
    text(x+148, y+61, 132, BODY, MUTED, line, true);
    snprintf(line, sizeof line, TR("%s %s мс", "%s %s ms"),
             v->automatic ? TR("Авто", "Auto") : TR("Буфер", "Buffer"), delay);
    text(x+280, y+61, 154, BODY, MUTED, line, true);
}

/* Preserve the software decoder's pitched frame. On MI the same widgets
 * sit on the transparent ARGB layer above the video plane. */
void vidaa_draw_overlay(const Model *m, uint32_t *pixels, int width, int height, int stride) {
    if (m->page != PLAYING || m->stream_menu || m->display_blocked) return;
    bool english = m->settings.english;
    g_pixels = pixels;
    g_w = width;
    g_h = height;
    g_stride = stride;
    bool warning_visible = m->low_battery && m->controller.connected &&
                           m->controller.battery >= 0 && m->controller.battery <= 15;
    unsigned corner = m->settings.stats_corner;
    if (corner > STATS_OFF && corner < STATS_COUNT) {
        bool right = corner == STATS_TOP_RIGHT || corner == STATS_BOTTOM_RIGHT;
        bool bottom = corner == STATS_BOTTOM_LEFT || corner == STATS_BOTTOM_RIGHT;
        int top = bottom ? 604 : right && warning_visible ? 110 : 38;
        play_stats(&m->video, right ? 792 : 48, top, english);
    }
    if (!warning_visible) return;
    char warning[96];
    snprintf(warning, sizeof warning, TR("Низкий заряд геймпада   %d%%", "Controller battery low   %d%%"),
             m->controller.battery);
    box(792, 38, 440, 60, 16, BG);
    text(808, 76, 408, LABEL, AMBER, warning, true);
}

void vidaa_draw(const Model *m, uint32_t *pixels, int width, int height) {
    bool english = m->settings.english;
    g_pixels = pixels;
    g_w = g_stride = width;
    g_h = height;
    if (m->page == PLAYING) {
        if (m->display_blocked) {
            box(0, 0, 1280, 720, 0, BG);
            if (!m->stream_menu) {
                text(90, 316, 1100, TITLE, INK, TR("Консоль временно скрыла изображение",
                     "The console has temporarily hidden the video"), true);
                text(90, 375, 1100, LABEL, MUTED, TR("На этом экране дистанционная игра недоступна.",
                     "Remote Play is unavailable on this screen."), true);
                text(90, 450, 1100, BODY, FOCUS, TR("Назад / Share + Options   •   Меню игры",
                     "Back / Share + Options   •   In-game menu"), true);
            }
        } else memset(pixels, 0, (size_t)width*height*4);
        if (m->stream_menu) stream_panel(m, english);
        else vidaa_draw_overlay(m, pixels, width, height, width);
        return;
    }
    if (vidaa_home_menu(m->page) || m->page == PICK_CONSOLE || m->page == PICK_PROFILE ||
        m->page == LOCAL_NAMES || m->page == EDIT_NAME) {
        backdrop();
        if (m->page == PICK_CONSOLE) console_cards(m, english);
        else if (m->page == PICK_PROFILE || m->page == LOCAL_NAMES) profile_screen(m, english);
        else if (m->page == EDIT_NAME) name_editor(m, english);
        else home(m, english);
        return;
    }
    if (m->page == DIAGNOSTICS) box(0, 0, 1280, 720, 0, BG);
    else backdrop();
    box(80, 63, 30, 10, 3, FOCUS);
    box(90, 53, 10, 30, 3, FOCUS);
    box(117, 60, 10, 10, 5, INK);
    box(130, 70, 10, 10, 5, INK);
    text(155, 78, 640, TITLE, INK, VIDAA_NAME, false);
    bool entry = m->page == NICKNAME || m->page == SONY_CODE;
    bool qr = m->page == PHONE_QR || m->page == SONY_QR;
    bool waiting = m->page == SCANNING || m->page == CONNECTING || m->page == LINKING ||
                   m->page == VERIFYING || m->page == RESOLVING || m->page == RELOCATING ||
                   m->page == WAKING || m->page == RETRYING || m->page == RESTING;
    const char *label = m->logging == LOG_ACTIVE ? TR("Журнал на ПК включён", "PC logging on") :
                        m->logging == LOG_CONNECTING ? TR("Подключаем ПК...", "Connecting to PC...") :
                        m->logging == LOG_FAILED ? TR("Нет связи с ПК", "PC unavailable") :
                        (entry || qr) && m->target.ip[0] ? m->target.ip : TR("Для VIDAA", "For VIDAA");
    text(890, 76, 310, BODY, m->logging == LOG_FAILED ? AMBER :
         m->logging == LOG_ACTIVE ? FOCUS : MUTED, label, true);
    box(80, 110, 1120, 2, 0, TILE);
    if (m->page == QUALITY) quality_screen(m, english);
    else if (m->page == DIAGNOSTICS) diagnostics(m, english);
    else if (entry) account_entry(m, english);
    else if (qr) account_qr(m, english);
    else if (m->page == FORGET) {
        text(100, 212, 1080, HERO, INK, TR("Удалить эту привязку?", "Remove this pairing?"), true);
        current_label(m, english, PICK_CONSOLE, 100, 260, 1080);
        char address[64];
        snprintf(address, sizeof address, "%s   •   %s", m->pair_ps4 ? "PS4" : "PS5", m->settings.pair.ip);
        text(100, 294, 1080, LABEL, MUTED, address, true);
        current_label(m, english, PICK_PROFILE, 100, 328, 1080);
        text(100, 374, 1080, LABEL, MUTED, TR("Для подключения понадобится новый код.", "You will need a new pairing code."), true);
        button(280, 420, 345, 68, !m->focus, TR("Отмена", "Cancel"));
        button(655, 420, 345, 68, m->focus, TR("Забыть", "Forget"));
    } else if (m->page == SIGN_OUT) {
        text(100, 260, 1080, HERO, INK, TR("Выйти из всех аккаунтов PSN на ТВ?", "Sign out of every PSN account on this TV?"), true);
        text(100, 325, 1080, LABEL, MUTED, TR("Сохранённые сеансы PSN будут удалены с этого ТВ.", "Saved PSN sessions will be removed from this TV."), true);
        text(100, 365, 1080, LABEL, MUTED, TR("Привязки для игры по локальной сети останутся.", "Local network pairings will be kept."), true);
        button(280, 420, 345, 68, !m->focus, TR("Отмена", "Cancel"));
        button(655, 420, 345, 68, m->focus, TR("Выйти", "Sign out"));
    } else if (waiting) {
        bool closing = m->page == RETRYING && m->notice == WAIT_DECODER;
        const char *msg = m->page == SCANNING ? TR("Поиск консолей в сети...", "Looking for consoles...") :
                          m->page == RELOCATING ? TR("Ищем новый адрес консоли...", "Looking for the console's new address...") :
                          m->page == WAKING ? TR("Пробуждаем консоль...", "Waking the console...") :
                          closing ? TR("Завершаем прошлый сеанс...", "Closing the previous session...") :
                          m->page == RETRYING ? TR("Восстанавливаем соединение...", "Reconnecting...") :
                          m->page == RESTING ? TR("Переводим консоль в режим покоя...", "Putting the console in rest mode...") :
                          m->page == RESOLVING ? TR("Получаем Account ID...", "Looking up the Account ID...") :
                          m->page == VERIFYING ? TR("Проверка консоли...", "Checking the console...") :
                          m->page == LINKING ? TR("Сопряжение с консолью...", "Pairing with the console...") :
                          TR("Подключение...", "Connecting...");
        text(80, 330, 1120, HERO, FOCUS, msg, true);
        char progress[160];
        const char *hint = m->page == CONNECTING && m->video.software ?
            TR("Резервный режим 540p 30 кадров/с", "Software fallback 540p 30 fps") : "";
        if (m->page == RESTING) {
            hint = m->rest_sent ?
                TR("Ожидаем подтверждение режима покоя до 25 секунд.", "Waiting up to 25 seconds for rest mode confirmation.") :
                TR("Отправляем команду перехода в режим покоя...", "Sending rest mode command...");
        } else if (m->page == WAKING) {
            hint = TR("Ждём ответа консоли до 25 секунд.", "Waiting up to 25 seconds for the console to respond.");
        } else if (closing) {
            hint = TR("Затем проверим связь с консолью.", "We will then check the console connection.");
        } else if (m->page == RETRYING) {
            snprintf(progress, sizeof progress, TR("Попытка %u из 10", "Attempt %u of 10"), m->retries ? m->retries : 1);
            hint = progress;
        } else if ((m->page == SCANNING || m->page == RELOCATING) && m->searched) {
            snprintf(progress, sizeof progress, TR("Адресных запросов: %u", "Direct requests: %u"), m->searched);
            hint = progress;
        }
        text(80, 404, 1120, LABEL, MUTED, hint, true);
        if (m->storage_error && (m->page == RETRYING || m->page == CONNECTING))
            text(80, 456, 1120, LABEL, AMBER, notes[NO_STORE][english], true);
    } else form(m, english);
    box(80, 629, 1120, 2, 0, TILE);
    text(80, 673, 1120, BODY, MUTED, m->page == RESTING ? TR("Назад   Отключиться", "Back   Disconnect") :
        waiting ? TR("Назад   Отмена", "Back   Cancel") :
        m->page == QUALITY ? TR("Вверх / вниз   Выбор        Влево / вправо или L1 / R1   Изменить        Назад   Отмена",
                                "Up / down   Navigate        Left / right or L1 / R1   Change        Back   Cancel") :
        entry ? TR("Стрелки   Выбор        OK   Ввод        AB / ab   Регистр        <   Стереть        Назад   Вернуться",
                   "Arrows   Navigate        OK   Enter        AB / ab   Case        <   Delete        Back   Return") :
        m->page == DIAGNOSTICS ? (m->logging == LOG_ACTIVE || m->logging == LOG_CONNECTING ?
          TR("OK   Сменить QR-код      0   Отключить журнал на ПК      Назад   Вернуться",
             "OK   Switch QR code      0   Stop PC logging      Back   Return") :
          TR("OK   Сменить QR-код      0   Включить журнал на ПК      Назад   Вернуться",
             "OK   Switch QR code      0   Start PC logging      Back   Return")) :
        m->page == PHONE_QR ? TR("Назад   Закрыть QR-код", "Back   Close QR code") :
        m->page == SONY_QR && m->core_qr ? TR("Назад   Отмена", "Back   Cancel") :
        m->page == SONY_QR ? TR("OK   Ввести код         Назад   Вернуться", "OK   Enter code         Back   Return") :
        TR("Стрелки   Выбор         OK   Подтвердить         Назад   Вернуться", "Arrows   Navigate         OK   Confirm         Back   Return"), false);
}
