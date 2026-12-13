/*
 * bootmenu.c - on-screen boot menu for ud710_7h10 (Tianyi No.1 2021)
 *
 * The menu is drawn with the u-boot LCD console, so it always matches the
 * console geometry (rows/cols) and can never leave the visible area:
 *
 *        U-Boot Boot Menu
 *        -----------------
 *           normal
 *           recovery
 *           fastboot
 *        >  usbterm
 *        Auto boot in 5 s   VOL+/- move   POWER ok
 *
 * VOL_UP / VOL_DOWN move the cursor, the power key confirms.  Any key press
 * restarts the timeout, so the menu waits another MENU_TIMEOUT_MS.  If nothing
 * is pressed the highlighted entry is booted (default: usbterm).
 *
 * SPDX-License-Identifier: GPL-2.0+
 */

#include <common.h>
#include <command.h>
#include <boot_mode.h>
#include <lcd.h>
#include <linux/input.h>
#include <asm/arch/sprd_eic.h>

extern int drv_lcd_init(void);
extern void lcd_enable(void);
extern void set_backlight(uint32_t value);
extern unsigned char board_key_scan(void);
extern int sprd_eic_get(unsigned offset);
extern int sprd_eic_request(unsigned offset);

#define MENU_TIMEOUT_MS    5000
#define MENU_ITEM_CNT      4
#define MENU_DEFAULT_ITEM  3    /* usbterm */

static const char *const menu_name[MENU_ITEM_CNT] = {
    "normal", "recovery", "fastboot", "usbterm",
};

static const char *const menu_cmd[MENU_ITEM_CNT] = {
    "cboot normal", "cboot recovery", "cboot fastboot", "usbterm",
};

static int m_cols, m_rows, m_width, m_row0;

static void menu_geometry(void)
{
    m_cols = lcd_get_screen_columns();
    m_rows = lcd_get_screen_rows();

    if (m_cols < 24)
        m_cols = 24;
    if (m_rows < 12)
        m_rows = 12;

    m_width = m_cols - 4;
    if (m_width > 44)
        m_width = 44;

    m_row0 = (m_rows - (MENU_ITEM_CNT + 6)) / 2;
    if (m_row0 < 1)
        m_row0 = 1;
}

static void draw_row(int row, const char *text)
{
    char buf[80];
    int i, n;

    if (row < 0 || row >= m_rows)
        return;

    n = strlen(text);
    if (n > m_width)
        n = m_width;

    for (i = 0; i < m_width; i++)
        buf[i] = (i < n) ? text[i] : ' ';
    buf[m_width] = '\0';

    lcd_position_cursor((m_cols - m_width) / 2, row);
    lcd_puts(buf);
}

static void draw_footer(int remain, int auto_boot)
{
    char buf[96];

    if (auto_boot)
        sprintf(buf, "Auto boot in %d s   VOL+/- move   POWER ok", remain);
    else
        sprintf(buf, "Auto boot cancelled     VOL+/-   POWER ok");
    draw_row(m_row0 + MENU_ITEM_CNT + 3, buf);
}

static void menu_draw(int sel, int remain, int auto_boot)
{
    char buf[96];
    int i, row;

    menu_geometry();

    row = m_row0;
    draw_row(row++, "U-Boot Boot Menu");
    draw_row(row++, "-----------------");

    for (i = 0; i < MENU_ITEM_CNT; i++) {
        sprintf(buf, "%s %s", (i == sel) ? ">" : " ", menu_name[i]);
        draw_row(row++, buf);
    }

    draw_row(row++, "");
    draw_footer(remain, auto_boot);
}

/* ---------------- keys ---------------- */

#define KEY_NONE (-1)

/*
 * Power key: EIC_PBINT / EIC_PBINT2 are PMIC EIC lines.  Their polarity is
 * not the same on every board, so instead of assuming a level we take a
 * baseline when the menu starts and treat a change as a press.
 */
static int pwr_state(void)
{
    int v = 0;

    sprd_eic_request(EIC_PBINT);
    sprd_eic_request(EIC_PBINT2);
    udelay(1000);

    if (sprd_eic_get(EIC_PBINT) > 0)
        v |= 1;
    if (sprd_eic_get(EIC_PBINT2) > 0)
        v |= 2;

    return v;
}

static int do_menu(int timeout_ms)
{
    int sel = MENU_DEFAULT_ITEM;
    int last_raw = KEY_NONE, held = KEY_NONE;
    int pwr_base, pwr_cnt = 0;
    ulong start;
    int last_remain = -1;
    int auto_boot = 1;

    pwr_base = pwr_state();
    start = get_timer(0);

    menu_draw(sel, (timeout_ms + 999) / 1000, auto_boot);

    for (;;) {
        ulong elapsed = get_timer(start);
        int remain;
        int key;

        if (auto_boot && (int)elapsed >= timeout_ms)
            return sel;

        remain = (timeout_ms - (int)elapsed + 999) / 1000;

        key = board_key_scan();
        if (key == KEY_RESERVED)
            key = KEY_NONE;

        if (key == last_raw) {
            if (key != KEY_NONE && key != held) {
                held = key;
                if (key == KEY_VOLUMEUP)
                    sel = (sel + MENU_ITEM_CNT - 1) % MENU_ITEM_CNT;
                else if (key == KEY_VOLUMEDOWN)
                    sel = (sel + 1) % MENU_ITEM_CNT;

                /* any key press cancels the automatic boot */
                auto_boot = 0;
                last_remain = -1;
                menu_draw(sel, 0, auto_boot);
            }
        } else {
            last_raw = key;
            if (key == KEY_NONE)
                held = KEY_NONE;
        }

        if (pwr_state() != pwr_base) {
            if (++pwr_cnt >= 3)
                return sel;
        } else {
            pwr_cnt = 0;
        }

        if (auto_boot && remain != last_remain) {
            last_remain = remain;
            draw_footer(remain, 1);
        }

        mdelay(30);
    }
}

/* ---------------- commands ---------------- */

static int do_bootmenu(cmd_tbl_t *cmdtp, int flag, int argc,
                       char *const argv[])
{
    int timeout = MENU_TIMEOUT_MS;
    int sel;

    if (argc > 1)
        timeout = simple_strtoul(argv[1], NULL, 10) * 1000;

    if (!lcd_is_enabled) {
        drv_lcd_init();
        if (!lcd_is_enabled) {
            printf("[bootmenu] LCD not available, booting usbterm\n");
            run_command("usbterm", 0);
            return 0;
        }
    }

    lcd_enable();
    set_backlight(BACKLIGHT_ON);

    menu_geometry();
    printf("[bootmenu] panel %dx%d cols=%d rows=%d row0=%d\n",
           panel_info.vl_col, panel_info.vl_row, m_cols, m_rows, m_row0);

    sel = do_menu(timeout);

    printf("[bootmenu] booting '%s' (%s)\n",
           menu_name[sel], menu_cmd[sel]);

    if (run_command(menu_cmd[sel], 0) != 0) {
        printf("[bootmenu] '%s' failed, fallback to usbterm\n",
               menu_cmd[sel]);
        run_command("usbterm", 0);
    }

    return 0;
}

U_BOOT_CMD(
    bootmenu, 2, 1, do_bootmenu,
    "show the LCD boot menu",
    " [timeout_sec]\n"
    "    - normal / recovery / fastboot / usbterm, VOL+/- selects,\n"
    "      POWER confirms, default entry usbterm\n"
);

/* ---------------- key diagnostic ---------------- */

static int do_keytest(cmd_tbl_t *cmdtp, int flag, int argc,
                      char *const argv[])
{
    int secs = (argc > 1) ? simple_strtoul(argv[1], NULL, 10) : 15;
    ulong start = get_timer(0);
    int i;

    printf("keytest: %d s, EIC160..167 and scan state\n", secs);

    while ((int)get_timer(start) < secs * 1000) {
        for (i = 160; i <= 167; i++)
            sprd_eic_request(i);
        udelay(1500);

        printf("eic:");
        for (i = 160; i <= 167; i++)
            printf(" %d=%d", i, sprd_eic_get(i));
        printf("  scan=0x%x pwr=%d\n", board_key_scan(), pwr_state());

        mdelay(300);
    }

    return 0;
}

U_BOOT_CMD(
    keytest, 2, 1, do_keytest,
    "dump raw key/EIC states (debug)",
    " [seconds]"
);
