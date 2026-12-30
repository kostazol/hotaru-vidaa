/* vidaa/draw.c - software UI. All geometry uses a 1280x720 design grid. */
#include "directory.h"
#include "version.h"
#include "../src/vendor/qrcodegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned pos; int x, y, w, h, advance; } Glyph;
#include "resources.h"

enum { BG = 0x0b172b, TILE = 0x1b304a, FOCUS = 0x81f5ce, INK = 0xf2f6ff, MUTED = 0xb4c9df,
       AMBER = 0xffc686, CRITICAL = 0xff948e };
enum { BODY, LABEL, TITLE, HERO, DISPLAY, FONT_COUNT };
static int g_w, g_h, g_stride;
static uint32_t *g_pixels;

static int px(int x) { return x * g_w / 1280; }

#ifdef HOTARU_LAYOUT_TEST
static void check_bounds(int x, int y, int width, int height) {
    if (x < 0 || y < 0 || px(x)+width > g_w || px(y)+height > g_h) {
        fprintf(stderr, "Overflow at %d,%d: %dx%d in %dx%d\n", x, y, width, height, g_w, g_h);
        abort();
    }
}
#endif

static void box(int x, int y, int w, int h, int r, unsigned color) {
    int width = px(w), height = px(h), radius = px(r);
#ifdef HOTARU_LAYOUT_TEST
    check_bounds(x, y, width, height);
#endif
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
    [UNKNOWN_ACCOUNT] = {"На ТВ нет профиля с таким Account ID.", "No matching profile on this TV."},
    [ID_SAVED] = {"Сетевой ID сохранён на ТВ.", "Online ID saved on this TV."},
    [ALREADY_LINKED] = {"Этот профиль уже привязан к консоли.", "This profile is already linked to this console."},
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
#ifdef HOTARU_LAYOUT_TEST
    check_bounds(x, y, dw, dh);
#endif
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

static void menu_header(const Model *m, bool english) {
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
    } else if ((m->page == PHONE_QR || m->page == SONY_QR || m->page == NICKNAME ||
                m->page == SONY_CODE) && m->target.ip[0]) {
        text(466, 65, 260, BODY, MUTED, m->target.ip, true);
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
}

static bool waiting_page(Page p) {
    return p == SCANNING || p == CONNECTING || p == LINKING || p == VERIFYING ||
           p == RESOLVING || p == RELOCATING || p == WAKING || p == RETRYING || p == RESTING;
}

/* Place keycaps and icons by the actual width of the translated hint. */
static int key_hint(int x, enum Icon symbol, const char *key, const char *label) {
    if (key) {
        box(x, 659, 40, 27, 6, 0x7091ac);
        box(x+1, 660, 38, 25, 5, BG);
        text(x, 680, 40, BODY, INK, key, true);
        x += 50;
    } else {
        icon(symbol, x, symbol == I_BACK ? 660 : 661, 23, MUTED);
        x += symbol == I_ARROWS ? 30 : 32;
    }
    int w = (measure(label, BODY)*1280+g_w-1)/g_w;
#ifdef HOTARU_LAYOUT_TEST
    if (x+w > 1216) {
        fprintf(stderr, "Footer overflow at %d: %s\n", x, label);
        abort();
    }
#endif
    text(x, 680, w, BODY, INK, label, false);
    return x+w+34;
}

static void menu_footer(const Model *m, bool english, bool quick) {
    box(64, 634, 1152, 1, 0, 0x324d65);
    Page p = m->page;
    int x = 64;
    const char *back = TR("Назад", "Back");
    if (p == DIAGNOSTICS) {
        bool on = m->logging == LOG_ACTIVE || m->logging == LOG_CONNECTING;
        x = key_hint(x, I_INFO, "OK", TR("Сменить QR-код", "Switch QR code"));
        x = key_hint(x, I_INFO, "0", on ? TR("Отключить журнал на ПК", "Stop PC logging") :
                     TR("Включить журнал на ПК", "Start PC logging"));
    } else if (p == PICK_PROFILE || p == PROFILES || p == PROFILE_DETAIL) {
        DirectoryRow rows[DIRECTORY_MAX];
        int n = directory_rows(m, p, rows);
        bool player = m->focus >= 0 && m->focus < n && rows[m->focus].kind == ROW_PLAYER;
        x = key_hint(x, I_VERTICAL, NULL, TR("Выбор", "Select"));
        if (m->panel) {
            x = key_hint(x, I_PREV, NULL, TR("К списку", "To list"));
            if (m->panel != PANEL_DEVICES)
                x = key_hint(x, I_INFO, "OK", m->panel == PANEL_LOOKUP ? TR("Поиск", "Search") :
                    m->reveal_id ? TR("Скрыть ID", "Hide ID") : TR("Показать ID", "Show ID"));
        } else {
            x = key_hint(x, I_INFO, "OK", player && p == PICK_PROFILE ? TR("Выбрать", "Choose") :
                         player ? TR("Открыть профиль", "Open profile") :
                         p == PROFILE_DETAIL && !m->focus ? TR("Изменить", "Edit") : TR("Открыть", "Open"));
            if (player || p == PROFILE_DETAIL)
                x = key_hint(x, I_NEXT, NULL, p == PICK_PROFILE ? TR("Имя и данные профиля", "Name and profile details") :
                             TR("Данные профиля", "Profile details"));
        }
    } else if (p == SWITCH_PLAYER) {
        x = key_hint(x, I_VERTICAL, NULL, TR("Выбор", "Select"));
        x = key_hint(x, I_INFO, "OK", TR("Подтвердить", "Confirm"));
        back = TR("Отмена", "Cancel");
    } else if (p == QUALITY) {
        x = key_hint(x, I_VERTICAL, NULL, TR("Выбор", "Select"));
        x = key_hint(x, I_ARROWS, NULL, TR("Изменить  /  L1 и R1", "Adjust  /  L1 and R1"));
        x = key_hint(x, I_INFO, "OK", m->focus == 7 ? TR("Сохранить", "Save") : TR("Изменить", "Change"));
        back = TR("Отмена", "Cancel");
    } else if (p == PHONE_QR || p == SONY_QR) {
        if (p == SONY_QR && !m->core_qr)
            x = key_hint(x, I_INFO, "OK", TR("Ввести код", "Enter code"));
        back = p == PHONE_QR ? TR("Закрыть QR-код", "Close QR code") : TR("Отмена", "Cancel");
    } else if (waiting_page(p)) {
        back = p == RESTING && m->player_switch == SWITCH_REST ? TR("Не будить PS5", "Cancel wake-up") :
               p == RESTING ? TR("Отключиться", "Disconnect") : TR("Отмена", "Cancel");
    } else if (p == PLAYING) {
        back = TR("Меню игры  /  Share + Options", "Game menu  /  Share + Options");
    } else {
        bool confirm = p == FORGET || p == SIGN_OUT || m->rest_confirm;
        bool edit = vidaa_editing(p);
        if (edit) {
            icon(I_VERTICAL, x, 660, 23, MUTED);
            x += 24;
        }
        x = key_hint(x, edit || p == PICK_CONSOLE || confirm ? I_ARROWS : I_VERTICAL, NULL, TR("Выбор", "Select"));
        /* Keep the established Home slots beside the power action. */
        bool home = p == HOME && !confirm;
        if (home) x = 200;
        if (quick && !confirm) {
            key_hint(x, I_ARROWS, NULL, TR("Игрок", "Player"));
            x += 143;
        }
        int ok = x;
        x = key_hint(x, I_INFO, "OK", edit ? TR("Ввод", "Enter") :
                     confirm ? TR("Подтвердить", "Confirm") : TR("Открыть", "Open"));
        if (home) x = ok + 168;
        if (p == NICKNAME || p == SONY_CODE) {
            x = key_hint(x, I_INFO, "AB", TR("Регистр", "Case"));
            x = key_hint(x, I_INFO, "<", TR("Стереть", "Delete"));
        }
        if (confirm) back = TR("Отмена", "Cancel");
        else if (p == HOME || (p == PICK_CONSOLE && m->initial_picker)) back = TR("Выход", "Exit");
    }
    key_hint(x, I_BACK, NULL, back);
}

static void action_button(int x, int y, int w, int h, bool active, enum Icon id, const char *label) {
    unsigned fg = active ? BG : INK;
    button_frame(x, y, w, h, active);
    icon(id, x+20, y+h/2-12, 24, active ? BG : MUTED);
    text(x+58, y+h/2+8, w-101, LABEL, fg, label, false);
    icon(I_NEXT, x+w-36, y+h/2-10, 20, active ? BG : MUTED);
}

static void choice_button(int x, int y, int w, int h, bool active, const char *label) {
    unsigned hint = active ? BG : MUTED;
    button_frame(x, y, w, h, active);
    icon(I_PREV, x+14, y+h/2-10, 20, hint);
    text(x+38, y+h/2+8, w-76, LABEL, active ? BG : INK, label, true);
    icon(I_NEXT, x+w-34, y+h/2-10, 20, hint);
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
        case HOME_PROFILES: return TR("Профили", "Profiles");
        case HOME_CONSOLES: return TR("Консоли", "Consoles");
        case HOME_FIND: return TR("Найти консоль", "Find console");
        case HOME_MANUAL_IP: return TR("Ввести IP вручную", "Enter IP manually");
        case HOME_LANGUAGE: return TR("Язык   /   English", "Language   /   Русский");
        case HOME_SIGN_OUT: return TR("Выйти из PSN на ТВ", "Sign out of PSN on this TV");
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

static unsigned badge(const Model *m, size_t index) {
    for (size_t i = 0; i < index; ++i)
        if (same_account(&m->consoles[index].pair, &m->consoles[i].pair)) return (unsigned)i;
    return (unsigned)index;
}

static void player_name(const Model *m, size_t index, char line[128]) {
    bool english = m->settings.english;
    const SavedConsoleInfo *e = &m->consoles[index];
    const char *name = display_name(e, false);
    if (*name) { snprintf(line, 128, "%s", name); return; }
    unsigned suffix = account_number(&e->pair) % 10000;
    for (size_t i = 0; i < m->console_count; ++i) {
        const SavedConsoleInfo *other = &m->consoles[i];
        if (!same_account(&e->pair, &other->pair) && !*display_name(other, false) &&
            account_number(&other->pair) % 10000 == suffix) {
            snprintf(line, 128, TR("Игрок %u", "Player %u"), badge(m, index)+1);
            return;
        }
    }
    snprintf(line, 128, TR("Игрок %04u", "Player %04u"), suffix);
}

static void device_name(const SavedConsoleInfo *e, char line[128]) {
    const char *name = display_name(e, true);
    const char *gen = e->ps4 ? "PS4" : "PS5";
    if (!*name || !strcmp(name, gen)) name = e->pair.ip;
    snprintf(line, 128, "%s  •  %s", gen, name);
}

static void directory_button(int x, int y, int h, bool active, enum Icon symbol, int portrait,
                             const char *label, const char *description, bool selected) {
    unsigned fg = active ? BG : INK, hint = active ? BG : MUTED;
    int mid = y+h/2;
    button_frame(x, y, 650, h, active);
    if (portrait >= 0) avatar(x+28, mid-18, portrait);
    else icon(symbol, x+28, mid-17, 34, active ? BG : FOCUS);
    char line[192];
    snprintf(line, sizeof line, "%s", label);
    fit_label(line, 509);
    text(x+88, mid+(*description ? -3 : 8), 509, LABEL, fg, line, false);
    if (*description) {
        snprintf(line, sizeof line, "%s", description);
        fit_label(line, 509);
        text(x+88, mid+24, 509, BODY, hint, line, false);
    }
    icon(selected ? I_OK : I_NEXT, x+602, mid-12, 24, selected && !active ? FOCUS : hint);
}

static void settings_screen(const Model *m, bool english) {
    char device[128] = "";
    if (m->active_console < m->console_count) device_name(&m->consoles[m->active_console], device);
    else snprintf(device, sizeof device, "%s", m->pair_ps4 ? "PS4" : "PS5");
    fit_label(device, 465);
    text(64, 272, 465, LABEL, FOCUS, device, false);
    text(64, 350, 465, DISPLAY, INK, TR("Настройки", "Settings"), false);
    text(64, 411, 465, LABEL, MUTED, TR("Имена профилей на этом ТВ", "Profile names on this TV"), false);
    text(64, 447, 465, LABEL, MUTED, TR("общие для всех консолей.", "are shared across consoles."), false);
    if (m->notice != HINT) text(64, 534, 470, BODY, AMBER, notes[m->notice][english], false);
    HomeAction actions[HOME_ACTION_COUNT];
    int count = vidaa_home_actions(m, actions);
    int top = 369 - (count*84+48)/2;
    for (int i = 0; i < count; ++i) {
        HomeAction a = actions[i];
        const char *sub = a == HOME_PROFILES ? TR("Имя на ТВ, данные PSN и привязки", "TV name, PSN details and linked consoles") :
                          a == HOME_CONSOLES ? TR("Название, адрес и добавление приставки", "Name, address and adding a console") : "";
        enum Icon icon_id = a == HOME_PROFILES ? I_USERS : a == HOME_CONSOLES ? I_CONSOLE :
                            a == HOME_LANGUAGE ? I_NET : a == HOME_SIGN_OUT ? I_EXIT : I_PULSE;
        int height = *sub ? 94 : 70;
        directory_button(566, top, height, m->focus == i, icon_id, -1,
                         home_action_label(a, m->console_state, english), sub, false);
        top += height+14;
    }
}

static void profile_facts(const Model *m, size_t index, bool english) {
    const SavedConsoleInfo *e = &m->consoles[index];
    bool confirm = m->page == CONFIRM_ID;
    const char *nick = confirm ? m->nickname : e->user;
    box(754, 205, 462, 390, 18, 0x3e5976);
    box(755, 206, 460, 388, 17, 0x132d46);
    icon(I_INFO, 782, 232, 24, FOCUS);
    text(818, 252, 370, LABEL, INK, TR("Данные профиля", "Profile details"), false);
    text(782, 290, 396, BODY, MUTED, TR("Сетевой ID PSN", "PSN online ID"), false);
    char line[128];
    snprintf(line, sizeof line, "%s", *nick ? nick : TR("Не сохранён", "Not saved"));
    fit_label(line, 390);
    text(782, 318, 390, LABEL, INK, line, false);
    text(782, 358, 258, BODY, MUTED, "Account ID", false);
    uint64_t id = account_number(&e->pair);
    bool reveal = m->panel == PANEL_ID && m->reveal_id;
    if (reveal) snprintf(line, sizeof line, "%llu", (unsigned long long)id);
    else snprintf(line, sizeof line, "•••• •••• %04u", (unsigned)(id % 10000));
    text(782, 387, 260, LABEL, INK, line, false);
    if (!confirm) button(1053, 340, 136, 50, m->panel == PANEL_ID,
                         reveal ? TR("Скрыть", "Hide") : TR("Показать", "Show"));
    int y = 439;
    if (!*nick && !confirm) {
        action_button(782, 411, 407, 47, m->panel == PANEL_LOOKUP, I_FIND,
                      TR("Найти по нику PSN", "Find by PSN online ID"));
        y = 493;
    }
    int count = 0;
    for (size_t i = 0; i < m->console_count; ++i) count += same_account(&e->pair, &m->consoles[i].pair);
    snprintf(line, sizeof line, "%s", TR("Привязанные консоли", "Linked consoles"));
    if (count > 2) snprintf(line+strlen(line), sizeof line-strlen(line), "   %d-%d / %d",
                            m->linked_offset+1, m->linked_offset+2, count);
    text(782, y, 405, BODY, m->panel == PANEL_DEVICES ? FOCUS : MUTED, line, false);
    int pos = 0;
    for (size_t i = 0; i < m->console_count; ++i) {
        const SavedConsoleInfo *device = &m->consoles[i];
        if (!same_account(&e->pair, &device->pair) || pos++ < m->linked_offset) continue;
        device_name(device, line);
        fit_label(line, 364);
        y += 34;
        icon(I_CONSOLE, 782, y-20, 23, MUTED);
        text(818, y, 364, LABEL, INK, line, false);
        if (pos == m->linked_offset+2) break;
    }
}

static void directory_screen(const Model *m, bool english) {
    DirectoryRow rows[DIRECTORY_MAX];
    Page p = m->page;
    int count = directory_rows(m, p, rows);
    if (!count) return;
    int focus = m->focus >= 0 && m->focus < count ? m->focus : 0;
    bool people = p == PROFILES || p == PICK_PROFILE || p == PROFILE_DETAIL || p == CONFIRM_ID;
    char title[128], kicker[128] = "", hint[128] = "", hint2[128] = "";
    const SavedConsoleInfo *device = m->device < m->console_count ? &m->consoles[m->device] : NULL;
    const char *heading = p == PROFILES ? TR("Профили", "Profiles") :
        p == PICK_PROFILE ? TR("Кто играет?", "Who's playing?") :
        p == PROFILE_DETAIL ? TR("Профиль", "Profile") :
        p == CONFIRM_ID ? TR("Совпадение по Account ID", "Matching account ID") :
        p == CONSOLES ? TR("Консоли", "Consoles") :
        p == REUSE_PROFILE ? TR("Добавить профиль", "Add profile") :
        p == UNLINK_PROFILE ? TR("Удалить привязку", "Remove pairing") :
        TR("Выберите консоль", "Choose a console");
    if (people) {
        text(64, 159, 720, HERO, INK, heading, false);
        if (p == PICK_PROFILE && device) {
            device_name(device, kicker);
            fit_label(kicker, 446);
            text(770, 155, 446, LABEL, FOCUS, kicker, false);
        }
        size_t user = p == PROFILE_DETAIL || p == CONFIRM_ID ? m->person : rows[focus].index;
        if (user < m->console_count && rows[focus].kind != ROW_ADD_PLAYER) profile_facts(m, user, english);
        else {
            text(760, 344, 456, LABEL, INK, TR("Добавить профиль", "Add profile"), false);
            text(760, 391, 456, BODY, MUTED, p == PICK_PROFILE ?
                TR("На эту консоль, без повторного ввода IP.", "On this console without re-entering the IP.") :
                TR("Понадобится код с экрана консоли.", "You will need the code from your console."), false);
        }
    } else {
        if (p == CONSOLES) {
            strcpy(kicker, TR("Настройки", "Settings"));
            strcpy(hint, TR("Выберите приставку, чтобы увидеть", "Select a console to see its profiles"));
            strcpy(hint2, TR("её профили и изменить название.", "and change its name."));
        } else if (p == LINK_TARGET && m->person < m->console_count) {
            strcpy(kicker, TR("Привязать профиль", "Link profile"));
            player_name(m, m->person, title);
            heading = title;
            strcpy(hint, TR("Выберите консоль для этого профиля.", "Choose a console for this profile."));
        } else if (p == ADD_TARGET) {
            strcpy(kicker, TR("Добавить профиль", "Add profile"));
        } else if (p == REUSE_PROFILE) {
            if (m->adding_profile && device) device_name(device, kicker);
            else snprintf(kicker, sizeof kicker, "%s   •   %s", m->target_ps4 ? "PS4" : "PS5", m->target.ip);
            strcpy(hint, TR("Выберите сохранённый профиль", "Select a saved profile to link"));
            strcpy(hint2, TR("для привязки по коду или создайте новый.", "with a code, or add a new one."));
        } else if (device) {
            device_name(device, kicker);
            if (p == CONSOLE_DETAIL) {
                strcpy(kicker, device->ps4 ? "PS4" : "PS5");
                snprintf(title, sizeof title, "%s", *display_name(device, true) ? display_name(device, true) : device->pair.ip);
                heading = title;
                strcpy(hint, TR("Профили этой консоли", "Profiles on this console"));
            } else strcpy(hint, TR("Выберите профиль для удаления привязки.", "Choose which profile to unlink."));
        }
        char line[128];
        snprintf(line, sizeof line, "%s", heading);
        fit_label(line, 470);
        fit_label(kicker, 470);
        text(64, 275, 470, LABEL, FOCUS, kicker, false);
        text(64, 354, 470, HERO, INK, line, false);
        text(64, 409, 470, BODY, MUTED, hint, false);
        text(64, 439, 470, BODY, MUTED, hint2, false);
    }
    int x = people ? 64 : 566, visible = people ? 4 : 6;
    int step = people ? (count < 4 ? 119 : 98) : (count < 5 ? 109 : count == 5 ? 94 : 80);
    int top = (people ? 406 : 365) - (count < visible ? count : visible)*step/2;
    int first = list_start(focus, count, visible, x+662, top, visible*step-14);
    for (int i = first; i < count && i < first+visible; ++i) {
        DirectoryRow row = rows[i];
        size_t index = row.index;
        const SavedConsoleInfo *e = index < m->console_count ? &m->consoles[index] : NULL;
        enum Icon symbol = I_PLUS;
        char line[128] = "", sub[128] = "";
        const char *label = line;
        bool selected = false;
        int face = -1;
        switch (row.kind) {
            case ROW_PLAYER:
                player_name(m, index, line);
                face = (int)badge(m, index);
                selected = p == PICK_PROFILE && index == m->active_console;
                if (!*e->user && !*e->user_alias)
                    strcpy(sub, TR("Сетевой ID не сохранён", "Online ID not saved"));
                else {
                    bool both = *e->user && *e->user_alias;
                    snprintf(sub, sizeof sub, "%s%s%sAccount ID  ...%04u", both ? "PSN  " : "",
                             both ? e->user : "", both ? "   •   " : "", (unsigned)(account_number(&e->pair)%10000));
                }
                break;
            case ROW_DEVICE:
                symbol = I_CONSOLE;
                snprintf(line, sizeof line, "%s", *display_name(e, true) ? display_name(e, true) : e->pair.ip);
                snprintf(sub, sizeof sub, "%s", e->ps4 ? "PS4" : "PS5");
                for (size_t j = 0; j < m->console_count; ++j) {
                    if (!vidaa_same_console(&e->pair, &m->consoles[j].pair)) continue;
                    char name[128];
                    player_name(m, j, name);
                    if (strlen(sub)+strlen(name)+10 >= sizeof sub) break;
                    strcat(sub, "   •   ");
                    strcat(sub, name);
                }
                break;
            case ROW_RENAME:
                if (p == PROFILE_DETAIL) {
                    face = (int)badge(m, index);
                    label = TR("Изменить имя на ТВ", "Edit name on this TV");
                    if (*e->user && !*e->user_alias)
                        strcpy(sub, TR("Используется сетевой ID PSN", "Using your PSN online ID"));
                    else player_name(m, index, sub);
                } else if (e) {
                    symbol = I_SCREEN;
                    label = TR("Изменить название", "Rename console");
                    snprintf(sub, sizeof sub, "%s   •   %s", e->ps4 ? "PS4" : "PS5", e->pair.ip);
                }
                break;
            case ROW_LINK:
                label = TR("Привязать к ещё одной консоли", "Link to another console");
                if (e) device_name(e, sub);
                else strcpy(sub, TR("Выбрать консоль", "Choose a console"));
                break;
            case ROW_ADDRESS: symbol = I_WIFI; label = TR("Сменить IP", "Change IP address"); break;
            case ROW_REMOVE: symbol = I_CROSS; label = TR("Удалить привязку", "Remove pairing"); break;
            case ROW_ADD_PLAYER: label = TR("Добавить профиль", "Add profile"); break;
            case ROW_ADD_DEVICE: label = TR("Добавить консоль", "Add console"); break;
            case ROW_NEW_PLAYER: label = TR("Новый профиль", "New profile"); break;
            case ROW_ACCEPT:
                symbol = I_OK;
                label = TR("Сохранить сетевой ID", "Save online ID");
                if (e) player_name(m, index, sub);
                break;
            case ROW_CANCEL: symbol = I_BACK; label = TR("Назад", "Back"); break;
        }
        directory_button(x, top+(i-first)*step, step-14, focus == i && !m->panel,
                         symbol, face, label, sub, selected);
    }
    if (m->notice != HINT && m->notice != FOUND)
        text(64, 619, 1152, BODY, m->notice == LINKED || m->notice == ID_SAVED ? FOCUS : AMBER,
             notes[m->notice][english], false);
}

static void name_editor(const Model *m, bool english) {
    size_t index = m->rename_user ? m->person : m->device;
    const SavedConsoleInfo *e = index < m->console_count ? &m->consoles[index] : NULL;
    text(72, 131, 1090, HERO, INK, m->rename_user ? TR("Имя игрока на ТВ", "Player name on this TV") :
         TR("Название консоли на ТВ", "Console name on this TV"), false);
    char original[128] = "", counter[24], info[192] = "";
    if (e && m->rename_user) {
        if (*e->user) strcpy(original, e->user);
        else snprintf(original, sizeof original, TR("Игрок %04u", "Player %04u"),
                      (unsigned)(account_number(&e->pair)%10000));
        snprintf(info, sizeof info, "%s   •   Account ID ...%04u   •   %s",
                 *e->user ? e->user : TR("Без сетевого ID", "No online ID"),
                 (unsigned)(account_number(&e->pair)%10000),
                 TR("Для всех консолей на этом ТВ", "For all consoles on this TV"));
    } else if (e) {
        strcpy(original, *e->name ? e->name : e->ps4 ? "PS4" : "PS5");
        device_name(e, info);
    }
    box(78, 159, 1124, 66, 14, TILE);
    bool selected = m->replace_alias && *m->alias;
    if (selected) box(96, 167, 946, 50, 8, 0x275873);
    text(106, 202, 926, TITLE, *m->alias ? INK : MUTED,
         *m->alias ? m->alias : *original ? original : TR("Исходное имя", "Original name"), false);
    snprintf(counter, sizeof counter, "%u / %d", name_length(m->alias), NAME_CHARS);
    text(1056, 200, 125, LABEL, MUTED, counter, true);
    text(80, 259, 1120, BODY, m->notice == HINT ? MUTED : AMBER,
         m->notice == CANNOT_SAVE ? notes[CANNOT_SAVE][english] :
         m->notice == INVALID ? TR("Максимум 24 символа", "Up to 24 characters") : info, false);
    for (int i = 0; i < NAME_KEYS; ++i) {
        char glyph[3];
        button(80+i%10*113, 286+i/10*55, 102, 43, m->focus == i,
               name_letter(i, m->name_russian, m->uppercase, glyph));
    }
    const char *buttons[] = {m->name_russian ? "ABC" : "АБВ", m->uppercase ? "ab" : "AB",
        TR("Пробел", "Space"), TR("Стереть", "Delete"), TR("Очистить", "Clear"), TR("Сохранить", "Save")};
    for (int i = 0; i < NAME_ACTIONS; ++i)
        button(80+i*188, 566, 176, 48, m->focus == NAME_KEYS+i, buttons[i]);
}

static void home_buttons(const Model *m, bool english, bool paired, bool quick, int ordinal) {
    static const enum Icon icons[HOME_ACTION_COUNT] = {
        [HOME_PLAY] = I_PLAY, [HOME_ADD_PROFILE] = I_PLUS, [HOME_SWITCH_PROFILE] = I_USERS,
        [HOME_SWITCH_CONSOLE] = I_CONSOLE, [HOME_QUALITY] = I_SCREEN, [HOME_SETTINGS] = I_GEAR,
        [HOME_CHECK] = I_RETRY, [HOME_REST] = I_MOON,
        [HOME_FIND] = I_FIND, [HOME_MANUAL_IP] = I_EDIT, [HOME_PROFILES] = I_USERS,
        [HOME_CONSOLES] = I_CONSOLE, [HOME_LANGUAGE] = I_NET,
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
            else player_name(m, m->active_console, value);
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
    menu_footer(m, english, count > 1);
    if (m->page == SETTINGS) { settings_screen(m, english); return; }
    bool warning = (paired && m->notice != HINT) || *m->video.failure || m->storage_code;
    console_art(m->settings.paired && m->pair_ps4 && m->page != ADD_CONSOLE,
                warning ? 634 : 583, warning ? 100 : 63, warning ? 511 : 633);
    const char *name = paired && m->active_console < m->console_count ? display_name(&m->consoles[m->active_console], true) : "";
    const char *title = m->page == ADD_CONSOLE ? TR("Добавить консоль", "Add console") :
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
        if (m->page == ADD_CONSOLE && m->notice == HINT)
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
             m->draft_route == ROUTE_AUTO ? TR("Авто (LAN / WAN)", "Auto (LAN / WAN)") :
             m->draft_route == ROUTE_INTERNET ? TR("Интернет", "Internet") : TR("Только LAN", "LAN only"));
    if (m->preset) {
        VideoQuality preset = q;
        quality_set_preset(&preset, m->preset);
        snprintf(values[6], sizeof values[6], TR("%up%u  /  %u Мбит/с", "%up%u  /  %u Mbps"),
                 quality_height(preset), quality_fps(preset), quality_mbps(preset));
    } else snprintf(values[6], sizeof values[6], "%s", TR("Вручную", "Custom"));
    text(64, 145, 520, HERO, INK, TR("Качество игры", "Stream settings"), false);
    static const enum Icon symbols[] = {I_SCREEN, I_PULSE, I_NET, I_ADJUST, I_PLAY, I_WIFI, I_GEAR};
    bool restart = vidaa_needs_restart(m);
    if (restart) text(615, 151, 560, BODY, AMBER,
        TR("После сохранения сеанс начнётся заново.", "Saving restarts the session."), true);
    for (int i=0; i<7; ++i) {
        int y = 179 + i*54;
        bool locked = i == 4 && m->pair_ps4;
        icon(locked ? I_LOCK : symbols[i], 64, y+7, 26, m->focus == i ? FOCUS : MUTED);
        text(107, y+28, 476, LABEL, locked ? MUTED : INK, labels[i], false);
        if (locked) text(615, y+28, 601, LABEL, MUTED, "H.264 (PS4)", true);
        else choice_button(615, y, 601, 40, m->focus == i, values[i]);
    }
    action_button(615, 560, 601, 46, m->focus == 7, I_OK, restart ?
                  TR("Сохранить и переподключиться", "Save and reconnect") : TR("Сохранить", "Save"));
    text(64, 574, 528, BODY, MUTED, m->focus == 5 ?
         TR("Для интернета нужен вход PSN (QR).", "Internet mode requires PSN sign-in (QR).") :
         m->focus == 6 ? TR("Профиль применяется при сохранении.", "Save to apply the selected preset.") :
         TR("Сглаживание добавляет задержку.", "Smoothing adds input latency."), false);
    if (!m->pair_ps4)
        text(64, 602, 528, BODY, q.codec != STREAM_AVC ? AMBER : MUTED,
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
    icon(pc ? I_SCREEN : address ? I_WIFI : account ? I_USER : I_LOCK, 64, 122, 34, FOCUS);
    text(64, 206, 620, HERO, INK, heading, false);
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
    text(64, 268, 643, BODY, MUTED, first, false);
    text(64, 303, 643, BODY, MUTED, second, false);
    char masked[65] = "";
    size_t n = strlen(m->digits);
    for (size_t i = 0; i < n; ++i) strcat(masked, "•");
    const char *placeholder = address ? "___ . ___ . ___ . ___" : account ? TR("До 20 цифр", "Up to 20 digits") :
                              pin ? TR("8 цифр", "8 digits") : TR("4 цифры", "4 digits");
    box(64, 355, 618, 81, 13, TILE);
    text(84, 406, 578, TITLE, n ? INK : MUTED, !n ? placeholder : address || account ? m->digits : masked, false);
    if (m->notice != HINT)
        text(64, 488, 644, BODY, m->notice == FOUND ? FOCUS : AMBER, notes[m->notice][english], false);
    else if (address && m->replace_ip)
        text(64, 488, 644, BODY, MUTED,
             TR("Введите цифру на пульте, чтобы заменить адрес.", "Press a digit on the remote to replace this address."), false);
    else if (address)
        text(64, 488, 644, BODY, MUTED,
             TR("Цифры на пульте, OK после каждой группы.", "Use remote digits and press OK after each group."), false);
    if (pin && m->reuse && m->person < m->console_count) {
        char label[128];
        player_name(m, m->person, label);
        text(64, 545, 610, LABEL, INK, label, false);
        if (m->adding_profile && m->device < m->console_count) device_name(&m->consoles[m->device], label);
        else snprintf(label, sizeof label, "%s   •   %s", m->target_ps4 ? "PS4" : "PS5", m->target.ip);
        text(64, 583, 610, LABEL, FOCUS, label, false);
    } else if (m->target.ip[0] && !address) text(64, 552, 615, LABEL, FOCUS, m->target.ip, false);
    for (int i = 0; i < 12; ++i) {
        char digit[2] = {"123456789.0X"[i],0};
        const char *key = i == 11 ? "<" : i == 9 && !address ? "C" : digit;
        button(790 + (i%3)*137, 159 + (i/3)*86, 119, 68, m->focus == i, key);
    }
    action_button(790, 507, 393, 68, m->focus == 12, pc ? I_PULSE : I_OK, pc ? TR("Включить журнал", "Start logging") :
           change ? TR("Проверить и сохранить", "Verify and save") :
           pin && m->reuse ? TR("Привязать профиль", "Link profile") :
           pin || m->page == LOGIN ? TR("Подтвердить", "Confirm") : TR("Далее", "Next"));
}

static void account_entry(const Model *m, bool english) {
    bool nick = m->page == NICKNAME;
    text(64, 175, 468, HERO, INK, nick && m->adding_profile ? TR("Добавить профиль", "Add profile") :
         nick ? TR("Ник PSN", "PSN username") :
         TR("Код с телефона", "Sign-in code"), false);
    if (nick && m->adding_profile && m->device < m->console_count) {
        char device[128];
        device_name(&m->consoles[m->device], device);
        fit_label(device, 436);
        text(64, 216, 436, LABEL, FOCUS, device, false);
    } else {
        text(64, 216, 445, BODY, MUTED, nick ?
             TR("Сетевое имя из профиля на консоли", "Your online ID from the console profile") :
             TR("Код из адресной строки браузера", "Code from your browser's address bar"), false);
    }

    box(64, 235, 452, 66, 12, TILE);
    if (nick) {
        text(83, 278, 398, TITLE, m->nickname[0] ? INK : MUTED, m->nickname[0] ? m->nickname :
             m->adding_profile ? TR("Ник PSN (3-16 символов)", "PSN name (3-16 characters)") :
             TR("3-16 символов", "3-16 characters"), false);
    } else {
        size_t n = strlen(m->code);
        char masked[64] = "";
        if (n) {
            for (size_t j = 0; j < n && j < 12; ++j) strcat(masked, "•");
            char count[8];
            snprintf(count, sizeof count, "%u", (unsigned)n);
            text(423, 275, 60, BODY, MUTED, count, true);
        }
        text(83, 278, 326, TITLE, n ? INK : MUTED, n ? masked : TR("Код авторизации", "Authorization code"), false);
    }
    if (m->notice != HINT)
        text(64, 334, 454, BODY, m->notice == FOUND || m->notice == PHONE_RECEIVED ? FOCUS : AMBER,
             notes[m->notice][english], false);
    if (nick) {
        text(64, 365, 454, BODY, MUTED, TR("Кнопка \"Найти\" отправит ник в FlipScreen.",
                                         "Find sends your username to FlipScreen."), false);
        const char *other[] = {TR("Ник с телефона (QR)", "Use phone keyboard (QR)"),
                               TR("Войти в PSN (QR)", "Sign in to PSN (QR)"),
                               TR("Числовой Account ID", "Numeric Account ID")};
        static const enum Icon symbols[] = {I_PHONE, I_LOCK, I_USER};
        if (m->identify) {
            text(64, 438, 454, LABEL, FOCUS, TR("Кто есть кто?", "Which profile is this?"), false);
            text(64, 478, 454, BODY, INK, TR("Сравним Account ID с профилями на ТВ.", "We match the account ID to TV profiles."), false);
            text(64, 510, 454, BODY, INK, TR("Вы решите, сохранить ли сетевой ID.", "You decide whether to save the online ID."), false);
        } else for (int i = 0; i < 3; ++i)
            action_button(64, 397+i*68, 452, 52, m->focus == 41+i, symbols[i], other[i]);
    } else {
        text(64, 388, 454, LABEL, FOCUS, TR("Где найти код", "Where to find the code"), false);
        text(64, 426, 454, BODY, INK, TR("Введите только символы после code=",
                                         "Type only the characters after code="), false);
        text(64, 454, 454, BODY, INK, TR("до знака & или до конца строки.",
                                         "up to & or the end of the address."), false);
        text(64, 500, 454, BODY, MUTED, TR("Соблюдайте регистр букв.",
                                           "Match the upper and lower case letters."), false);
        text(64, 528, 454, BODY, MUTED, TR("Пароль на телевизоре не нужен.",
                                           "Keep your password on the phone."), false);
    }
    for (int i = 0; i < 40; ++i) {
        char key[2] = {vidaa_letter(i, m->uppercase), 0};
        const char *label = i == 38 ? (m->uppercase ? "ab" : "AB") : i == 39 ? "<" : key;
        button(568+(i%8)*80, 154+(i/8)*76, 66, 60, m->focus == i, label);
    }
    action_button(568, 536, 626, 60, m->focus == 40, nick ? I_FIND : I_OK, nick ? TR("Найти", "Find") : TR("Войти", "Sign in"));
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
    text(64, 145, 400, HERO, INK, TR("Диагностика", "Diagnostics"), false);
    /* Keep the same 12 lines as the offline QR. Distinguish the session
     * snapshot and the five most recent events without translating the log. */
    box(64, 168, 642, 311, 16, TILE);
    icon(I_PULSE, 84, 182, 24, FOCUS);
    const char *p = m->report;
    for (int i = 0; i < 12 && *p; ++i) {
        char line[84];
        size_t n = strcspn(p, "\n");
        size_t len = n < sizeof line - 4 ? n : sizeof line - 4;
        memcpy(line, p, len);
        line[len] = 0;
        int offset = !i ? 36 : 0;
        fit_label(line, 602-offset);
        text(84+offset, 201 + 23*i + (i >= 7 ? 8 : 0), 602-offset, BODY,
             i == 0 ? FOCUS : i < 7 ? INK : MUTED, line, false);
        p += n;
        if (*p) ++p;
    }
    box(84, 348, 602, 1, 0, 0x395672);
    if (!qr_image(m->qr_url)) {
        box(738, 140, 460, 460, 15, TILE);
        icon(I_INFO, 944, 306, 48, AMBER);
        text(738, 398, 460, LABEL, INK, TR("Нет QR-кода", "QR unavailable"), true);
    }
    text(64, 516, 642, BODY, github ? AMBER : MUTED, github ?
         TR("Ссылка передаст отчёт GitHub. Нужен вход.", "Opening the link sends this report to GitHub. Sign in.") :
         TR("Сканируйте QR-код, чтобы скопировать отчёт.", "Scan the QR code to copy the report."), false);
    char meta[64];
    snprintf(meta, sizeof meta, TR("Аккаунтов PSN   %u", "PSN accounts   %u"), (unsigned)m->user_count);
    text(474, 141, 232, BODY, MUTED, meta, true);
    action_button(64, 542, 642, 58, true, I_PHONE, github ?
                  TR("Показать текстовый QR", "Show text QR") :
                  TR("Показать QR для GitHub", "Show GitHub QR"));
}

static void account_qr(const Model *m, bool english) {
    bool phone = m->page == PHONE_QR;
    if (!phone && m->core_qr && !*m->qr_url) {
        icon(I_LOCK, 618, 220, 44, FOCUS);
        text(64, 350, 1152, HERO, INK, TR("Подготовка QR-кода PSN...",
                                              "Preparing PSN QR code..."), true);
        return;
    }
    if (!qr_image(m->qr_url)) {
        icon(I_INFO, 618, 220, 44, AMBER);
        text(64, 350, 1152, HERO, INK, TR("QR-код недоступен. Нажмите Назад.",
                                              "QR code unavailable. Press Back."), true);
        return;
    }
    text(64, 205, 630, HERO, INK, phone ? TR("Ник с телефона", "Enter on your phone") :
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
        box(64, y, 42, 42, 21, TILE);
        text(64, y+29, 42, LABEL, FOCUS, number, true);
        text(126, y+29, 580, LABEL, INK, steps[i], false);
    }
    if (phone) {
        text(64, 517, 625, LABEL, FOCUS, TR("QR-код действует 3 минуты.", "This QR code is valid for 3 minutes."), false);
        text(64, 554, 625, BODY, MUTED, TR("На локальной странице нужен только ник.",
                                           "The local page only needs your username."), false);
    } else if (m->core_qr) {
        text(64, 517, 625, LABEL, FOCUS, TR("После подтверждения вход завершится автоматически.",
                                            "Sign-in completes automatically after approval."), false);
        text(64, 554, 625, BODY, MUTED, TR("Токен сохраняется для игры через интернет.",
                                           "Session is saved for internet Remote Play."), false);
    } else {
        text(64, 486, 625, BODY, MUTED, TR("Страница может быть пустой. Откройте адресную строку.",
                                           "The page may be blank. Tap the browser's address bar."), false);
        action_button(64, 522, 642, 62, true, I_EDIT, TR("Ввести код на ТВ", "Enter code on TV"));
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

static unsigned battery_color(PadBattery b) {
    if (!battery_low(b)) return FOCUS;
    return b.percent <= BATT_CRIT ? CRITICAL : AMBER;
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
    PadBattery b = m->batteries[0];
    if (b.serial && b.percent >= 0) {
        char battery[16];
        snprintf(battery, sizeof battery, "%s%d%%", b.charging ? "+" : "", b.percent);
        text(498, 563, 74, BODY, battery_color(b), battery, true);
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
    icon(I_PLAY, 96, 51, 26, FOCUS);
    text(136, 76, 175, TITLE, INK, TR("Игра", "Play"), false);
    char mode[64];
    snprintf(mode, sizeof mode, "%s  /  %s  /  %up", m->video.software ? "CPU" : "MI",
             m->video.info.pq && m->video.info.bt2020 ? "HDR PQ" : video_stream_name(m->video.stream), m->video.height);
    text(320, 74, 252, BODY, FOCUS, mode, true);
    char smoothing[48];
    unsigned delay = quality_delay(m->settings.quality);
    if (m->settings.quality.smoothing == QUALITY_AUTO)
        snprintf(smoothing, sizeof smoothing, TR("Авто %u мс", "Auto %u ms"), m->video.delay_ms);
    else if (delay) snprintf(smoothing, sizeof smoothing, TR("%u мс", "%u ms"), delay);
    else strcpy(smoothing, TR("Выкл.", "Off"));
    fit_label(smoothing, 174);
    const char *corners[STATS_COUNT] = {
        [STATS_OFF] = TR("Выкл.", "Off"),
        [STATS_TOP_LEFT] = TR("Слева вверху", "Top left"),
        [STATS_TOP_RIGHT] = TR("Справа вверху", "Top right"),
        [STATS_BOTTOM_LEFT] = TR("Слева внизу", "Bottom left"),
        [STATS_BOTTOM_RIGHT] = TR("Справа внизу", "Bottom right")
    };
    unsigned corner = m->settings.stats_corner;
    size_t rows[VIDAA_MAX_CONSOLES+1];
    int choices = vidaa_second_choices(m, rows);
    char name[128], second[144];
    int index = m->second_preview;
    if (index > 0 && index < choices) {
        const char *user = display_name(&m->consoles[rows[index]], false);
        if (!*user) player_name(m, rows[index], name);
        else if (choices > 2) snprintf(name, sizeof name, "%d • %s", index, user);
        else snprintf(name, sizeof name, "%s", user);
    } else strcpy(name, TR("Авто", "Auto"));
    bool pending = index != m->second_choice;
    fit_label(name, pending ? 174 - (measure("  OK", BODY)*1280+g_w-1)/g_w : 174);
    snprintf(second, sizeof second, "%s%s", name, pending ? "  OK" : "");
    const char *on = TR("Вкл.", "On"), *off = TR("Выкл.", "Off");
    /* Keep labels on one axis. Only settings have a value and two arrows. */
    const struct { enum Icon id; const char *label, *value; } items[MENU_COUNT] = {
        [MENU_RESUME] = {I_PLAY, TR("Продолжить", "Resume"), NULL},
        [MENU_DELAY] = {I_ADJUST, TR("Сглаживание", "Smoothing"), smoothing},
        [MENU_QUALITY] = {I_SCREEN, TR("Качество игры", "Stream settings"), NULL},
        [MENU_STATS] = {I_STATS, TR("Статистика", "Stats"), corners[corner < STATS_COUNT ? corner : STATS_OFF]},
        [MENU_RUMBLE] = {I_PULSE, TR("Вибрация", "Rumble"), m->settings.rumble_off ? off : on},
        [MENU_TOUCH] = {I_PAD, TR("Тачпад", "Touchpad"), m->settings.touch_off ? off : on},
        [MENU_SECOND] = {I_USER, TR("Игрок 2", "Player 2"), second},
        [MENU_RESTART] = {I_RETRY, TR("Переподключиться", "Reconnect"), NULL},
        [MENU_DISCONNECT] = {I_EXIT, TR("Отключиться", "Disconnect"), NULL},
        [MENU_SWITCH] = {I_USERS, TR("Отключиться и сменить игрока", "Disconnect and switch player"), NULL},
        [MENU_REST] = {I_MOON, m->pair_ps4 ? TR("Режим покоя PS4", "Put PS4 in rest mode") :
                                         TR("Режим покоя PS5", "Put PS5 in rest mode"), NULL}
    };
    for (int i = 0, row = 0; i < MENU_COUNT; ++i) {
        if ((i == MENU_SECOND || i == MENU_SWITCH) && choices == 1) continue;
        int y = choices > 1 ? 86+row*32 : 90+row*39, h = choices > 1 ? 26 : 32;
        bool active = m->stream_focus == i;
        if (items[i].value) {
            unsigned hint = active ? BG : MUTED;
            button_frame(96, y, 476, h, active);
            icon(items[i].id, 116, y+h/2-12, 24, hint);
            text(154, y+h/2+8, 178, LABEL, active ? BG : INK, items[i].label, false);
            icon(I_PREV, 336, y+h/2-10, 20, hint);
            text(359, y+h/2+7, 174, BODY, active ? BG : FOCUS, items[i].value, true);
            icon(I_NEXT, 536, y+h/2-10, 20, hint);
        } else action_button(96, y, 476, h, active, items[i].id, items[i].label);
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
    if (warning) text(96, 650, 476, BODY, AMBER, notes[warning][english], false);
    else {
        icon(I_BACK, 96, 630, 23, MUTED);
        text(128, 650, 444, BODY, INK, TR("В игру  /  Share + Options", "Resume  /  Share + Options"), false);
    }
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
    int warning_bottom = 38;
    for (unsigned i = 0; i < VIDAA_MAX_PADS; ++i) {
        PadBattery b = m->batteries[i];
        if (!(m->low_battery & (1u << i)) || !battery_low(b)) continue;
        char warning[96];
        snprintf(warning, sizeof warning, TR("Геймпад %u   Низкий заряд   %d%%", "Controller %u   Low battery   %d%%"),
                 i + 1, b.percent);
        box(792, warning_bottom, 440, 60, 16, BG);
        text(808, warning_bottom+38, 408, LABEL, battery_color(b), warning, true);
        warning_bottom += 72;
    }
    unsigned corner = m->settings.stats_corner;
    if (corner > STATS_OFF && corner < STATS_COUNT) {
        bool right = corner == STATS_TOP_RIGHT || corner == STATS_BOTTOM_RIGHT;
        bool bottom = corner == STATS_BOTTOM_LEFT || corner == STATS_BOTTOM_RIGHT;
        int top = bottom ? 604 : right ? warning_bottom : 38;
        play_stats(&m->video, right ? 792 : 48, top, english);
    }
}

void vidaa_draw(const Model *m, uint32_t *pixels, int width, int height) {
    bool english = m->settings.english;
    g_pixels = pixels;
    g_w = g_stride = width;
    g_h = height;
    if (m->page == PLAYING) {
        if (m->display_blocked) {
            backdrop();
            if (!m->stream_menu) {
                menu_header(m, english);
                menu_footer(m, english, false);
                icon(I_LOCK, 612, 208, 56, FOCUS);
                text(90, 316, 1100, TITLE, INK, TR("Консоль временно скрыла изображение",
                     "The console has temporarily hidden the video"), true);
                text(90, 375, 1100, LABEL, MUTED, TR("На этом экране дистанционная игра недоступна.",
                     "Remote Play is unavailable on this screen."), true);
            }
        } else memset(pixels, 0, (size_t)width*height*4);
        if (m->stream_menu) stream_panel(m, english);
        else vidaa_draw_overlay(m, pixels, width, height, width);
        return;
    }
    backdrop();
    menu_header(m, english);
    if (vidaa_home_menu(m->page)) {
        home(m, english);
        return;
    }
    menu_footer(m, english, false);
    bool entry = m->page == NICKNAME || m->page == SONY_CODE;
    bool qr = m->page == PHONE_QR || m->page == SONY_QR;
    if (m->page == PICK_CONSOLE) console_cards(m, english);
    else if (directory_page(m->page)) directory_screen(m, english);
    else if (m->page == EDIT_NAME) name_editor(m, english);
    else if (m->page == QUALITY) quality_screen(m, english);
    else if (m->page == DIAGNOSTICS) diagnostics(m, english);
    else if (m->page == SWITCH_PLAYER) {
        if (m->active_console < m->console_count) {
            char name[128];
            player_name(m, m->active_console, name);
            text(64, 157, 1140, LABEL, FOCUS, name, false);
        }
        text(64, 224, 1152, HERO, INK, TR("Сменить игрока на PS5?", "Switch player on PS5?"), false);
        text(64, 269, 1152, LABEL, MUTED,
             TR("Игра может остаться под управлением предыдущего игрока.",
                "The previous player may still control the open game."), false);
        action_button(64, 322, 562, 74, !m->focus, I_SCREEN, TR("Открыть меню PS5", "Go to PS5 home"));
        text(666, 350, 550, LABEL, INK, TR("Подключиться новым игроком.", "Connect as the new player."), false);
        text(666, 383, 550, BODY, MUTED, TR("Предыдущий игрок останется в системе.", "The other player may stay signed in."), false);
        action_button(64, 439, 562, 74, m->focus, I_MOON, TR("Через режим покоя", "Use rest mode"));
        text(666, 467, 550, LABEL, INK, TR("Усыпить PS5 и разбудить снова.", "Put PS5 to rest and wake it again."), false);
        text(666, 500, 550, BODY, MUTED, TR("Затем подключиться новым игроком.", "Then connect as the new player."), false);
        text(64, 581, 1152, BODY, AMBER,
             TR("Перед режимом покоя сохраните игру. Он прервёт игру для всех пользователей PS5.",
                "Save first. Rest mode interrupts play for everyone on this PS5."), false);
    }
    else if (entry) account_entry(m, english);
    else if (qr) account_qr(m, english);
    else if (m->page == FORGET) {
        icon(I_CROSS, 620, 108, 40, FOCUS);
        text(100, 212, 1080, HERO, INK, TR("Удалить эту привязку?", "Remove this pairing?"), true);
        if (m->person < m->console_count) {
            const SavedConsoleInfo *e = &m->consoles[m->person];
            char line[128];
            device_name(e, line);
            text(100, 260, 1080, LABEL, INK, line, true);
            player_name(m, m->person, line);
            text(100, 296, 1080, LABEL, FOCUS, line, true);
            snprintf(line, sizeof line, "%s    •    Account ID ...%04u", e->pair.ip,
                     (unsigned)(account_number(&e->pair) % 10000));
            text(100, 331, 1080, BODY, MUTED, line, true);
        }
        text(100, 374, 1080, LABEL, MUTED, TR("Для подключения понадобится новый код.", "You will need a new pairing code."), true);
        button(280, 420, 345, 68, !m->focus, TR("Отмена", "Cancel"));
        button(655, 420, 345, 68, m->focus, TR("Забыть", "Forget"));
    } else if (m->page == SIGN_OUT) {
        icon(I_EXIT, 620, 136, 40, FOCUS);
        text(100, 260, 1080, HERO, INK, TR("Выйти из всех аккаунтов PSN на ТВ?", "Sign out of every PSN account on this TV?"), true);
        text(100, 325, 1080, LABEL, MUTED, TR("Сохранённые сеансы PSN будут удалены с этого ТВ.", "Saved PSN sessions will be removed from this TV."), true);
        text(100, 365, 1080, LABEL, MUTED, TR("Привязки для игры по локальной сети останутся.", "Local network pairings will be kept."), true);
        button(280, 420, 345, 68, !m->focus, TR("Отмена", "Cancel"));
        button(655, 420, 345, 68, m->focus, TR("Выйти", "Sign out"));
    } else if (waiting_page(m->page)) {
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
        enum Icon stage = m->page == WAKING || m->page == RESTING ? I_MOON :
                          m->page == RETRYING ? I_RETRY : m->page == SCANNING ||
                          m->page == RELOCATING ? I_FIND : m->page == RESOLVING ? I_USER : I_CONSOLE;
        box(597, 188, 86, 86, 24, TILE);
        icon(stage, 617, 208, 46, FOCUS);
        text(64, 350, 1152, HERO, INK, msg, true);
        char progress[160];
        const char *hint = m->page == CONNECTING && m->video.software ?
            TR("Резервный режим 540p 30 кадров/с", "Software fallback 540p 30 fps") : "";
        if (m->page == WAKING || (m->page == RESTING && m->rest_sent)) {
            hint = m->page == WAKING ? TR("Ждём ответа консоли", "Waiting for the console to respond") :
                   TR("Ждём подтверждения режима покоя", "Waiting for rest mode confirmation");
            snprintf(progress, sizeof progress, TR("Осталось %u с", "%u s left"), m->wait_seconds);
            text(390, 471, 500, TITLE, FOCUS, progress, true);
            box(440, 501, 400, 8, 4, TILE);
            int remaining = 400 * m->wait_seconds / power_seconds_left(0);
            if (remaining > 0) box(440, 501, remaining, 8, 4, FOCUS);
        } else if (m->page == RESTING) {
            hint = TR("Отправляем команду перехода в режим покоя...", "Sending rest mode command...");
        } else if (closing) {
            hint = TR("Затем проверим связь с консолью.", "We will then check the console connection.");
        } else if (m->page == RETRYING && m->player_switch == SWITCH_WAKE && !closing) {
            hint = TR("Режим покоя подтверждён. Готовим пробуждение PS5.", "Rest mode confirmed. Preparing to wake PS5.");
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
}
