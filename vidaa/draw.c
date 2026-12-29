/* vidaa/draw.c - software UI. All geometry uses a 1280x720 design grid. */
#include "hotaru.h"
#include "version.h"
#include "../src/vendor/qrcodegen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { unsigned pos; int x, y, w, h, advance; } Glyph;
typedef struct { unsigned color, n; } Run;
#include "resources.h"

enum { BG = 0x0b172b, TILE = 0x1b304a, FOCUS = 0x81f5ce, INK = 0xf2f6ff, MUTED = 0xb4c9df, AMBER = 0xffc686 };
enum { BODY, LABEL, TITLE, HERO };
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

static void gamepad(int top) {
    const Run *r = g_w == 1920 ? controller1 : controller0;
    unsigned remaining = r->n;
    for (int y = 0; y < px(380); y++) {
        uint32_t *row = g_pixels + (px(top)+y)*g_stride+px(667);
        for (int x = 0; x < px(500); x++) {
            if (!remaining) remaining = (++r)->n;
            row[x] = r->color | 0xff000000u;
            --remaining;
        }
    }
}

#define TR(ru, en) (english ? (en) : (ru))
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

static const char *home_action_label(HomeAction action, ConsoleState state, bool ps4, bool english) {
    switch (action) {
        case HOME_PLAY:
            return state == CONSOLE_STANDBY ?
                (ps4 ? TR("Играть (разбудит PS4)", "Play (wakes PS4)") : TR("Играть (разбудит PS5)", "Play (wakes PS5)")) :
                TR("Играть", "Play");
        case HOME_REST: return TR("В режим покоя", "Rest mode");
        case HOME_CHECK: return TR("Проверить снова", "Check again");
        case HOME_SWITCH_CONSOLE: return TR("Сменить консоль", "Switch console");
        case HOME_SWITCH_PROFILE: return TR("Сменить профиль", "Switch profile");
        case HOME_ADD_PROFILE: return TR("Добавить профиль", "Add profile");
        case HOME_SETTINGS: return TR("Настройки", "Settings");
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
        const char *name = console ? entry->name : entry->user;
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

static void picker_screen(const Model *m, bool english) {
    const bool consoles = m->page == PICK_CONSOLE;
    size_t rows[VIDAA_MAX_CONSOLES];
    int count = vidaa_choices(m, m->page, rows);
    text(80, 161, 860, TITLE, INK, consoles ? TR("Выбор консоли", "Choose a console") :
         TR("Выбор профиля", "Choose a profile"), false);
    if (!count) {
        text(80, 360, 1120, LABEL, MUTED, consoles ? TR("Нет сохранённых консолей", "No saved consoles") :
             TR("Нет сохранённых профилей", "No saved profiles"), true);
        return;
    }
    char position[32];
    snprintf(position, sizeof position, "%d / %d", m->focus+1, count);
    text(1036, 160, 140, LABEL, MUTED, position, true);
    if (consoles) {
        text(158, 201, 600, BODY, MUTED, TR("Название", "Name"), false);
        text(760, 201, 80, BODY, MUTED, TR("Модель", "Model"), true);
        text(854, 201, 175, BODY, MUTED, TR("IP-адрес", "IP address"), false);
    } else {
        current_label(m, english, PICK_CONSOLE, 80, 201, 660);
        text(760, 201, 80, BODY, MUTED, m->pair_ps4 ? "PS4" : "PS5", true);
        text(854, 201, 220, BODY, MUTED, m->settings.pair.ip, false);
    }
    enum { VISIBLE = 6, STEP = 65, TOP = 225, HEIGHT = 53 };
    int first = list_start(m->focus, count, VISIBLE, 1194, TOP, (VISIBLE-1)*STEP+HEIGHT);
    for (int i = first; i < count && i < first+VISIBLE; ++i) {
        const SavedConsoleInfo *entry = &m->consoles[rows[i]];
        int y = TOP + (i-first)*STEP;
        bool focus = i == m->focus;
        unsigned color = focus ? BG : INK;
        button_frame(82, y, 1094, HEIGHT, focus);
        char number[16];
        snprintf(number, sizeof number, "%d", i+1);
        text(90, y+34, 56, BODY, focus ? BG : MUTED, number, true);
        const char *name = consoles ? entry->name : entry->user;
        text(158, y+34, consoles ? 600 : 860, LABEL, color,
             *name ? name : TR("Без имени", "Unnamed"), false);
        if (consoles) {
            text(760, y+34, 80, LABEL, color, entry->ps4 ? "PS4" : "PS5", true);
            text(854, y+34, 184, BODY, color, *entry->pair.ip ? entry->pair.ip : "-", false);
        }
        if (rows[i] == m->active_console)
            text(1040, y+34, 126, BODY, focus ? BG : FOCUS,
                 consoles ? TR("Текущая", "Current") : TR("Текущий", "Current"), true);
    }
}

static void home(const Model *m, bool english) {
    bool paired = m->page == HOME && m->settings.paired;
    bool identity = m->settings.paired && m->page != ADD_CONSOLE && m->active_console < m->console_count;
    gamepad(identity ? 180 : 150);
    if (identity) {
        current_label(m, english, PICK_CONSOLE, 635, 145, 564);
        current_label(m, english, PICK_PROFILE, 635, 177, 564);
    }
    text(80, paired ? 178 : 196, 570, HERO, INK,
         m->page == SETTINGS ? TR("Настройки", "Settings") :
         m->page == MANAGE ? TR("Профили и консоли", "Profiles and consoles") :
         m->page == ADD_CONSOLE ? TR("Добавить консоль", "Add console") :
         paired ? (m->pair_ps4 ? TR("Ваша PS4", "Your PS4") : TR("Ваша PS5", "Your PS5")) :
                  TR("Подключить PS5 / PS4", "Connect PS5 / PS4"), false);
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
        text(355, 172, 295, LABEL, power_color, power_buf, false);
        if (m->notice != HINT) {
            text(80, 218, 577, BODY, m->notice == REST_CONFIRMED || m->notice == LINKED ? FOCUS : AMBER, status, false);
        } else {
            snprintf(summary, sizeof summary, "%s   •   %s", m->settings.pair.ip,
                     m->console_state == CONSOLE_STANDBY ? (m->pair_ps4 ? TR("Играть разбудит PS4", "Play wakes PS4") : TR("Играть разбудит PS5", "Play wakes PS5")) :
                     m->console_state == CONSOLE_READY ? TR("Готова к игре", "Ready to play") :
                     TR("Проверка статуса", "Status check"));
            text(80, 218, 577, BODY, MUTED, summary, false);
        }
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
        text(80, 243, 577, BODY, m->notice == HINT ? MUTED : AMBER, status, false);
    }
    HomeAction actions[HOME_ACTION_COUNT];
    int total = vidaa_home_actions(m, actions);
    for (int i = 0; i < total; i++) {
        button(82, (paired ? 242 : 263)+i*60, 480, 48, i == m->focus,
               home_action_label(actions[i], m->console_state, m->pair_ps4, english));
    }
    if (m->page != HOME) return;
    if (m->rest_confirm) rest_confirm_dialog(m, english);
    char mode[100];
    VideoQuality q = vidaa_effective_quality(m);
    snprintf(mode, sizeof mode, TR("Качество  /  %s  /  %up%u  /  %u Мбит/с", "Quality  /  %s  /  %up%u  /  %u Mbps"),
             quality_codec_name(q.codec), quality_height(q), quality_fps(q), quality_mbps(q));
    text(647, identity ? 573 : 562, 540, BODY, MUTED, mode, true);
    if (!strcmp(m->video.failure, "HEVC needs MI")) {
        text(647, 597, 540, BODY, AMBER, TR("Декодер HEVC недоступен. Выберите H.264.",
                                        "HEVC decoder unavailable. Select H.264."), true);
    } else if (m->storage_code) {
        snprintf(summary, sizeof summary, TR("Ошибка хранения %d", "Storage error %d"), m->storage_code);
        text(647, 597, 540, BODY, AMBER, summary, true);
    } else if (*m->video.failure || *m->video.hardware) {
        const char *why = *m->video.failure ? m->video.failure : m->video.hardware;
        text(647, 597, 540, BODY, AMBER, why, true);
    } else if (m->video.attempted && m->video.height && m->video.fps) {
        const VideoStatus *v = &m->video;
        snprintf(mode, sizeof mode, TR("Сеанс  /  %s  /  %s  /  %up%u  /  %u Мбит/с",
                                      "Session  /  %s  /  %s  /  %up%u  /  %u Mbps"),
                 v->software ? "CPU" : "MI", video_stream_name(v->stream), v->height, v->fps, v->mbps);
        text(647, 597, 540, BODY, MUTED, mode, true);
    }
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
    const char *items[MENU_COUNT] = {
        [MENU_RESUME] = TR("Продолжить", "Resume"),
        [MENU_DELAY] = smoothing,
        [MENU_QUALITY] = TR("Качество игры", "Stream settings"),
        [MENU_STATS] = stats,
        [MENU_RUMBLE] = m->settings.rumble_off ? TR("<   Вибрация   Выкл.   >", "<   Rumble   Off   >") :
                                               TR("<   Вибрация   Вкл.   >", "<   Rumble   On   >"),
        [MENU_TOUCH] = m->settings.touch_off ? TR("<   Тачпад   Выкл.   >", "<   Touchpad   Off   >") :
                                              TR("<   Тачпад   Вкл.   >", "<   Touchpad   On   >"),
        [MENU_RESTART] = TR("Переподключиться", "Reconnect"),
        [MENU_DISCONNECT] = TR("Отключиться", "Disconnect"),
        [MENU_REST] = m->pair_ps4 ? TR("Режим покоя PS4", "Put PS4 in rest mode") :
                                    TR("Режим покоя PS5", "Put PS5 in rest mode")
    };
    for (int i = 0; i < MENU_COUNT; ++i)
        button(96, 90+39*i, 476, 32, m->stream_focus == i, items[i]);
    stream_stats(&m->video.window, english);
    box(96, 532, 476, 2, 0, TILE);
    controller_status(m, english);
    Notice warning = m->notice == REST_FAILED ? REST_FAILED : m->storage_error ? NO_STORE : HINT;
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
    box(0, 0, 1280, 720, 0, BG);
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
    if (vidaa_home_menu(m->page)) home(m, english);
    else if (m->page == PICK_CONSOLE || m->page == PICK_PROFILE) picker_screen(m, english);
    else if (m->page == QUALITY) quality_screen(m, english);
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
        (m->page == PICK_CONSOLE || m->page == PICK_PROFILE) && m->initial_picker ?
        TR("Вверх / вниз   Навигация         OK   Выбрать         Назад   Выход",
           "Up / down   Navigate         OK   Select         Back   Exit") :
        m->page == PICK_CONSOLE || m->page == PICK_PROFILE ?
        TR("Вверх / вниз   Навигация         OK   Выбрать         Назад   Отмена",
           "Up / down   Navigate         OK   Select         Back   Cancel") :
        m->page == HOME ?
        TR("Стрелки   Выбор         OK   Открыть         Назад   Выход", "Arrows   Navigate         OK   Select         Back   Exit") :
        vidaa_home_menu(m->page) ?
        TR("Стрелки   Выбор         OK   Открыть         Назад   Вернуться", "Arrows   Navigate         OK   Select         Back   Return") :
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
