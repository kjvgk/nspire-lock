#include <libndls.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "stb_image.h"

#include "font.h"

#define CONFIG_PATH_PRIMARY  "/documents/lockscreen/lockcfg.dat.tns"
#define CONFIG_PATH_FALLBACK "lockcfg.dat.tns"
#define WALL_PATH_PRIMARY    "/documents/lockscreen/wallpaper.png.tns"
#define WALL_PATH_FALLBACK   "wallpaper.png.tns"

#define CFG_MAGIC            0x4C4B5343u
#define PIN_SALT             0x9E3779B9u
#define MAX_OWNER_LEN        26

/* Idle timings in milliseconds (loop runs at ~50Hz = 20ms per tick) */
#define TICK_MS              20
#define DIM_TIMEOUT_MS       15000
#define SLEEP_TIMEOUT_MS     30000

typedef struct {
    uint32_t magic;
    uint32_t pin_hash;
    char     owner[32];
    uint8_t  is_default_pin;
    uint8_t  reserved[3];
    uint32_t checksum;
} LockConfig;

typedef enum {
    MODE_LOCKED = 0,
    MODE_VERIFY_FOR_SETTINGS,
    MODE_SETTINGS_MENU,
    MODE_NEW_PIN_1,
    MODE_NEW_PIN_2,
    MODE_EDIT_OWNER
} AppMode;

static uint16_t bg_buffer[SCR_W * SCR_H];
static uint16_t frame_buffer[SCR_W * SCR_H];
static bool     wallpaper_loaded = false;
static LockConfig cfg;

/* Salted FNV-1a 32-bit hash so PIN is never stored in plaintext */
static uint32_t hash_pin(const char *pin4) {
    uint32_t h = 2166136261u ^ PIN_SALT;
    for (int i = 0; i < 4; i++) {
        h ^= (uint8_t)pin4[i];
        h *= 16777619u;
    }
    return h;
}

static uint32_t compute_cfg_checksum(const LockConfig *c) {
    uint32_t sum = c->magic ^ c->pin_hash ^ (uint32_t)c->is_default_pin;
    for (int i = 0; i < 32; i++) {
        sum = (sum << 5) - sum + (uint8_t)c->owner[i];
    }
    return sum;
}

static void save_config(void) {
    mkdir("/documents/lockscreen", 0777);
    cfg.magic = CFG_MAGIC;
    cfg.checksum = compute_cfg_checksum(&cfg);

    FILE *f = fopen(CONFIG_PATH_PRIMARY, "wb");
    if (!f) {
        f = fopen(CONFIG_PATH_FALLBACK, "wb");
    }
    if (f) {
        fwrite(&cfg, sizeof(LockConfig), 1, f);
        fclose(f);
    }
}

static void load_config(void) {
    LockConfig tmp;
    memset(&tmp, 0, sizeof(tmp));

    FILE *f = fopen(CONFIG_PATH_PRIMARY, "rb");
    if (!f) {
        f = fopen(CONFIG_PATH_FALLBACK, "rb");
    }
    if (f) {
        size_t n = fread(&tmp, sizeof(LockConfig), 1, f);
        fclose(f);
        if (n == 1 && tmp.magic == CFG_MAGIC && tmp.checksum == compute_cfg_checksum(&tmp)) {
            cfg = tmp;
            cfg.owner[MAX_OWNER_LEN] = '\0';
            return;
        }
    }

    /* Default initial configuration (PIN: 1234) */
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = CFG_MAGIC;
    cfg.pin_hash = hash_pin("1234");
    strncpy(cfg.owner, "TI-Nspire CX II-T", MAX_OWNER_LEN);
    cfg.is_default_pin = 1;
    save_config();
}

static void generate_fallback_wallpaper(void) {
    for (int y = 0; y < SCR_H; y++) {
        uint8_t r = (uint8_t)(16 + (y * 24) / SCR_H);
        uint8_t g = (uint8_t)(24 + (y * 42) / SCR_H);
        uint8_t b = (uint8_t)(48 + (y * 74) / SCR_H);
        uint16_t col = rgb565(r, g, b);
        for (int x = 0; x < SCR_W; x++) {
            bg_buffer[y * SCR_W + x] = col;
        }
    }
    wallpaper_loaded = false;
}

/* Loads PNG and aspect-fill scales/crops it cleanly to 320x240 */
static void load_wallpaper(void) {
    int img_w = 0, img_h = 0, comp = 0;
    unsigned char *pixels = stbi_load(WALL_PATH_PRIMARY, &img_w, &img_h, &comp, 3);
    if (!pixels) {
        pixels = stbi_load(WALL_PATH_FALLBACK, &img_w, &img_h, &comp, 3);
    }
    if (!pixels || img_w <= 0 || img_h <= 0) {
        generate_fallback_wallpaper();
        return;
    }

    /* Compute aspect-fill source crop rectangle */
    int src_x0 = 0, src_y0 = 0, crop_w = img_w, crop_h = img_h;
    if (img_w * SCR_H > img_h * SCR_W) {
        /* Source is wider than 4:3 -> crop left/right */
        crop_w = (img_h * SCR_W) / SCR_H;
        src_x0 = (img_w - crop_w) / 2;
    } else if (img_w * SCR_H < img_h * SCR_W) {
        /* Source is taller than 4:3 -> crop top/bottom */
        crop_h = (img_w * SCR_H) / SCR_W;
        src_y0 = (img_h - crop_h) / 2;
    }

    for (int dy = 0; dy < SCR_H; dy++) {
        int sy = src_y0 + (dy * crop_h) / SCR_H;
        if (sy >= img_h) sy = img_h - 1;
        for (int dx = 0; dx < SCR_W; dx++) {
            int sx = src_x0 + (dx * crop_w) / SCR_W;
            if (sx >= img_w) sx = img_w - 1;
            const unsigned char *p = pixels + (sy * img_w + sx) * 3;
            bg_buffer[dy * SCR_W + dx] = rgb565(p[0], p[1], p[2]);
        }
    }

    stbi_image_free(pixels);
    wallpaper_loaded = true;
}

/* Draws compact padlock icon + battery indicator in top status bar */
static void draw_status_bar(uint16_t *fb) {
    draw_alpha_rect(fb, 0, 0, SCR_W, 22, 10, 14, 24, 175);

    /* Padlock icon at (10, 5) */
    uint16_t lock_col = rgb565(110, 220, 255);
    /* Shackle */
    draw_alpha_rect(fb, 12, 4, 6, 2, 110, 220, 255, 255);
    draw_alpha_rect(fb, 11, 5, 2, 4, 110, 220, 255, 255);
    draw_alpha_rect(fb, 17, 5, 2, 4, 110, 220, 255, 255);
    /* Body */
    draw_alpha_rect(fb, 10, 9, 10, 8, 110, 220, 255, 255);
    draw_text(fb, 25, 7, "LOCKED", lock_col, 1);

    /* Battery indicator on right side */
    int bx = SCR_W - 34;
    int by = 6;
    int bw = 22;
    int bh = 10;

    /* Determine battery level safely across CX / CX II */
    int bars = 4;
    if (!is_cx2) {
        /* Read battery ADC on classic CX */
        volatile uint32_t *adc = (volatile uint32_t *)0x900E0130;
        uint32_t raw = (*adc) & 0x3FF;
        uint32_t mv = (raw * 6600) / 1024;
        if (mv < 3550) bars = 1;
        else if (mv < 3750) bars = 2;
        else if (mv < 3950) bars = 3;
        else bars = 4;
    }

    uint16_t bat_col = (bars <= 1) ? rgb565(255, 80, 80) : rgb565(90, 235, 130);

    /* Battery outline + positive terminal */
    draw_alpha_rect(fb, bx, by, bw, 1, 230, 235, 245, 255);
    draw_alpha_rect(fb, bx, by + bh - 1, bw, 1, 230, 235, 245, 255);
    draw_alpha_rect(fb, bx, by, 1, bh, 230, 235, 245, 255);
    draw_alpha_rect(fb, bx + bw - 1, by, 1, bh, 230, 235, 245, 255);
    draw_alpha_rect(fb, bx + bw, by + 3, 2, 4, 230, 235, 245, 255);

    /* Charge segments */
    for (int i = 0; i < bars; i++) {
        int sx = bx + 2 + i * 5;
        for (int yy = by + 2; yy < by + bh - 2; yy++) {
            for (int xx = sx; xx < sx + 3; xx++) {
                fb[yy * SCR_W + xx] = bat_col;
            }
        }
    }
    draw_text(fb, bx - 30, 7, "BAT", rgb565(210, 220, 235), 1);
}

/* Rising-edge key scanner to prevent accidental repeat digits */
static bool key_just_pressed(const t_key *key, bool *prev_state) {
    bool now = isKeyPressed(*key) ? true : false;
    bool triggered = (now && !(*prev_state));
    *prev_state = now;
    return triggered;
}

static int poll_digit_key(bool digit_prev[10]) {
    static const t_key *digit_keys[10] = {
        &KEY_NSPIRE_0, &KEY_NSPIRE_1, &KEY_NSPIRE_2, &KEY_NSPIRE_3, &KEY_NSPIRE_4,
        &KEY_NSPIRE_5, &KEY_NSPIRE_6, &KEY_NSPIRE_7, &KEY_NSPIRE_8, &KEY_NSPIRE_9
    };
    for (int d = 0; d < 10; d++) {
        if (key_just_pressed(digit_keys[d], &digit_prev[d])) {
            return d;
        }
    }
    return -1;
}

/* Polls alphanumeric keys for on-calculator Owner Name editing */
static char poll_text_key(bool alpha_prev[26], bool *space_prev, bool *dash_prev, bool *dot_prev) {
    static const t_key *alpha_keys[26] = {
        &KEY_NSPIRE_A, &KEY_NSPIRE_B, &KEY_NSPIRE_C, &KEY_NSPIRE_D, &KEY_NSPIRE_E,
        &KEY_NSPIRE_F, &KEY_NSPIRE_G, &KEY_NSPIRE_H, &KEY_NSPIRE_I, &KEY_NSPIRE_J,
        &KEY_NSPIRE_K, &KEY_NSPIRE_L, &KEY_NSPIRE_M, &KEY_NSPIRE_N, &KEY_NSPIRE_O,
        &KEY_NSPIRE_P, &KEY_NSPIRE_Q, &KEY_NSPIRE_R, &KEY_NSPIRE_S, &KEY_NSPIRE_T,
        &KEY_NSPIRE_U, &KEY_NSPIRE_V, &KEY_NSPIRE_W, &KEY_NSPIRE_X, &KEY_NSPIRE_Y,
        &KEY_NSPIRE_Z
    };
    bool shift = isKeyPressed(KEY_NSPIRE_SHIFT) ? true : false;
    for (int i = 0; i < 26; i++) {
        if (key_just_pressed(alpha_keys[i], &alpha_prev[i])) {
            return (char)((shift ? 'A' : 'a') + i);
        }
    }
    if (key_just_pressed(&KEY_NSPIRE_SPACE, space_prev)) return ' ';
    if (key_just_pressed(&KEY_NSPIRE_MINUS, dash_prev))  return '-';
    if (key_just_pressed(&KEY_NSPIRE_PERIOD, dot_prev))  return '.';
    return 0;
}

int main(int argc, char **argv) {
    if (argc > 0 && argv[0]) {
        enable_relative_paths(argv);
    }

    load_config();
    load_wallpaper();

    lcd_init(SCR_320x240_565);
    wait_no_key_pressed();

    AppMode mode = MODE_LOCKED;
    char pin_buf[5] = {0};
    char new_pin_buf[5] = {0};
    int  pin_len = 0;

    char owner_edit[32] = {0};
    int  owner_len = 0;

    int  error_flash_ms = 0;
    int  info_flash_ms  = 0;
    char info_msg[36]   = {0};

    int  idle_ms = 0;
    bool sleeping = false;

    /* Key edge-detection state */
    bool digit_prev[10] = {false};
    bool alpha_prev[26] = {false};
    bool del_prev   = false;
    bool menu_prev  = false;
    bool esc_prev   = false;
    bool enter_prev = false;
    bool on_prev    = false;
    bool space_prev = false;
    bool dash_prev  = false;
    bool dot_prev   = false;

    uint32_t orig_bl = 0;
    if (!is_cx2) {
        orig_bl = *(volatile uint32_t *)0x900F0020;
        if (orig_bl == 0) orig_bl = 0x100;
    }

    bool unlocked = false;

    while (!unlocked) {
        bool any_pressed = (any_key_pressed() || on_key_pressed()) ? true : false;

        /* Handle Sleep / Screen Off State */
        if (sleeping) {
            if (any_pressed) {
                sleeping = false;
                idle_ms = 0;
                if (!is_cx2) {
                    *(volatile uint32_t *)0x900F0020 = orig_bl;
                }
                wait_no_key_pressed();
                memset(digit_prev, 0, sizeof(digit_prev));
                del_prev = menu_prev = esc_prev = enter_prev = on_prev = false;
            } else {
                idle();
                msleep(50);
                continue;
            }
        }

        /* Update idle & error timers */
        if (any_pressed) {
            idle_ms = 0;
            if (!is_cx2) {
                *(volatile uint32_t *)0x900F0020 = orig_bl;
            }
        } else {
            idle_ms += TICK_MS;
        }

        if (error_flash_ms > 0) error_flash_ms -= TICK_MS;
        if (info_flash_ms > 0)  info_flash_ms  -= TICK_MS;

        /* Immediate sleep on ON key */
        if (key_just_pressed(&KEY_NSPIRE_ESC, &esc_prev)) {
            if (mode != MODE_LOCKED) {
                mode = MODE_LOCKED;
                pin_len = 0;
                error_flash_ms = 0;
            }
            /* On MODE_LOCKED, ESC is completely blocked */
        }

        bool on_now = on_key_pressed() ? true : false;
        if (on_now && !on_prev) {
            idle_ms = SLEEP_TIMEOUT_MS;
        }
        on_prev = on_now;

        /* Check Auto-Off Sleep Threshold */
        if (idle_ms >= SLEEP_TIMEOUT_MS) {
            sleeping = true;
            memset(frame_buffer, 0, sizeof(frame_buffer));
            lcd_blit(frame_buffer, SCR_320x240_565);
            if (!is_cx2) {
                *(volatile uint32_t *)0x900F0020 = 0;
            }
            continue;
        }

        /* Handle Input per Mode */
        if (mode == MODE_LOCKED || mode == MODE_VERIFY_FOR_SETTINGS ||
            mode == MODE_NEW_PIN_1 || mode == MODE_NEW_PIN_2) {

            int d = poll_digit_key(digit_prev);
            if (d >= 0 && pin_len < 4) {
                pin_buf[pin_len++] = (char)('0' + d);
                pin_buf[pin_len] = '\0';

                if (pin_len == 4) {
                    if (mode == MODE_LOCKED) {
                        if (hash_pin(pin_buf) == cfg.pin_hash) {
                            unlocked = true;
                            break;
                        } else {
                            error_flash_ms = 900;
                            pin_len = 0;
                        }
                    } else if (mode == MODE_VERIFY_FOR_SETTINGS) {
                        if (hash_pin(pin_buf) == cfg.pin_hash) {
                            mode = MODE_SETTINGS_MENU;
                            pin_len = 0;
                            error_flash_ms = 0;
                        } else {
                            error_flash_ms = 900;
                            pin_len = 0;
                        }
                    } else if (mode == MODE_NEW_PIN_1) {
                        memcpy(new_pin_buf, pin_buf, 5);
                        pin_len = 0;
                        mode = MODE_NEW_PIN_2;
                    } else if (mode == MODE_NEW_PIN_2) {
                        if (strcmp(pin_buf, new_pin_buf) == 0) {
                            cfg.pin_hash = hash_pin(pin_buf);
                            cfg.is_default_pin = 0;
                            save_config();
                            strncpy(info_msg, "PIN UPDATED!", sizeof(info_msg) - 1);
                            info_flash_ms = 1400;
                            pin_len = 0;
                            mode = MODE_LOCKED;
                        } else {
                            error_flash_ms = 900;
                            pin_len = 0;
                            mode = MODE_NEW_PIN_1;
                        }
                    }
                }
            }

            if (key_just_pressed(&KEY_NSPIRE_DEL, &del_prev) && pin_len > 0) {
                pin_len--;
                pin_buf[pin_len] = '\0';
            }

            if (mode == MODE_LOCKED && key_just_pressed(&KEY_NSPIRE_MENU, &menu_prev)) {
                mode = MODE_VERIFY_FOR_SETTINGS;
                pin_len = 0;
                error_flash_ms = 0;
            }
        } else if (mode == MODE_SETTINGS_MENU) {
            int d = poll_digit_key(digit_prev);
            if (d == 1) {
                mode = MODE_NEW_PIN_1;
                pin_len = 0;
                error_flash_ms = 0;
            } else if (d == 2) {
                strncpy(owner_edit, cfg.owner, MAX_OWNER_LEN);
                owner_edit[MAX_OWNER_LEN] = '\0';
                owner_len = (int)strlen(owner_edit);
                mode = MODE_EDIT_OWNER;
            } else if (d == 3) {
                mode = MODE_LOCKED;
                pin_len = 0;
            }
        } else if (mode == MODE_EDIT_OWNER) {
            int d = poll_digit_key(digit_prev);
            if (d >= 0 && owner_len < MAX_OWNER_LEN) {
                owner_edit[owner_len++] = (char)('0' + d);
                owner_edit[owner_len] = '\0';
            }
            char ch = poll_text_key(alpha_prev, &space_prev, &dash_prev, &dot_prev);
            if (ch != 0 && owner_len < MAX_OWNER_LEN) {
                owner_edit[owner_len++] = ch;
                owner_edit[owner_len] = '\0';
            }
            if (key_just_pressed(&KEY_NSPIRE_DEL, &del_prev) && owner_len > 0) {
                owner_len--;
                owner_edit[owner_len] = '\0';
            }
            if (key_just_pressed(&KEY_NSPIRE_ENTER, &enter_prev)) {
                strncpy(cfg.owner, owner_edit, MAX_OWNER_LEN);
                cfg.owner[MAX_OWNER_LEN] = '\0';
                save_config();
                strncpy(info_msg, "OWNER SAVED!", sizeof(info_msg) - 1);
                info_flash_ms = 1400;
                mode = MODE_LOCKED;
                pin_len = 0;
            }
        }

        /* --- RENDER FRAME --- */
        memcpy(frame_buffer, bg_buffer, sizeof(frame_buffer));

        if (!wallpaper_loaded) {
            draw_text_centered(frame_buffer, 30, "Put wallpaper.png.tns in", rgb565(150, 175, 210), 1);
            draw_text_centered(frame_buffer, 41, "/documents/lockscreen/", rgb565(150, 175, 210), 1);
        }

        draw_status_bar(frame_buffer);

        /* Center Semi-Transparent Glass Card */
        int card_x = 42;
        int card_y = 56;
        int card_w = 236;
        int card_h = 122;

        if (error_flash_ms > 0) {
            draw_rounded_card(frame_buffer, card_x, card_y, card_w, card_h,
                              65, 12, 18, 195,   255, 85, 95, 240);
        } else {
            draw_rounded_card(frame_buffer, card_x, card_y, card_w, card_h,
                              12, 16, 28, 178,   160, 195, 235, 190);
        }

        if (mode == MODE_LOCKED || mode == MODE_VERIFY_FOR_SETTINGS ||
            mode == MODE_NEW_PIN_1 || mode == MODE_NEW_PIN_2) {

            const char *title = "ENTER PASSCODE";
            uint16_t title_col = rgb565(240, 246, 255);

            if (error_flash_ms > 0) {
                title = (mode == MODE_NEW_PIN_1) ? "PIN MISMATCH!" : "WRONG PASSCODE";
                title_col = rgb565(255, 120, 125);
            } else if (info_flash_ms > 0) {
                title = info_msg;
                title_col = rgb565(100, 245, 155);
            } else if (mode == MODE_VERIFY_FOR_SETTINGS) {
                title = "CURRENT PIN TO EDIT";
                title_col = rgb565(255, 215, 110);
            } else if (mode == MODE_NEW_PIN_1) {
                title = "ENTER NEW 4-DIGIT PIN";
                title_col = rgb565(115, 225, 255);
            } else if (mode == MODE_NEW_PIN_2) {
                title = "CONFIRM NEW PIN";
                title_col = rgb565(115, 225, 255);
            }

            draw_text_centered(frame_buffer, card_y + 16, title, title_col, 1);

            /* 4 PIN Dot Indicators */
            int start_cx = SCR_W / 2 - 48;
            int dot_cy = card_y + 56;
            for (int i = 0; i < 4; i++) {
                int cx = start_cx + i * 32;
                if (i < pin_len) {
                    uint16_t fill = (error_flash_ms > 0)
                        ? rgb565(255, 95, 100)
                        : rgb565(110, 225, 255);
                    draw_filled_circle(frame_buffer, cx, dot_cy, 8, fill);
                } else {
                    draw_circle_outline(frame_buffer, cx, dot_cy, 8, rgb565(180, 195, 215));
                }
            }

            if (mode == MODE_LOCKED) {
                if (cfg.is_default_pin) {
                    draw_text_centered(frame_buffer, card_y + 84, "Default PIN: 1234", rgb565(255, 215, 110), 1);
                }
                draw_text_centered(frame_buffer, card_y + 100, "[DEL] Clear  [MENU] Settings", rgb565(185, 200, 220), 1);
            } else {
                draw_text_centered(frame_buffer, card_y + 100, "[DEL] Clear    [ESC] Cancel", rgb565(185, 200, 220), 1);
            }

        } else if (mode == MODE_SETTINGS_MENU) {
            draw_text_centered(frame_buffer, card_y + 14, "LOCK SCREEN SETTINGS", rgb565(115, 225, 255), 1);
            draw_text(frame_buffer, card_x + 22, card_y + 42, "[1] Change 4-Digit PIN", rgb565(240, 246, 255), 1);
            draw_text(frame_buffer, card_x + 22, card_y + 62, "[2] Edit Owner Name", rgb565(240, 246, 255), 1);
            draw_text(frame_buffer, card_x + 22, card_y + 82, "[3] Back to Lock Screen", rgb565(240, 246, 255), 1);
            draw_text_centered(frame_buffer, card_y + 104, "Press 1, 2, or 3", rgb565(175, 195, 215), 1);

        } else if (mode == MODE_EDIT_OWNER) {
            draw_text_centered(frame_buffer, card_y + 14, "EDIT OWNER NAME", rgb565(115, 225, 255), 1);

            /* Input box */
            draw_alpha_rect(frame_buffer, card_x + 14, card_y + 42, card_w - 28, 22, 5, 8, 15, 220);
            char display_name[34];
            snprintf(display_name, sizeof(display_name), "%s_", owner_edit);
            draw_text(frame_buffer, card_x + 20, card_y + 49, display_name, rgb565(255, 255, 255), 1);

            draw_text_centered(frame_buffer, card_y + 80, "Type name on keypad", rgb565(185, 200, 220), 1);
            draw_text_centered(frame_buffer, card_y + 98, "[ENTER] Save  [DEL] Erase", rgb565(110, 235, 150), 1);
        }

        /* Bottom Semi-Transparent Owner Banner */
        if (cfg.owner[0] != '\0') {
            draw_alpha_rect(frame_buffer, 0, SCR_H - 22, SCR_W, 22, 10, 14, 24, 175);
            char owner_line[44];
            snprintf(owner_line, sizeof(owner_line), "Owner: %s", cfg.owner);
            draw_text_centered(frame_buffer, SCR_H - 15, owner_line, rgb565(225, 235, 248), 1);
        }

        /* Dim screen if idle past 15s */
        if (idle_ms >= DIM_TIMEOUT_MS) {
            draw_alpha_rect(frame_buffer, 0, 0, SCR_W, SCR_H, 0, 0, 0, 145);
            if (!is_cx2) {
                *(volatile uint32_t *)0x900F0020 = orig_bl / 4;
            }
        }

        lcd_blit(frame_buffer, SCR_320x240_565);
        msleep(TICK_MS);
    }

    if (!is_cx2) {
        *(volatile uint32_t *)0x900F0020 = orig_bl;
    }
    wait_no_key_pressed();
    lcd_init(SCR_TYPE_INVALID);
    return 0;
}
