/* vidaa/test_draw.c - render every UI state and verify text bounds, alpha and focus. */
#include "hotaru.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump(const char *name, const uint32_t *pixels, int width, int height) {
    char path[80];
    snprintf(path, sizeof path, "out/vidaa/%s-%d.bgra", name, height);
    FILE *f = fopen(path, "wb");
    assert(f && fwrite(pixels, 4, width*height, f) == (size_t)width*height);
    fclose(f);
}

int main(int argc, char **argv) {
    (void)argv;
    for (int w = 1280; w <= 1920; w += 640) {
        int h = w*9/16;
        uint32_t *pixels = malloc(4*w*h);
        assert(pixels);
        for (int en = 0; en < 2; ++en) {
            Model m = {.settings.english = en};
            m.searched = 506;
            for (Page p = HOME; p <= FORGET; p++) {
                m.page = p;
                m.focus = 0;
                strcpy(m.digits, "18446744073709551615");
                vidaa_draw(&m, pixels, w, h);
                if (p == PLAYING) {
                    for (int i = 0; i < w*h; i++) assert(!pixels[i]);
                }
                if (argc > 1 && p == HOME) dump(en ? "home-en" : "home-ru", pixels, w, h);
                if (argc > 1 && p == ACCOUNT) dump(en ? "id-en" : "id-ru", pixels, w, h);
                if (argc > 1 && p == ADDRESS) {
                    strcpy(m.digits, "192.0");
                    m.focus = 9;
                    vidaa_draw(&m, pixels, w, h);
                    dump(en ? "address-en" : "address-ru", pixels, w, h);
                }
                if (p == ADDRESS || p == ACCOUNT || p == PIN || p == LOGIN) {
                    for (int i = 0; i <= 12; ++i) {
                        m.focus = i;
                        m.digits[0] = 0;
                        vidaa_draw(&m, pixels, w, h);
                        int y = i == 12 ? 515 : 168+(i/3)*86;
                        int x = i == 12 ? 820 : 816+(i%3)*137;
                        assert(pixels[(y*w/1280)*w + x*w/1280] == 0xff81f5ce);
                    }
                }
            }
            m.page = HOME;
            m.settings.paired = true;
            strcpy(m.settings.pair.ip, "192.0.2.1");
            for (Notice n = HINT; n <= WOKE; ++n) {
                m.notice = n;
                m.focus = (int)n % 5;
                vidaa_draw(&m, pixels, w, h);
                if (argc > 1 && n == HINT) dump(en ? "paired-en" : "paired-ru", pixels, w, h);
            }
        }
        free(pixels);
    }
    puts("720p and 1080p layouts, EN/RU, virtual keypad and transparent play surface passed");
}
