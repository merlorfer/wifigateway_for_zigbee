#include "oled_display.h"
#include "sdkconfig.h"

#if CONFIG_GW_OLED_ENABLED

#include "driver/i2c_master.h"
#include "esp_log.h"

#include <string.h>

static const char *TAG = "OLED";

// 0.42" panel: 72x40 visible pixels addressed within a 128x64 SSD1306
// controller memory. X_OFFSET is the controller's authoritative value for
// this exact panel (u8x8->x_offset in olikraus/u8g2's
// csrc/u8x8_d_ssd1306_72x40.c) — web writeups disagree on this (28 vs 30),
// so it was taken from that source rather than a blog.
#define OLED_WIDTH   72
#define OLED_HEIGHT  40
#define OLED_PAGES   (OLED_HEIGHT / 8)
#define OLED_X_OFFSET 28

// Bottom page is reserved for the UART link-status line (see
// oled_display_set_link_status) so oled_display_show()'s line2 never wraps
// into it and overwrites it.
#define OLED_STATUS_PAGE (OLED_PAGES - 1)

// SSD1306 init sequence for this panel (multiplex ratio, IREF and
// pre-charge values are specific to the 0.42" variant), also sourced from
// u8x8_d_ssd1306_72x40.c. 0xAF (display on) is appended here since u8g2
// sends it separately via its power-save handler.
static const uint8_t s_init_cmds[] = {
    0xAE,             // display off
    0xD5, 0x80,       // clock divide ratio / oscillator frequency
    0xA8, 0x27,       // multiplex ratio = 40
    0xD3, 0x00,       // display offset = 0
    0xAD, 0x30,       // IREF setting (0.42" panel internal reference)
    0x8D, 0x14,       // charge pump enable
    0x40,             // display start line = 0
    0xA6,             // normal (non-inverted) display
    0xA4,             // resume RAM content display
    0x20, 0x00,       // horizontal addressing mode
    0xA1,             // segment remap
    0xC8,             // COM output scan direction: remapped
    0xDA, 0x12,       // COM pins hardware configuration
    0x81, 0xAF,       // contrast
    0xD9, 0x22,       // pre-charge period
    0xDB, 0x20,       // VCOMH deselect level
    0x2E,             // deactivate scroll
    0xAF,             // display on
};

// Standard ASCII 5x7 font, characters 0x20 (space) through 0x7E ('~'),
// 5 columns per glyph. Sourced verbatim from Adafruit_GFX's glcdfont.c
// (public-domain-derived "classic" font shipped with that library).
static const uint8_t s_font5x7[95][5] = {
    { 0x00, 0x00, 0x00, 0x00, 0x00 },  // 0x20 space
    { 0x00, 0x00, 0x5F, 0x00, 0x00 },  // 0x21 !
    { 0x00, 0x07, 0x00, 0x07, 0x00 },  // 0x22 "
    { 0x14, 0x7F, 0x14, 0x7F, 0x14 },  // 0x23 #
    { 0x24, 0x2A, 0x7F, 0x2A, 0x12 },  // 0x24 $
    { 0x23, 0x13, 0x08, 0x64, 0x62 },  // 0x25 %
    { 0x36, 0x49, 0x56, 0x20, 0x50 },  // 0x26 &
    { 0x00, 0x08, 0x07, 0x03, 0x00 },  // 0x27 '
    { 0x00, 0x1C, 0x22, 0x41, 0x00 },  // 0x28 (
    { 0x00, 0x41, 0x22, 0x1C, 0x00 },  // 0x29 )
    { 0x2A, 0x1C, 0x7F, 0x1C, 0x2A },  // 0x2A *
    { 0x08, 0x08, 0x3E, 0x08, 0x08 },  // 0x2B +
    { 0x00, 0x80, 0x70, 0x30, 0x00 },  // 0x2C ,
    { 0x08, 0x08, 0x08, 0x08, 0x08 },  // 0x2D -
    { 0x00, 0x00, 0x60, 0x60, 0x00 },  // 0x2E .
    { 0x20, 0x10, 0x08, 0x04, 0x02 },  // 0x2F /
    { 0x3E, 0x51, 0x49, 0x45, 0x3E },  // 0x30 0
    { 0x00, 0x42, 0x7F, 0x40, 0x00 },  // 0x31 1
    { 0x72, 0x49, 0x49, 0x49, 0x46 },  // 0x32 2
    { 0x21, 0x41, 0x49, 0x4D, 0x33 },  // 0x33 3
    { 0x18, 0x14, 0x12, 0x7F, 0x10 },  // 0x34 4
    { 0x27, 0x45, 0x45, 0x45, 0x39 },  // 0x35 5
    { 0x3C, 0x4A, 0x49, 0x49, 0x31 },  // 0x36 6
    { 0x41, 0x21, 0x11, 0x09, 0x07 },  // 0x37 7
    { 0x36, 0x49, 0x49, 0x49, 0x36 },  // 0x38 8
    { 0x46, 0x49, 0x49, 0x29, 0x1E },  // 0x39 9
    { 0x00, 0x00, 0x14, 0x00, 0x00 },  // 0x3A :
    { 0x00, 0x40, 0x34, 0x00, 0x00 },  // 0x3B ;
    { 0x00, 0x08, 0x14, 0x22, 0x41 },  // 0x3C <
    { 0x14, 0x14, 0x14, 0x14, 0x14 },  // 0x3D =
    { 0x00, 0x41, 0x22, 0x14, 0x08 },  // 0x3E >
    { 0x02, 0x01, 0x59, 0x09, 0x06 },  // 0x3F ?
    { 0x3E, 0x41, 0x5D, 0x59, 0x4E },  // 0x40 @
    { 0x7C, 0x12, 0x11, 0x12, 0x7C },  // 0x41 A
    { 0x7F, 0x49, 0x49, 0x49, 0x36 },  // 0x42 B
    { 0x3E, 0x41, 0x41, 0x41, 0x22 },  // 0x43 C
    { 0x7F, 0x41, 0x41, 0x41, 0x3E },  // 0x44 D
    { 0x7F, 0x49, 0x49, 0x49, 0x41 },  // 0x45 E
    { 0x7F, 0x09, 0x09, 0x09, 0x01 },  // 0x46 F
    { 0x3E, 0x41, 0x41, 0x51, 0x73 },  // 0x47 G
    { 0x7F, 0x08, 0x08, 0x08, 0x7F },  // 0x48 H
    { 0x00, 0x41, 0x7F, 0x41, 0x00 },  // 0x49 I
    { 0x20, 0x40, 0x41, 0x3F, 0x01 },  // 0x4A J
    { 0x7F, 0x08, 0x14, 0x22, 0x41 },  // 0x4B K
    { 0x7F, 0x40, 0x40, 0x40, 0x40 },  // 0x4C L
    { 0x7F, 0x02, 0x1C, 0x02, 0x7F },  // 0x4D M
    { 0x7F, 0x04, 0x08, 0x10, 0x7F },  // 0x4E N
    { 0x3E, 0x41, 0x41, 0x41, 0x3E },  // 0x4F O
    { 0x7F, 0x09, 0x09, 0x09, 0x06 },  // 0x50 P
    { 0x3E, 0x41, 0x51, 0x21, 0x5E },  // 0x51 Q
    { 0x7F, 0x09, 0x19, 0x29, 0x46 },  // 0x52 R
    { 0x26, 0x49, 0x49, 0x49, 0x32 },  // 0x53 S
    { 0x03, 0x01, 0x7F, 0x01, 0x03 },  // 0x54 T
    { 0x3F, 0x40, 0x40, 0x40, 0x3F },  // 0x55 U
    { 0x1F, 0x20, 0x40, 0x20, 0x1F },  // 0x56 V
    { 0x3F, 0x40, 0x38, 0x40, 0x3F },  // 0x57 W
    { 0x63, 0x14, 0x08, 0x14, 0x63 },  // 0x58 X
    { 0x03, 0x04, 0x78, 0x04, 0x03 },  // 0x59 Y
    { 0x61, 0x59, 0x49, 0x4D, 0x43 },  // 0x5A Z
    { 0x00, 0x7F, 0x41, 0x41, 0x41 },  // 0x5B [
    { 0x02, 0x04, 0x08, 0x10, 0x20 },  // 0x5C backslash
    { 0x00, 0x41, 0x41, 0x41, 0x7F },  // 0x5D ]
    { 0x04, 0x02, 0x01, 0x02, 0x04 },  // 0x5E ^
    { 0x40, 0x40, 0x40, 0x40, 0x40 },  // 0x5F _
    { 0x00, 0x03, 0x07, 0x08, 0x00 },  // 0x60 `
    { 0x20, 0x54, 0x54, 0x78, 0x40 },  // 0x61 a
    { 0x7F, 0x28, 0x44, 0x44, 0x38 },  // 0x62 b
    { 0x38, 0x44, 0x44, 0x44, 0x28 },  // 0x63 c
    { 0x38, 0x44, 0x44, 0x28, 0x7F },  // 0x64 d
    { 0x38, 0x54, 0x54, 0x54, 0x18 },  // 0x65 e
    { 0x00, 0x08, 0x7E, 0x09, 0x02 },  // 0x66 f
    { 0x18, 0xA4, 0xA4, 0x9C, 0x78 },  // 0x67 g
    { 0x7F, 0x08, 0x04, 0x04, 0x78 },  // 0x68 h
    { 0x00, 0x44, 0x7D, 0x40, 0x00 },  // 0x69 i
    { 0x20, 0x40, 0x40, 0x3D, 0x00 },  // 0x6A j
    { 0x7F, 0x10, 0x28, 0x44, 0x00 },  // 0x6B k
    { 0x00, 0x41, 0x7F, 0x40, 0x00 },  // 0x6C l
    { 0x7C, 0x04, 0x78, 0x04, 0x78 },  // 0x6D m
    { 0x7C, 0x08, 0x04, 0x04, 0x78 },  // 0x6E n
    { 0x38, 0x44, 0x44, 0x44, 0x38 },  // 0x6F o
    { 0xFC, 0x18, 0x24, 0x24, 0x18 },  // 0x70 p
    { 0x18, 0x24, 0x24, 0x18, 0xFC },  // 0x71 q
    { 0x7C, 0x08, 0x04, 0x04, 0x08 },  // 0x72 r
    { 0x48, 0x54, 0x54, 0x54, 0x24 },  // 0x73 s
    { 0x04, 0x04, 0x3F, 0x44, 0x24 },  // 0x74 t
    { 0x3C, 0x40, 0x40, 0x20, 0x7C },  // 0x75 u
    { 0x1C, 0x20, 0x40, 0x20, 0x1C },  // 0x76 v
    { 0x3C, 0x40, 0x30, 0x40, 0x3C },  // 0x77 w
    { 0x44, 0x28, 0x10, 0x28, 0x44 },  // 0x78 x
    { 0x4C, 0x90, 0x90, 0x90, 0x7C },  // 0x79 y
    { 0x44, 0x64, 0x54, 0x4C, 0x44 },  // 0x7A z
    { 0x00, 0x08, 0x36, 0x41, 0x00 },  // 0x7B {
    { 0x00, 0x00, 0x77, 0x00, 0x00 },  // 0x7C |
    { 0x00, 0x41, 0x36, 0x08, 0x00 },  // 0x7D }
    { 0x02, 0x01, 0x02, 0x04, 0x02 },  // 0x7E ~
};

static i2c_master_dev_handle_t s_dev;
static uint8_t s_fb[OLED_PAGES][OLED_WIDTH];
static bool s_ready = false;
static bool s_link_ok = false;
static bool s_powered_on = true;

static esp_err_t send_cmds(const uint8_t *cmds, size_t len)
{
    uint8_t buf[1 + sizeof(s_init_cmds)];
    buf[0] = 0x00; // control byte: command stream
    memcpy(buf + 1, cmds, len);
    return i2c_master_transmit(s_dev, buf, len + 1, 1000);
}

static esp_err_t send_data(const uint8_t *data, size_t len)
{
    uint8_t buf[1 + OLED_WIDTH];
    buf[0] = 0x40; // control byte: data stream
    memcpy(buf + 1, data, len);
    return i2c_master_transmit(s_dev, buf, len + 1, 1000);
}

static void fb_clear(void)
{
    memset(s_fb, 0, sizeof(s_fb));
}

// Draws one glyph with its top-left corner at (col, page*8). Silently
// clips glyphs (or parts of them) that fall outside the 72px-wide buffer.
static void fb_draw_char(int col, int page, char c)
{
    if (page < 0 || page >= OLED_PAGES) {
        return;
    }
    if (c < 0x20 || c > 0x7E) {
        c = ' ';
    }
    const uint8_t *glyph = s_font5x7[c - 0x20];
    for (int i = 0; i < 5; i++) {
        int x = col + i;
        if (x >= 0 && x < OLED_WIDTH) {
            s_fb[page][x] = glyph[i];
        }
    }
}

static void fb_draw_text(int col, int page, const char *s)
{
    if (!s) {
        return;
    }
    while (*s && col < OLED_WIDTH) {
        fb_draw_char(col, page, *s);
        col += 6; // 5px glyph + 1px gap
        s++;
    }
}

// Same as fb_draw_text, but wraps onto the next page(s) instead of clipping
// once a line no longer fits — at 6px/char a 72px-wide line holds only 12
// characters, well short of a full IPv4 address ("255.255.255.255" is 15),
// so anything dynamic (IP, SSID) needs to spill onto further pages.
// end_page is exclusive, so callers can reserve trailing pages (e.g. the
// link-status line) that this text is never allowed to wrap into.
static void fb_draw_text_wrapped(int start_page, int end_page, const char *s)
{
    if (!s) {
        return;
    }
    int page = start_page;
    int col = 0;
    while (*s && page < end_page) {
        if (col + 5 > OLED_WIDTH) {
            page++;
            col = 0;
            if (page >= end_page) {
                break;
            }
        }
        fb_draw_char(col, page, *s);
        col += 6;
        s++;
    }
}

static esp_err_t fb_flush(void)
{
    for (int page = 0; page < OLED_PAGES; page++) {
        int x = OLED_X_OFFSET;
        uint8_t addr_cmds[3] = {
            (uint8_t)(0x10 | (x >> 4)),   // column address, high nibble
            (uint8_t)(0x00 | (x & 0x0F)), // column address, low nibble
            (uint8_t)(0xB0 | page),       // page start address
        };
        esp_err_t ret = send_cmds(addr_cmds, sizeof(addr_cmds));
        if (ret != ESP_OK) {
            return ret;
        }
        ret = send_data(s_fb[page], OLED_WIDTH);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    return ESP_OK;
}

esp_err_t oled_display_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = CONFIG_GW_OLED_SDA_GPIO,
        .scl_io_num = CONFIG_GW_OLED_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus;
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &bus);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = CONFIG_GW_OLED_I2C_ADDR,
        .scl_speed_hz = 400000,
    };
    ret = i2c_master_bus_add_device(bus, &dev_cfg, &s_dev);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = send_cmds(s_init_cmds, sizeof(s_init_cmds));
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SSD1306 init sequence failed: %s "
                      "(wrong SDA/SCL GPIOs? some board batches use 5/6 instead of 8/9)",
                 esp_err_to_name(ret));
        return ret;
    }

    fb_clear();
    fb_flush();
    s_ready = true;
    ESP_LOGI(TAG, "OLED ready: SDA=GPIO%d SCL=GPIO%d addr=0x%02X",
             CONFIG_GW_OLED_SDA_GPIO, CONFIG_GW_OLED_SCL_GPIO, CONFIG_GW_OLED_I2C_ADDR);
    return ESP_OK;
}

// Redraws the reserved bottom page from the cached s_link_ok, so it survives
// a subsequent oled_display_show() (which clears the whole framebuffer)
// regardless of call order between the two.
static void draw_status_line(void)
{
    memset(s_fb[OLED_STATUS_PAGE], 0, OLED_WIDTH);
    fb_draw_text(0, OLED_STATUS_PAGE, s_link_ok ? "UART OK" : "UART...");
}

void oled_display_show(const char *line1, const char *line2)
{
    if (!s_ready) {
        return;
    }
    fb_clear();
    fb_draw_text(0, 0, line1);
    fb_draw_text_wrapped(1, OLED_STATUS_PAGE, line2);
    draw_status_line();
    fb_flush();
}

void oled_display_set_link_status(bool ok)
{
    if (!s_ready) {
        return;
    }
    s_link_ok = ok;
    draw_status_line();
    fb_flush();
}

void oled_display_set_power(bool on)
{
    if (!s_ready) {
        return;
    }
    uint8_t cmd = on ? 0xAF : 0xAE;
    if (send_cmds(&cmd, 1) == ESP_OK) {
        s_powered_on = on;
    }
}

bool oled_display_is_on(void)
{
    return s_powered_on;
}

#else // !CONFIG_GW_OLED_ENABLED

esp_err_t oled_display_init(void)
{
    return ESP_OK;
}

void oled_display_show(const char *line1, const char *line2)
{
    (void)line1;
    (void)line2;
}

void oled_display_set_power(bool on)
{
    (void)on;
}

bool oled_display_is_on(void)
{
    return false;
}

void oled_display_set_link_status(bool ok)
{
    (void)ok;
}

#endif
