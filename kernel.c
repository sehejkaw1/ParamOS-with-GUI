#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_W 1920
#define MAX_H 1080
#define TASKBAR_H 44

static uint32_t backbuffer[MAX_W * MAX_H];
static uint8_t* frontbuffer = NULL;
static uint32_t screen_w = 1280;
static uint32_t screen_h = 720;
static uint32_t screen_pitch = 1280 * 4;
static uint8_t  screen_bpp = 32;

/* Color channel bit positions (defaults to standard BGRA/XRGB) */
static uint8_t red_pos = 16;
static uint8_t green_pos = 8;
static uint8_t blue_pos = 0;

/* Window State */
typedef struct {
    int x, y, w, h;
    int saved_x, saved_y, saved_w, saved_h;
    bool visible;
    bool minimized;
    bool maximized;
    bool dragging;
    int drag_offset_x;
    int drag_offset_y;
} Window;

static Window main_win = {
    .x = 260, .y = 110, .w = 760, .h = 480,
    .saved_x = 260, .saved_y = 110, .saved_w = 760, .saved_h = 480,
    .visible = true, .minimized = false, .maximized = false,
    .dragging = false, .drag_offset_x = 0, .drag_offset_y = 0
};

/* Mouse State */
static int mouse_x = 640;
static int mouse_y = 360;
static bool mouse_left = false;
static bool prev_mouse_left = false;
static bool ps2_available = false;

/* Port I/O */
static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline void outw(uint16_t port, uint16_t val) {
    __asm__ volatile ("outw %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint32_t inl(uint16_t port) {
    uint32_t ret;
    __asm__ volatile ("inl %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static inline void outl(uint16_t port, uint32_t val) {
    __asm__ volatile ("outl %0, %1" : : "a"(val), "Nd"(port));
}

static bool ps2_wait(uint8_t type) {
    uint32_t timeout = 100000;
    if (type == 0) {
        while (timeout--) { if ((inb(0x64) & 1) == 1) return true; }
    } else {
        while (timeout--) { if ((inb(0x64) & 2) == 0) return true; }
    }
    return false;
}

static void ps2_write_mouse(uint8_t data) {
    if (!ps2_wait(1)) return;
    outb(0x64, 0xD4);
    if (!ps2_wait(1)) return;
    outb(0x60, data);
}

void mouse_init(void) {
    /* Check if a PS/2 controller actually exists (0xFF means floating/absent bus) */
    if (inb(0x64) == 0xFF) {
        ps2_available = false;
        return;
    }

    /* Flush any stale bytes in the PS/2 output buffer */
    int flush_limit = 64;
    while ((inb(0x64) & 1) && flush_limit--) {
        (void)inb(0x60);
    }

    if (!ps2_wait(1)) return;
    outb(0x64, 0xA8); /* Enable auxiliary mouse device */

    if (!ps2_wait(1)) return;
    outb(0x64, 0x20); /* Read controller command byte */
    if (!ps2_wait(0)) return;
    uint8_t status = (inb(0x60) | 2) & ~0x20;

    if (!ps2_wait(1)) return;
    outb(0x64, 0x60); /* Write controller command byte */
    if (!ps2_wait(1)) return;
    outb(0x60, status);

    ps2_write_mouse(0xF6);
    if (ps2_wait(0)) (void)inb(0x60);

    ps2_write_mouse(0xF4);
    if (ps2_wait(0)) (void)inb(0x60);

    ps2_available = true;
}

/* Poll PS/2 Mouse Packets safely */
void mouse_poll(void) {
    if (!ps2_available) return;

    static uint8_t cycle = 0;
    static uint8_t packet[3];
    int max_reads = 32; /* Prevent infinite loop on hardware quirks */

    while (max_reads-- > 0) {
        uint8_t status = inb(0x64);
        if (status == 0xFF || !(status & 1)) break;

        uint8_t data = inb(0x60);
        if (!(status & 0x20)) continue; /* Ignore keyboard bytes */

        if (cycle == 0 && !(data & 0x08)) continue;
        packet[cycle++] = data;

        if (cycle == 3) {
            cycle = 0;
            mouse_left = (packet[0] & 0x01) != 0;
            int dx = (int)packet[1] - ((packet[0] & 0x10) ? 256 : 0);
            int dy = (int)packet[2] - ((packet[0] & 0x20) ? 256 : 0);

            mouse_x += dx;
            mouse_y -= dy;

            if (mouse_x < 0) mouse_x = 0;
            if (mouse_y < 0) mouse_y = 0;
            if (mouse_x >= (int)screen_w) mouse_x = (int)screen_w - 1;
            if (mouse_y >= (int)screen_h) mouse_y = (int)screen_h - 1;
        }
    }
}

/* Fast Integer Square Root for Smooth Anti-Aliasing */
static uint32_t isqrt(uint32_t n) {
    uint32_t x = n, y = (x + 1) / 2;
    while (y < x) { x = y; y = (x + n / x) / 2; }
    return x;
}

static inline void blend_pixel(int x, int y, uint32_t argb) {
    if (x < 0 || y < 0 || (uint32_t)x >= screen_w || (uint32_t)y >= screen_h) return;
    uint32_t alpha = (argb >> 24) & 0xFF;
    if (alpha == 0) return;
    if (alpha == 255) {
        backbuffer[y * screen_w + x] = argb & 0x00FFFFFF;
        return;
    }
    uint32_t bg = backbuffer[y * screen_w + x];
    uint32_t inv = 255 - alpha;
    uint32_t r = (((argb >> 16) & 0xFF) * alpha + ((bg >> 16) & 0xFF) * inv) >> 8;
    uint32_t g = (((argb >> 8)  & 0xFF) * alpha + ((bg >> 8)  & 0xFF) * inv) >> 8;
    uint32_t b = ((argb & 0xFF)         * alpha + (bg & 0xFF)         * inv) >> 8;
    backbuffer[y * screen_w + x] = (r << 16) | (g << 8) | b;
}

void draw_rounded_rect(int x, int y, int w, int h, int radius, uint32_t argb) {
    if (w <= 0 || h <= 0) return;
    int r256 = radius * 256;
    for (int py = y; py < y + h; py++) {
        if (py < 0 || py >= (int)screen_h) continue;
        for (int px = x; px < x + w; px++) {
            if (px < 0 || px >= (int)screen_w) continue;
            int dx = 0, dy = 0;
            if (px < x + radius) dx = (x + radius) - px;
            else if (px >= x + w - radius) dx = px - (x + w - radius - 1);

            if (py < y + radius) dy = (y + radius) - py;
            else if (py >= y + h - radius) dy = py - (y + h - radius - 1);

            if (dx > 0 && dy > 0) {
                int dist = (int)isqrt((uint32_t)(dx * dx + dy * dy) * 65536);
                int edge = r256 - dist;
                if (edge <= -256) continue;
                uint32_t base_a = (argb >> 24) & 0xFF;
                uint32_t aa = (edge >= 0) ? base_a : (base_a * (uint32_t)(edge + 256)) >> 8;
                blend_pixel(px, py, (aa << 24) | (argb & 0x00FFFFFF));
            } else {
                blend_pixel(px, py, argb);
            }
        }
    }
}

/* Minimal 5x7 Bitmap Font */
static const uint8_t font5x7[24][5] = {
    {0x00,0x00,0x00,0x00,0x00}, /* ' ' (0) */
    {0x7C,0x12,0x11,0x12,0x7C}, /* A (1) */
    {0x7F,0x49,0x49,0x49,0x36}, /* B (2) */
    {0x3E,0x41,0x41,0x41,0x22}, /* C (3) */
    {0x7F,0x41,0x41,0x22,0x1C}, /* D (4) */
    {0x7F,0x49,0x49,0x49,0x41}, /* E (5) */
    {0x7F,0x09,0x09,0x09,0x01}, /* F (6) */
    {0x3E,0x41,0x49,0x49,0x7A}, /* G (7) */
    {0x7F,0x08,0x08,0x08,0x7F}, /* H (8) */
    {0x00,0x41,0x7F,0x41,0x00}, /* I (9) */
    {0x7F,0x08,0x14,0x22,0x41}, /* K (10) */
    {0x7F,0x40,0x40,0x40,0x40}, /* L (11) */
    {0x7F,0x02,0x0C,0x02,0x7F}, /* M (12) */
    {0x7F,0x04,0x08,0x10,0x7F}, /* N (13) */
    {0x3E,0x41,0x41,0x41,0x3E}, /* O (14) */
    {0x7F,0x09,0x09,0x09,0x06}, /* P (15) */
    {0x7F,0x09,0x19,0x29,0x46}, /* R (16) */
    {0x46,0x49,0x49,0x49,0x31}, /* S (17) */
    {0x01,0x01,0x7F,0x01,0x01}, /* T (18) */
    {0x3F,0x40,0x40,0x40,0x3F}, /* U (19) */
    {0x1F,0x20,0x40,0x20,0x1F}, /* V (20) */
    {0x3F,0x40,0x38,0x40,0x3F}, /* W (21) */
    {0x63,0x14,0x08,0x14,0x63}, /* X (22) */
    {0x07,0x08,0x70,0x08,0x07}  /* Y (23) */
};

static int char_index(char c) {
    if (c >= 'a' && c <= 'z') c -= 32;
    switch (c) {
        case 'A': return 1; case 'B': return 2; case 'C': return 3; case 'D': return 4;
        case 'E': return 5; case 'F': return 6; case 'G': return 7; case 'H': return 8;
        case 'I': return 9; case 'K': return 10; case 'L': return 11; case 'M': return 12;
        case 'N': return 13; case 'O': return 14; case 'P': return 15; case 'R': return 16;
        case 'S': return 17; case 'T': return 18; case 'U': return 19; case 'V': return 20;
        case 'W': return 21; case 'X': return 22; case 'Y': return 23; default: return 0;
    }
}

void draw_text(int x, int y, const char* str, uint32_t color, int scale) {
    for (int i = 0; str[i]; i++) {
        int idx = char_index(str[i]);
        for (int col = 0; col < 5; col++) {
            uint8_t bits = font5x7[idx][col];
            for (int row = 0; row < 7; row++) {
                if (bits & (1 << row)) {
                    for (int sy = 0; sy < scale; sy++) {
                        for (int sx = 0; sx < scale; sx++) {
                            blend_pixel(x + i * 6 * scale + col * scale + sx,
                                        y + row * scale + sy, color);
                        }
                    }
                }
            }
        }
    }
}

void draw_wallpaper(void) {
    for (uint32_t y = 0; y < screen_h; y++) {
        uint32_t r = 20 + (y * 32) / screen_h;
        uint32_t g = 42 + (y * 74) / screen_h;
        uint32_t b = 92 + (y * 98) / screen_h;
        uint32_t color = (r << 16) | (g << 8) | b;
        for (uint32_t x = 0; x < screen_w; x++) {
            backbuffer[y * screen_w + x] = color;
        }
    }
}

void draw_app_icon(int x, int y, uint32_t primary_color, uint32_t accent_color, const char* label, int glyph_type) {
    bool hovered = (mouse_x >= x - 12 && mouse_x <= x + 84 && mouse_y >= y - 10 && mouse_y <= y + 96);
    if (hovered) {
        draw_rounded_rect(x - 12, y - 10, 96, 106, 14, 0x18000000);
    }

    draw_rounded_rect(x + 2, y + 4, 72, 72, 18, 0x22000000);
    draw_rounded_rect(x, y, 72, 72, 18, primary_color);

    if (glyph_type == 0) {
        draw_rounded_rect(x + 14, y + 20, 22, 10, 4, accent_color);
        draw_rounded_rect(x + 14, y + 25, 44, 30, 6, accent_color);
    } else if (glyph_type == 1) {
        draw_rounded_rect(x + 18, y + 22, 36, 6, 3, accent_color);
        draw_rounded_rect(x + 26, y + 18, 12, 14, 6, 0xFFFFFFFF);
        draw_rounded_rect(x + 18, y + 42, 36, 6, 3, accent_color);
        draw_rounded_rect(x + 38, y + 38, 12, 14, 6, 0xFFFFFFFF);
    } else if (glyph_type == 2) {
        draw_rounded_rect(x + 14, y + 18, 44, 36, 6, 0xFF1E1E1E);
        draw_rounded_rect(x + 22, y + 28, 10, 4, 2, accent_color);
        draw_rounded_rect(x + 34, y + 36, 14, 4, 2, 0xFFFFFFFF);
    } else {
        draw_rounded_rect(x + 18, y + 38, 8, 16, 3, accent_color);
        draw_rounded_rect(x + 32, y + 26, 8, 28, 3, 0xFFFFFFFF);
        draw_rounded_rect(x + 46, y + 20, 8, 34, 3, accent_color);
    }

    draw_text(x + 6, y + 80, label, 0xFF222222, 2);
}

void update_ui_logic(void) {
    bool just_clicked = (mouse_left && !prev_mouse_left);

    int tb_y = (int)screen_h - TASKBAR_H;
    if (just_clicked && mouse_y >= tb_y) {
        if (mouse_x >= 12 && mouse_x <= 132) {
            main_win.visible = true;
            main_win.minimized = false;
        } else if (mouse_x >= 148 && mouse_x <= 320 && main_win.visible) {
            main_win.minimized = !main_win.minimized;
        }
    }

    if (!main_win.visible || main_win.minimized) {
        main_win.dragging = false;
        prev_mouse_left = mouse_left;
        return;
    }

    int btn_y = main_win.y + 13;
    int close_x = main_win.x + main_win.w - 32;
    int max_x   = main_win.x + main_win.w - 60;
    int min_x   = main_win.x + main_win.w - 88;

    if (just_clicked) {
        if (mouse_x >= close_x && mouse_x <= close_x + 18 && mouse_y >= btn_y && mouse_y <= btn_y + 18) {
            main_win.visible = false;
        } else if (mouse_x >= max_x && mouse_x <= max_x + 18 && mouse_y >= btn_y && mouse_y <= btn_y + 18) {
            if (!main_win.maximized) {
                main_win.saved_x = main_win.x;
                main_win.saved_y = main_win.y;
                main_win.saved_w = main_win.w;
                main_win.saved_h = main_win.h;
                main_win.x = 0;
                main_win.y = 0;
                main_win.w = (int)screen_w;
                main_win.h = (int)screen_h - TASKBAR_H;
                main_win.maximized = true;
            } else {
                main_win.x = main_win.saved_x;
                main_win.y = main_win.saved_y;
                main_win.w = main_win.saved_w;
                main_win.h = main_win.saved_h;
                main_win.maximized = false;
            }
        } else if (mouse_x >= min_x && mouse_x <= min_x + 18 && mouse_y >= btn_y && mouse_y <= btn_y + 18) {
            main_win.minimized = true;
        } else if (!main_win.maximized &&
                   mouse_x >= main_win.x && mouse_x <= main_win.x + main_win.w &&
                   mouse_y >= main_win.y && mouse_y <= main_win.y + 44) {
            main_win.dragging = true;
            main_win.drag_offset_x = mouse_x - main_win.x;
            main_win.drag_offset_y = mouse_y - main_win.y;
        }
    }

    if (!mouse_left) {
        main_win.dragging = false;
    }

    if (main_win.dragging) {
        main_win.x = mouse_x - main_win.drag_offset_x;
        main_win.y = mouse_y - main_win.drag_offset_y;
        if (main_win.y < 0) main_win.y = 0;
        if (main_win.y > (int)screen_h - TASKBAR_H - 44) main_win.y = (int)screen_h - TASKBAR_H - 44;
    }

    prev_mouse_left = mouse_left;
}

void draw_window(void) {
    if (!main_win.visible || main_win.minimized) return;

    int x = main_win.x, y = main_win.y, w = main_win.w, h = main_win.h;
    int radius = main_win.maximized ? 0 : 14;

    if (!main_win.maximized) {
        for (int s = 10; s > 0; s--) {
            uint32_t a = (uint32_t)(14 - s);
            draw_rounded_rect(x - s/2, y + s/2, w + s, h + s, radius + s/2, (a << 24) | 0x000000);
        }
    }

    draw_rounded_rect(x, y, w, h, radius, 0xFFFAFAFA);

    int sidebar_w = 190;
    draw_rounded_rect(x, y, sidebar_w, h, radius, 0xFFEBEBEB);
    for (int py = y; py < y + h; py++) {
        for (int px = x + sidebar_w - 20; px < x + sidebar_w; px++) {
            if (px >= 0 && px < (int)screen_w && py >= 0 && py < (int)screen_h)
                backbuffer[py * screen_w + px] = 0xFFEBEBEB;
        }
    }

    draw_rounded_rect(x + 12, y + 58, sidebar_w - 24, 36, 8, 0xFF3584E4);
    draw_text(x + 26, y + 69, "APPS", 0xFFFFFFFF, 2);
    draw_text(x + 26, y + 115, "FILES", 0xFF444444, 2);
    draw_text(x + 26, y + 155, "SYSTEM", 0xFF444444, 2);

    draw_text(x + sidebar_w + (w - sidebar_w)/2 - 48, y + 15, "PARAMOS", 0xFF222222, 2);

    int btn_y = y + 13;
    int close_x = x + w - 32;
    int max_x   = x + w - 60;
    int min_x   = x + w - 88;
    draw_rounded_rect(min_x, btn_y, 18, 18, 9, 0xFFF5C211);
    draw_rounded_rect(max_x, btn_y, 18, 18, 9, 0xFF33D17A);
    draw_rounded_rect(close_x, btn_y, 18, 18, 9, 0xFFE01B24);

    int grid_x = x + sidebar_w + 45;
    int grid_y = y + 75;
    draw_app_icon(grid_x,       grid_y, 0xFF3584E4, 0xFF99C1F1, "FILES", 0);
    draw_app_icon(grid_x + 130, grid_y, 0xFF5E5C64, 0xFFC0BFBC, "SETUP", 1);
    draw_app_icon(grid_x + 260, grid_y, 0xFF241F31, 0xFF33D17A, "SHELL", 2);
    draw_app_icon(grid_x + 390, grid_y, 0xFFE66100, 0xFFFFBE6F, "STATS", 3);
}

void draw_taskbar(void) {
    int tb_y = (int)screen_h - TASKBAR_H;
    draw_rounded_rect(0, tb_y, (int)screen_w, TASKBAR_H, 0, 0xE6181818);

    draw_rounded_rect(12, tb_y + 6, 120, 32, 8, 0xFF3584E4);
    draw_text(36, tb_y + 15, "APPS", 0xFFFFFFFF, 2);

    if (main_win.visible) {
        uint32_t pill_bg = main_win.minimized ? 0xFF2E2E2E : 0xFF4A4A4A;
        draw_rounded_rect(148, tb_y + 6, 172, 32, 8, pill_bg);
        draw_text(176, tb_y + 15, "PARAMOS", 0xFFFFFFFF, 2);
        if (!main_win.minimized) {
            draw_rounded_rect(224, tb_y + 39, 20, 3, 1, 0xFF3584E4);
        }
    }

    draw_rounded_rect((int)screen_w - 130, tb_y + 6, 118, 32, 8, 0xFF2A2A2A);
    draw_text((int)screen_w - 110, tb_y + 15, "READY", 0xFF33D17A, 2);
}

void draw_cursor(int mx, int my) {
    draw_rounded_rect(mx + 2, my + 2, 14, 14, 7, 0x66000000);
    draw_rounded_rect(mx, my, 14, 14, 7, 0xFFFFFFFF);
    draw_rounded_rect(mx + 3, my + 3, 8, 8, 4, 0xFF1A1A1A);
}

/* Format-aware buffer swap supporting 32-bit, 24-bit, and RGB/BGR layouts */
void swap_buffers(void) {
    if (!frontbuffer) return;

    bool standard_bgra = (red_pos == 16 && green_pos == 8 && blue_pos == 0);

    if (screen_bpp == 32 && standard_bgra) {
        for (uint32_t y = 0; y < screen_h; y++) {
            uint32_t* dst = (uint32_t*)(frontbuffer + y * screen_pitch);
            uint32_t* src = &backbuffer[y * screen_w];
            for (uint32_t x = 0; x < screen_w; x++) {
                dst[x] = src[x];
            }
        }
    } else if (screen_bpp == 32) {
        for (uint32_t y = 0; y < screen_h; y++) {
            uint32_t* dst = (uint32_t*)(frontbuffer + y * screen_pitch);
            uint32_t* src = &backbuffer[y * screen_w];
            for (uint32_t x = 0; x < screen_w; x++) {
                uint32_t c = src[x];
                uint32_t r = (c >> 16) & 0xFF;
                uint32_t g = (c >> 8) & 0xFF;
                uint32_t b = c & 0xFF;
                dst[x] = (r << red_pos) | (g << green_pos) | (b << blue_pos);
            }
        }
    } else if (screen_bpp == 24) {
        for (uint32_t y = 0; y < screen_h; y++) {
            uint8_t* dst = frontbuffer + y * screen_pitch;
            uint32_t* src = &backbuffer[y * screen_w];
            for (uint32_t x = 0; x < screen_w; x++) {
                uint32_t c = src[x];
                uint32_t r = (c >> 16) & 0xFF;
                uint32_t g = (c >> 8) & 0xFF;
                uint32_t b = c & 0xFF;
                uint32_t packed = (r << red_pos) | (g << green_pos) | (b << blue_pos);
                dst[x * 3 + 0] = packed & 0xFF;
                dst[x * 3 + 1] = (packed >> 8) & 0xFF;
                dst[x * 3 + 2] = (packed >> 16) & 0xFF;
            }
        }
    }
}

/* Read PCI BAR0 of QEMU/Bochs Standard VGA (Vendor 0x1234, Device 0x1111) */
static uint32_t get_qemu_vga_lfb(void) {
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t slot = 0; slot < 32; slot++) {
            uint32_t addr = (1U << 31) | (bus << 16) | (slot << 11);
            outl(0xCF8, addr);
            uint32_t id = inl(0xCFC);
            if (id == 0x11111234) {
                outl(0xCF8, addr | 0x10);
                return inl(0xCFC) & 0xFFFFFFF0;
            }
        }
    }
    return 0;
}

/* Fallback ONLY if QEMU/Bochs VGA hardware is actually present */
static void bga_init_fallback(void) {
    uint32_t lfb = get_qemu_vga_lfb();
    if (lfb == 0) return;

    outw(0x01CE, 4); outw(0x01CF, 0);      /* Disable VBE */
    outw(0x01CE, 1); outw(0x01CF, 1024);   /* XRES = 1024 */
    outw(0x01CE, 2); outw(0x01CF, 768);    /* YRES = 768 */
    outw(0x01CE, 3); outw(0x01CF, 32);     /* BPP = 32 */
    outw(0x01CE, 4); outw(0x01CF, 0x41);   /* Enable VBE + LFB */

    frontbuffer  = (uint8_t*)(uintptr_t)lfb;
    screen_w     = 1024;
    screen_h     = 768;
    screen_pitch = 1024 * 4;
    screen_bpp   = 32;
}

/* Parse Multiboot2 Tag Type 8 (Framebuffer Info) */
void parse_mb2_framebuffer(uintptr_t addr) {
    uint8_t* ptr = (uint8_t*)(addr + 8);
    while (1) {
        uint32_t type = *(uint32_t*)ptr;
        uint32_t size = *(uint32_t*)(ptr + 4);
        if (type == 0 || size < 8) break;

        if (type == 8 && size >= 32) {
            uint64_t fb_addr = *(uint64_t*)(ptr + 8);
            uint32_t pitch   = *(uint32_t*)(ptr + 16);
            uint32_t width   = *(uint32_t*)(ptr + 20);
            uint32_t height  = *(uint32_t*)(ptr + 24);
            uint8_t  bpp     = *(uint8_t*)(ptr + 28);
            uint8_t  fb_type = *(uint8_t*)(ptr + 29);

            /* fb_type == 1 means Direct RGB Graphics Mode */
            if (fb_type == 1 && fb_addr != 0 && (bpp == 32 || bpp == 24)) {
                /* Ensure address fits in current pointer width (32-bit vs 64-bit) */
                if (sizeof(uintptr_t) == 8 || (fb_addr >> 32) == 0) {
                    frontbuffer  = (uint8_t*)(uintptr_t)fb_addr;
                    screen_pitch = pitch;
                    screen_w     = (width > MAX_W) ? MAX_W : width;
                    screen_h     = (height > MAX_H) ? MAX_H : height;
                    screen_bpp   = bpp;

                    /* Read exact RGB bit offsets provided by GRUB/UEFI */
                    if (size >= 38) {
                        red_pos   = *(uint8_t*)(ptr + 32);
                        green_pos = *(uint8_t*)(ptr + 34);
                        blue_pos  = *(uint8_t*)(ptr + 36);
                    }
                }
            }
        }
        ptr += (size + 7) & ~7;
    }
}

void kernel_main(uint32_t mb2_magic, uintptr_t mb2_addr) {
    if (mb2_magic == 0x36D76289 && mb2_addr != 0) {
        parse_mb2_framebuffer(mb2_addr);
    }

    /* Only use Bochs VBE fallback if GRUB failed AND QEMU VGA is detected */
    if (!frontbuffer) {
        bga_init_fallback();
    }

    /* Center mouse and clamp window to actual screen resolution */
    mouse_x = (int)screen_w / 2;
    mouse_y = (int)screen_h / 2;
    if (main_win.x + main_win.w > (int)screen_w) {
        main_win.w = (int)screen_w - 40;
        main_win.x = 20;
    }
    if (main_win.y + main_win.h > (int)screen_h - TASKBAR_H) {
        main_win.h = (int)screen_h - TASKBAR_H - 40;
        main_win.y = 20;
    }

    /* Draw initial desktop immediately before initializing hardware */
    draw_wallpaper();
    draw_window();
    draw_taskbar();
    draw_cursor(mouse_x, mouse_y);
    swap_buffers();

    mouse_init();

    while (1) {
        mouse_poll();
        update_ui_logic();

        draw_wallpaper();
        draw_window();
        draw_taskbar();
        draw_cursor(mouse_x, mouse_y);

        swap_buffers();
    }
}
