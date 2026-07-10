/*
 * colorful-fan-gui.c - GTK3 fan controller for COLORFUL X15 AT 23
 *
 * UI style follows the existing local fan_control.c mockup, but the hardware
 * control path is tuxedo_io / Clevo WMI, not it5570 hwmon.
 *
 * Build:
 *   gcc -O2 -Wall -Wextra -o colorful-fan-gui colorful-fan-gui.c \
 *       $(pkg-config --cflags --libs gtk+-3.0) -lm
 *
 * Run:
 *   sudo -E ./colorful-fan-gui
 */

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <gtk/gtk.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tuxedo-drivers-4.22.2-colorful/tuxedo_io/tuxedo_io_ioctl.h"

#define APP_TITLE "Skyfd fan V2.18"
#define REFRESH_MS 1000

#define LOCAL_MOD_BASE "/home/skyfd/fan/tuxedo-drivers-4.22.2-colorful"
#define CONFIG_PATH "/home/skyfd/fan/colorful-fan-gui.ini"
#define VITALS_DIR "/run/skyfd-fan-vitals"
#define VITALS_CPU_PATH VITALS_DIR "/cpu_fan"
#define VITALS_GPU_PATH VITALS_DIR "/gpu_fan"

static const struct {
    int temp;
    int pwm;
} CURVE[] = {
    {35, 20}, {45, 35}, {55, 50}, {65, 65}, {75, 80}, {85, 92}, {95, 100}
};
#define CURVE_N (int)(sizeof(CURVE) / sizeof(CURVE[0]))

static char g_cpu_hw[256];

static int g_tux_fd = -1;
static int g_connected = 0;
static int g_hwcheck = 0;
static char g_ifname[64];

static int g_pwm_pct[2] = {0, 0};
static int g_target_pct[2] = {-1, -1};
static int g_cpu_temp = 0;
static int g_gpu_temp = 0;

static int g_turbo = 0;
static int g_autostart = 0;
static int g_min_lock = 0;
static int g_min_pct = 30;
static int g_show_rpm = 0;
static int g_fan_count = 2;
static int g_cpu_smart = 0;
static int g_gpu_smart = 0;
static int g_bios_auto = 0;
static int g_cpu_bias = 7;
static int g_gpu_bias = 7;
static int g_boot_en = 0;
static int g_boot_pct = 50;
static int g_boot_sec = 3;
static int g_updating_ui = 0;
static int g_turbo_snapshot_valid = 0;
static int g_turbo_prev_pwm[2] = {0, 0};
static int g_turbo_prev_target[2] = {-1, -1};
static int g_turbo_prev_cpu_smart = 0;
static int g_turbo_prev_gpu_smart = 0;

static GtkWidget *w_lbl_cpu_spd, *w_lbl_gpu_spd;
static GtkWidget *w_lbl_cpu_tmp, *w_lbl_gpu_tmp;
static GtkWidget *w_lbl_cpu_bias, *w_lbl_gpu_bias;
static GtkWidget *w_lbl_status;
static GtkWidget *w_scale_cpu_bias, *w_scale_gpu_bias;
static GtkWidget *w_scale_fan1, *w_scale_fan2;
static GtkWidget *w_spin_min, *w_spin_bspd, *w_spin_bsec;
static GtkWidget *w_chk_turbo, *w_chk_auto, *w_chk_minlk;
static GtkWidget *w_chk_cpusm, *w_chk_gpusm;
static GtkWidget *w_chk_bootsm;

static void normalize_gtk_environment(void)
{
    /*
     * Launching with sudo -E inherits the user's GTK theme and can make the
     * controls look different from the app-menu pkexec launch. Pin GTK to the
     * same plain default look before gtk_init() reads its environment.
     */
    unsetenv("GTK_RC_FILES");
    unsetenv("GTK2_RC_FILES");
    setenv("GTK_THEME", "Adwaita", 1);
}

static const char *APP_CSS =
    "window, window.background { background-color: transparent; }"
    "decoration { border-radius:10px; }"
    ".app-shell { background-color:#f0f0f0; border-bottom-left-radius:10px;"
    "             border-bottom-right-radius:10px; padding:10px; }"
    ".title  { font-size:14px; font-weight:bold; color:#111; }"
    ".ec-ver { font-size:11px; color:#555; }"
    ".stat   { font-size:12px; color:#222; }"
    ".muted  { font-size:12px; color:#888; }"
    ".slbl   { font-size:11px; color:#444; }"
    ".bval   { font-size:12px; font-weight:bold; color:#1565c0; }"
    ".warn   { font-size:12px; font-weight:bold; color:#b00020; }"
    ".ok     { font-size:12px; font-weight:bold; color:#007a3d; }"
    "scale trough { background-color:#d0d0d0; min-height:5px; border-radius:3px; }"
    "scale highlight { background-color:#00a86b; border-radius:3px; }"
    "scale slider { background-color:#00a86b; min-width:13px; min-height:13px; border-radius:7px; }"
    "checkbutton indicator { min-width:14px; min-height:14px; border-radius:2px; border:1.5px solid #aaa; }"
    "checkbutton:checked indicator { background-color:#00a86b; border-color:#00a86b; }"
    ".cbtn { background-color:#ebebeb; border:1px solid #bbb; border-radius:6px;"
    "        color:#333; font-size:11px; padding:3px 14px; }"
    ".cbtn:hover { background-color:#ddd; }"
    "frame > border { border:1px solid #c0c0c0; border-radius:5px; }";

static int read_u32(unsigned long req, const char *name, uint32_t *out)
{
    if (g_tux_fd < 0)
        return -1;
    if (ioctl(g_tux_fd, req, out) < 0) {
        fprintf(stderr, "%s ioctl failed: %s\n", name, strerror(errno));
        return -1;
    }
    return 0;
}

static int write_u32(unsigned long req, const char *name, uint32_t value)
{
    if (g_tux_fd < 0)
        return -1;
    if (ioctl(g_tux_fd, req, &value) < 0) {
        fprintf(stderr, "%s ioctl failed: %s\n", name, strerror(errno));
        return -1;
    }
    return 0;
}

static uint32_t percent_to_pwm(int percent)
{
    if (percent < 0)
        percent = 0;
    if (percent > 100)
        percent = 100;
    return ((uint32_t)percent * 255u + 50u) / 100u;
}

static int pwm_to_percent(uint32_t pwm)
{
    if (pwm > 255)
        pwm = 255;
    return (int)((pwm * 100u + 127u) / 255u);
}

static int faninfo_pwm(uint32_t faninfo)
{
    return pwm_to_percent(faninfo & 0xffu);
}

static void clear_vitals_status(void)
{
    unlink(VITALS_CPU_PATH);
    unlink(VITALS_GPU_PATH);
}

static void write_vitals_value(const char *path, int pct)
{
    char tmp[160];
    FILE *f;

    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f)
        return;

    fprintf(f, "%.4f\n", (double)pct / 100.0);
    fclose(f);
    chmod(tmp, 0644);
    rename(tmp, path);
    chmod(path, 0644);
}

static void write_vitals_status(void)
{
    if (mkdir(VITALS_DIR, 0755) != 0 && errno != EEXIST)
        return;
    chmod(VITALS_DIR, 0755);
    write_vitals_value(VITALS_CPU_PATH, g_pwm_pct[0]);
    write_vitals_value(VITALS_GPU_PATH, g_pwm_pct[1]);
}

static void clamp_pct(int *pct)
{
    if (*pct < 0)
        *pct = 0;
    if (*pct > 100)
        *pct = 100;
    if (g_min_lock && *pct > 0 && *pct < g_min_pct)
        *pct = g_min_pct;
}

static int open_tuxedo_io(void)
{
    if (g_tux_fd >= 0)
        return 1;

    g_tux_fd = open("/dev/tuxedo_io", O_RDWR);
    if (g_tux_fd >= 0)
        return 1;

    if (geteuid() != 0)
        return 0;

    (void)system("modprobe led_class_multicolor sparse-keymap battery wmi >/dev/null 2>&1");
    (void)system("insmod " LOCAL_MOD_BASE "/tuxedo_compatibility_check/tuxedo_compatibility_check.ko >/dev/null 2>&1");
    (void)system("insmod " LOCAL_MOD_BASE "/tuxedo_keyboard.ko >/dev/null 2>&1");
    (void)system("insmod " LOCAL_MOD_BASE "/clevo_wmi.ko >/dev/null 2>&1");
    (void)system("insmod " LOCAL_MOD_BASE "/tuxedo_io/tuxedo_io.ko >/dev/null 2>&1");

    g_tux_fd = open("/dev/tuxedo_io", O_RDWR);
    return g_tux_fd >= 0;
}

static void close_tuxedo_io(void)
{
    if (g_tux_fd >= 0) {
        close(g_tux_fd);
        g_tux_fd = -1;
    }
}

static int refresh_fan_status(void)
{
    uint32_t hw = 0, fan1 = 0, fan2 = 0, fan3 = 0;
    char ifname[64] = {0};

    if (!open_tuxedo_io()) {
        g_connected = 0;
        clear_vitals_status();
        return 0;
    }

    g_connected = 1;
    if (read_u32(R_HWCHECK_CL, "R_HWCHECK_CL", &hw) == 0)
        g_hwcheck = (int)hw;
    if (ioctl(g_tux_fd, R_CL_HW_IF_STR, ifname) == 0) {
        strncpy(g_ifname, ifname[0] ? ifname : "(none)", sizeof(g_ifname) - 1);
        g_ifname[sizeof(g_ifname) - 1] = '\0';
    }

    if (read_u32(R_CL_FANINFO1, "R_CL_FANINFO1", &fan1) == 0)
        g_pwm_pct[0] = faninfo_pwm(fan1);
    if (read_u32(R_CL_FANINFO2, "R_CL_FANINFO2", &fan2) == 0)
        g_pwm_pct[1] = faninfo_pwm(fan2);
    (void)fan3;
    write_vitals_status();
    return 1;
}

static int set_fans_pct(int fan1_pct, int fan2_pct)
{
    uint32_t pwm1, pwm2, packed;

    clamp_pct(&fan1_pct);
    clamp_pct(&fan2_pct);

    if (!open_tuxedo_io())
        return 0;

    g_bios_auto = 0;
    pwm1 = percent_to_pwm(fan1_pct);
    pwm2 = percent_to_pwm(fan2_pct);
    packed = pwm1 | (pwm2 << 8);

    if (write_u32(W_CL_FANSPEED, "W_CL_FANSPEED", packed) != 0)
        return 0;

    g_target_pct[0] = fan1_pct;
    g_target_pct[1] = fan2_pct;
    g_pwm_pct[0] = fan1_pct;
    g_pwm_pct[1] = fan2_pct;
    write_vitals_status();
    return 1;
}

static int set_fan_pct(int idx, int pct)
{
    int fan1 = g_pwm_pct[0];
    int fan2 = g_pwm_pct[1];
    if (idx == 0)
        fan1 = pct;
    else
        fan2 = pct;
    return set_fans_pct(fan1, fan2);
}

static int fan_auto_all(void)
{
    int ok;

    if (!open_tuxedo_io())
        return 0;
    g_target_pct[0] = -1;
    g_target_pct[1] = -1;
    ok = write_u32(W_CL_FANAUTO, "W_CL_FANAUTO", 0) == 0;
    if (ok)
        g_bios_auto = 1;
    return ok;
}

static void apply_minimum_speed_now(void)
{
    int fan1, fan2;

    if (!g_min_lock || g_min_pct <= 0)
        return;

    fan1 = g_pwm_pct[0];
    fan2 = g_pwm_pct[1];

    if (fan1 < g_min_pct)
        fan1 = g_min_pct;
    if (fan2 < g_min_pct)
        fan2 = g_min_pct;

    if (fan1 != g_pwm_pct[0] || fan2 != g_pwm_pct[1])
        set_fans_pct(fan1, fan2);
}

static int find_hwmon(const char *needle, char *out, size_t sz)
{
    glob_t g;
    int ok = 0;
    if (glob("/sys/class/hwmon/hwmon*/name", 0, NULL, &g))
        return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        FILE *f = fopen(g.gl_pathv[i], "r");
        if (!f)
            continue;
        char buf[64] = {0};
        fgets(buf, sizeof(buf), f);
        fclose(f);
        if (strstr(buf, needle)) {
            char *sl = strrchr(g.gl_pathv[i], '/');
            if (sl) {
                size_t n = (size_t)(sl - g.gl_pathv[i]);
                if (n < sz) {
                    strncpy(out, g.gl_pathv[i], n);
                    out[n] = '\0';
                    ok = 1;
                }
            }
            break;
        }
    }
    globfree(&g);
    return ok;
}

static int hw_read(const char *base, const char *node)
{
    char path[320];
    FILE *f;
    int v = -1;

    snprintf(path, sizeof(path), "%s/%s", base, node);
    f = fopen(path, "r");
    if (!f)
        return -1;
    fscanf(f, "%d", &v);
    fclose(f);
    return v;
}

static int temp2pwm(int temp, int bias)
{
    int eff = temp + (bias - 7) * 2;
    if (eff <= CURVE[0].temp)
        return CURVE[0].pwm;
    if (eff >= CURVE[CURVE_N - 1].temp)
        return CURVE[CURVE_N - 1].pwm;
    for (int i = 1; i < CURVE_N; i++) {
        if (eff <= CURVE[i].temp) {
            double r = (double)(eff - CURVE[i - 1].temp) /
                       (double)(CURVE[i].temp - CURVE[i - 1].temp);
            return (int)(CURVE[i - 1].pwm + r * (CURVE[i].pwm - CURVE[i - 1].pwm));
        }
    }
    return 100;
}

static void save_config(void)
{
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f)
        return;
    fprintf(f, "自启=%d\n", g_autostart);
    fprintf(f, "CPU智能切换=%d\n", g_cpu_smart);
    fprintf(f, "GPU智能切换=%d\n", g_gpu_smart);
    fprintf(f, "最低转速选中=%d\n", g_min_lock);
    fprintf(f, "最低转速=%d\n", g_min_pct);
    fprintf(f, "风扇个数=%d\n", g_fan_count);
    fprintf(f, "CPU滑动条值=%d\n", g_cpu_bias);
    fprintf(f, "GPU滑动条值=%d\n", g_gpu_bias);
    fprintf(f, "开机起转时间=%d\n", g_boot_sec);
    fprintf(f, "起转速度=%d\n", g_boot_pct);
    fprintf(f, "开机起转速度=%d\n", g_boot_en);
    fclose(f);
}

static void load_config(void)
{
    FILE *f = fopen(CONFIG_PATH, "r");
    char line[256];
    if (!f)
        return;

    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        char *key, *val, *p;
        if (!eq)
            continue;
        *eq = '\0';
        key = line;
        val = eq + 1;
        while (*val == ' ' || *val == '\t')
            val++;
        p = val;
        while (*p && *p != '\r' && *p != '\n')
            p++;
        *p = '\0';

        if (strcmp(key, "自启") == 0)
            g_autostart = atoi(val);
        else if (strcmp(key, "CPU智能切换") == 0)
            g_cpu_smart = atoi(val);
        else if (strcmp(key, "GPU智能切换") == 0)
            g_gpu_smart = atoi(val);
        else if (strcmp(key, "最低转速选中") == 0)
            g_min_lock = atoi(val);
        else if (strcmp(key, "最低转速") == 0)
            g_min_pct = atoi(val);
        else if (strcmp(key, "风扇个数") == 0)
            g_fan_count = atoi(val);
        else if (strcmp(key, "CPU滑动条值") == 0)
            g_cpu_bias = atoi(val);
        else if (strcmp(key, "GPU滑动条值") == 0)
            g_gpu_bias = atoi(val);
        else if (strcmp(key, "开机起转时间") == 0)
            g_boot_sec = atoi(val);
        else if (strcmp(key, "起转速度") == 0)
            g_boot_pct = atoi(val);
        else if (strcmp(key, "开机起转速度") == 0)
            g_boot_en = atoi(val);
    }
    fclose(f);
}

static GtkWidget *lbl(const char *txt, const char *cls)
{
    GtkWidget *w = gtk_label_new(txt);
    gtk_label_set_xalign(GTK_LABEL(w), 0.0f);
    if (cls)
        gtk_style_context_add_class(gtk_widget_get_style_context(w), cls);
    return w;
}

static GtkWidget *hrow(GtkWidget *a, GtkWidget *b, int sp)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, sp);
    if (a)
        gtk_box_pack_start(GTK_BOX(row), a, FALSE, FALSE, 0);
    if (b)
        gtk_box_pack_start(GTK_BOX(row), b, FALSE, FALSE, 0);
    return row;
}

static GtkWidget *combo(const char **items, int n, int active)
{
    GtkWidget *c = gtk_combo_box_text_new();
    for (int i = 0; i < n; i++)
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(c), items[i]);
    gtk_combo_box_set_active(GTK_COMBO_BOX(c), active);
    gtk_widget_set_size_request(c, 60, -1);
    return c;
}

static void update_labels(void)
{
    char buf[160];
    const char *cls;

    g_updating_ui = 1;
    gtk_range_set_value(GTK_RANGE(w_scale_fan1), g_pwm_pct[0]);
    gtk_range_set_value(GTK_RANGE(w_scale_fan2), g_pwm_pct[1]);
    g_updating_ui = 0;

    snprintf(buf, sizeof(buf), "当前CPU风扇速度: %d%%", g_pwm_pct[0]);
    gtk_label_set_text(GTK_LABEL(w_lbl_cpu_spd), buf);
    snprintf(buf, sizeof(buf), "当前GPU风扇速度: %d%%", g_pwm_pct[1]);
    gtk_label_set_text(GTK_LABEL(w_lbl_gpu_spd), buf);

    snprintf(buf, sizeof(buf), "温度: %d", g_cpu_temp);
    gtk_label_set_text(GTK_LABEL(w_lbl_cpu_tmp), buf);
    snprintf(buf, sizeof(buf), "温度: %d", g_gpu_temp);
    gtk_label_set_text(GTK_LABEL(w_lbl_gpu_tmp), buf);

    if (g_connected && g_hwcheck == 1)
        snprintf(buf, sizeof(buf), "控制接口: %s%s",
                 g_ifname[0] ? g_ifname : "clevo_wmi",
                 g_bios_auto ? " (BIOS控制)" : "");
    else if (geteuid() != 0)
        snprintf(buf, sizeof(buf), "未连接: 请用 sudo -E 运行");
    else
        snprintf(buf, sizeof(buf), "未连接: /dev/tuxedo_io 不可用");

    gtk_label_set_text(GTK_LABEL(w_lbl_status), buf);
    cls = (g_connected && g_hwcheck == 1) ? "ok" : "warn";
    gtk_style_context_remove_class(gtk_widget_get_style_context(w_lbl_status), "ok");
    gtk_style_context_remove_class(gtk_widget_get_style_context(w_lbl_status), "warn");
    gtk_style_context_add_class(gtk_widget_get_style_context(w_lbl_status), cls);
}

static gboolean poll_all(gpointer data)
{
    (void)data;

    if (!g_cpu_hw[0])
        find_hwmon("coretemp", g_cpu_hw, sizeof(g_cpu_hw));

    refresh_fan_status();

    if (g_cpu_hw[0]) {
        int t = hw_read(g_cpu_hw, "temp1_input");
        g_cpu_temp = t > 0 ? t / 1000 : 0;
    }

    if (!g_gpu_temp)
        g_gpu_temp = g_cpu_temp;

    if (g_connected) {
        int fan1 = g_pwm_pct[0];
        int fan2 = g_pwm_pct[1];

        if (g_turbo) {
            fan1 = 100;
            fan2 = 100;
        } else {
            if (g_cpu_smart)
                fan1 = temp2pwm(g_cpu_temp, g_cpu_bias);
            if (g_gpu_smart)
                fan2 = temp2pwm(g_gpu_temp > 0 ? g_gpu_temp : g_cpu_temp, g_gpu_bias);
        }

        if (g_turbo || g_cpu_smart || g_gpu_smart) {
            if (fan1 != g_target_pct[0] || fan2 != g_target_pct[1])
                set_fans_pct(fan1, fan2);
        }
    }

    update_labels();
    return G_SOURCE_CONTINUE;
}

static void cb_turbo(GtkToggleButton *b, gpointer data)
{
    (void)data;
    int enabled = gtk_toggle_button_get_active(b);

    if (enabled && !g_turbo) {
        g_turbo_snapshot_valid = 1;
        g_turbo_prev_pwm[0] = g_pwm_pct[0];
        g_turbo_prev_pwm[1] = g_pwm_pct[1];
        g_turbo_prev_target[0] = g_target_pct[0];
        g_turbo_prev_target[1] = g_target_pct[1];
        g_turbo_prev_cpu_smart = g_cpu_smart;
        g_turbo_prev_gpu_smart = g_gpu_smart;
    }

    g_turbo = enabled;
    if (g_turbo) {
        set_fans_pct(100, 100);
    } else if (g_turbo_snapshot_valid) {
        g_cpu_smart = g_turbo_prev_cpu_smart;
        g_gpu_smart = g_turbo_prev_gpu_smart;
        g_target_pct[0] = g_turbo_prev_target[0];
        g_target_pct[1] = g_turbo_prev_target[1];
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), g_cpu_smart);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), g_gpu_smart);

        if (g_cpu_smart || g_gpu_smart) {
            int fan1 = g_cpu_smart ? temp2pwm(g_cpu_temp, g_cpu_bias) : g_turbo_prev_pwm[0];
            int fan2 = g_gpu_smart ? temp2pwm(g_gpu_temp > 0 ? g_gpu_temp : g_cpu_temp,
                                              g_gpu_bias)
                                   : g_turbo_prev_pwm[1];
            set_fans_pct(fan1, fan2);
        } else {
            set_fans_pct(g_turbo_prev_pwm[0], g_turbo_prev_pwm[1]);
        }
        g_turbo_snapshot_valid = 0;
    }
    save_config();
}

static void cb_autostart(GtkToggleButton *b, gpointer data)
{
    (void)b;
    (void)data;
    g_autostart = gtk_toggle_button_get_active(b);
    save_config();
}

static void cb_minlk(GtkToggleButton *b, gpointer data)
{
    (void)data;
    g_min_lock = gtk_toggle_button_get_active(b);
    apply_minimum_speed_now();
    save_config();
}

static void cb_minpct(GtkSpinButton *s, gpointer data)
{
    (void)data;
    g_min_pct = (int)gtk_spin_button_get_value(s);
    apply_minimum_speed_now();
    save_config();
}

static void cb_cpusm(GtkToggleButton *b, gpointer data)
{
    (void)data;
    g_cpu_smart = gtk_toggle_button_get_active(b);
    save_config();
}

static void cb_gpusm(GtkToggleButton *b, gpointer data)
{
    (void)data;
    g_gpu_smart = gtk_toggle_button_get_active(b);
    save_config();
}

static void cb_cpu_bias(GtkRange *r, gpointer data)
{
    char buf[8];
    (void)data;
    g_cpu_bias = (int)gtk_range_get_value(r);
    snprintf(buf, sizeof(buf), "%d", g_cpu_bias);
    gtk_label_set_text(GTK_LABEL(w_lbl_cpu_bias), buf);
    save_config();
}

static void cb_gpu_bias(GtkRange *r, gpointer data)
{
    char buf[8];
    (void)data;
    g_gpu_bias = (int)gtk_range_get_value(r);
    snprintf(buf, sizeof(buf), "%d", g_gpu_bias);
    gtk_label_set_text(GTK_LABEL(w_lbl_gpu_bias), buf);
    save_config();
}

static void disable_smart_for_manual(int idx)
{
    if (idx == 0 && g_cpu_smart) {
        g_cpu_smart = 0;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), FALSE);
    }
    if (idx == 1 && g_gpu_smart) {
        g_gpu_smart = 0;
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), FALSE);
    }
}

static void cb_fan1_manual(GtkRange *r, gpointer data)
{
    int pct;
    (void)data;
    if (g_updating_ui)
        return;
    pct = (int)gtk_range_get_value(r);
    disable_smart_for_manual(0);
    set_fan_pct(0, pct);
    save_config();
}

static void cb_fan2_manual(GtkRange *r, gpointer data)
{
    int pct;
    (void)data;
    if (g_updating_ui)
        return;
    pct = (int)gtk_range_get_value(r);
    disable_smart_for_manual(1);
    set_fan_pct(1, pct);
    save_config();
}

static void cb_showrpm(GtkComboBoxText *c, gpointer data)
{
    const char *t;
    (void)data;
    t = gtk_combo_box_text_get_active_text(c);
    g_show_rpm = t ? atoi(t) : 0;
    save_config();
}

static void cb_fancount(GtkComboBoxText *c, gpointer data)
{
    const char *t;
    (void)data;
    t = gtk_combo_box_text_get_active_text(c);
    g_fan_count = t ? atoi(t) : 2;
    save_config();
}

static void cb_booten(GtkToggleButton *b, gpointer data)
{
    (void)data;
    g_boot_en = gtk_toggle_button_get_active(b);
    save_config();
}

static void cb_bootsec(GtkSpinButton *s, gpointer data)
{
    (void)data;
    g_boot_sec = (int)gtk_spin_button_get_value(s);
    save_config();
}

static void cb_bootpct(GtkSpinButton *s, gpointer data)
{
    (void)data;
    g_boot_pct = (int)gtk_spin_button_get_value(s);
    save_config();
}

static void cb_auto_button(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    g_turbo = 0;
    g_cpu_smart = 0;
    g_gpu_smart = 0;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_turbo), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), FALSE);
    fan_auto_all();
    save_config();
}

static void cb_stop_button(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    g_turbo = 0;
    g_cpu_smart = 0;
    g_gpu_smart = 0;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_turbo), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), FALSE);
    set_fans_pct(0, 0);
    save_config();
}

static void cb_both_30(GtkButton *b, gpointer data)
{
    (void)b;
    (void)data;
    g_turbo = 0;
    g_cpu_smart = 0;
    g_gpu_smart = 0;
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_turbo), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), FALSE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), FALSE);
    set_fans_pct(30, 30);
    save_config();
}

static void cb_destroy(GtkWidget *w, gpointer data)
{
    (void)w;
    (void)data;
    fan_auto_all();
    close_tuxedo_io();
    gtk_main_quit();
}

static GtkWidget *button_with_class(const char *text)
{
    GtkWidget *btn = gtk_button_new_with_label(text);
    gtk_style_context_add_class(gtk_widget_get_style_context(btn), "cbtn");
    return btn;
}

static gboolean cb_bias_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer data)
{
    GtkRange *range = GTK_RANGE(widget);
    GtkAdjustment *adjustment = gtk_range_get_adjustment(range);
    gdouble value = gtk_range_get_value(range);
    gdouble min = gtk_adjustment_get_lower(adjustment);
    gdouble max = gtk_adjustment_get_upper(adjustment);
    int direction = 0;
    (void)data;

    if (event->direction == GDK_SCROLL_UP || event->direction == GDK_SCROLL_RIGHT) {
        direction = 1;
    } else if (event->direction == GDK_SCROLL_DOWN || event->direction == GDK_SCROLL_LEFT) {
        direction = -1;
    } else if (event->direction == GDK_SCROLL_SMOOTH) {
        if (fabs(event->delta_y) >= fabs(event->delta_x)) {
            if (event->delta_y < 0)
                direction = 1;
            else if (event->delta_y > 0)
                direction = -1;
        } else {
            if (event->delta_x > 0)
                direction = 1;
            else if (event->delta_x < 0)
                direction = -1;
        }
    }

    if (direction == 0)
        return TRUE;

    value += direction * 2.0;
    if (value < min)
        value = min;
    if (value > max)
        value = max;

    gtk_range_set_value(range, value);
    return TRUE;
}

static GtkWidget *slider_row(GtkWidget *box, const char *left, GtkWidget **scale_out,
                             int min, int max, int value, GCallback cb,
                             const char *right, GtkWidget **value_label)
{
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
    GtkWidget *ll = lbl(left, "slbl");
    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, min, max, 1);
    GtkWidget *lr = lbl(right, "slbl");
    char buf[16];

    gtk_widget_set_valign(ll, GTK_ALIGN_CENTER);
    gtk_range_set_value(GTK_RANGE(scale), value);
    gtk_scale_set_draw_value(GTK_SCALE(scale), FALSE);
    gtk_widget_set_size_request(scale, 195, -1);
    gtk_widget_set_hexpand(row, TRUE);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_widget_add_events(scale, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(scale, "value-changed", cb, NULL);
    g_signal_connect(scale, "scroll-event", G_CALLBACK(cb_bias_scroll), NULL);
    gtk_widget_set_valign(lr, GTK_ALIGN_CENTER);

    snprintf(buf, sizeof(buf), "%d", value);
    *value_label = lbl(buf, "bval");
    gtk_widget_set_valign(*value_label, GTK_ALIGN_CENTER);

    gtk_box_pack_start(GTK_BOX(row), ll, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), scale, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), lr, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), *value_label, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

    *scale_out = scale;
    return row;
}

static void build_window(void)
{
    GtkCssProvider *css = gtk_css_provider_new();
    GdkVisual *visual;
    GtkWidget *win, *root, *main_row;

    gtk_css_provider_load_from_data(css, APP_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(),
                                              GTK_STYLE_PROVIDER(css),
                                              GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", FALSE, NULL);

    win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), APP_TITLE);
    gtk_window_set_resizable(GTK_WINDOW(win), TRUE);
    gtk_window_set_default_size(GTK_WINDOW(win), 780, 410);
    visual = gdk_screen_get_rgba_visual(gdk_screen_get_default());
    if (visual)
        gtk_widget_set_visual(win, visual);
    gtk_widget_set_app_paintable(win, TRUE);
    g_signal_connect(win, "destroy", G_CALLBACK(cb_destroy), NULL);

    root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(root), "app-shell");
    gtk_widget_set_hexpand(root, TRUE);
    gtk_widget_set_vexpand(root, TRUE);
    gtk_container_add(GTK_CONTAINER(win), root);

    {
        GtkWidget *h = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *ecv = lbl("EC版本: 1.07.01", "ec-ver");
        gtk_box_pack_start(GTK_BOX(h), lbl(APP_TITLE, "title"), FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(h), gtk_label_new(""), TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(h), ecv, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(root), h, FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(root), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 2);

    w_lbl_status = lbl("控制接口: --", "warn");
    gtk_box_pack_start(GTK_BOX(root), w_lbl_status, FALSE, FALSE, 0);

    main_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(main_row, TRUE);
    gtk_widget_set_vexpand(main_row, TRUE);
    gtk_box_pack_start(GTK_BOX(root), main_row, TRUE, TRUE, 0);

    {
        GtkWidget *L = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
        gtk_widget_set_margin_end(L, 14);
        gtk_widget_set_size_request(L, 235, -1);

        w_chk_auto = gtk_check_button_new_with_label("开机自启");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_auto), g_autostart);
        g_signal_connect(w_chk_auto, "toggled", G_CALLBACK(cb_autostart), NULL);
        gtk_box_pack_start(GTK_BOX(L), w_chk_auto, FALSE, FALSE, 0);

        w_chk_turbo = gtk_check_button_new_with_label("强冷模式");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_turbo), g_turbo);
        g_signal_connect(w_chk_turbo, "toggled", G_CALLBACK(cb_turbo), NULL);
        gtk_box_pack_start(GTK_BOX(L), w_chk_turbo, FALSE, FALSE, 0);

        {
            const char *fc_items[] = {"1", "2", "4"};
            const char *rpm_items[] = {"0", "1"};
            int fc_idx = g_fan_count == 1 ? 0 : (g_fan_count == 4 ? 2 : 1);
            int rpm_idx = g_show_rpm == 1 ? 1 : 0;
            GtkWidget *cfc = combo(fc_items, 3, fc_idx);
            GtkWidget *crpm = combo(rpm_items, 2, rpm_idx);
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            g_signal_connect(cfc, "changed", G_CALLBACK(cb_fancount), NULL);
            g_signal_connect(crpm, "changed", G_CALLBACK(cb_showrpm), NULL);
            gtk_box_pack_start(GTK_BOX(row), lbl("风扇个数:", "stat"), FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), cfc, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), lbl("显示RPM:", "stat"), FALSE, FALSE, 6);
            gtk_box_pack_start(GTK_BOX(row), crpm, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(L), row, FALSE, FALSE, 0);
        }

        {
            GtkWidget *row;
            w_chk_minlk = gtk_check_button_new_with_label("最低转速");
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_minlk), g_min_lock);
            g_signal_connect(w_chk_minlk, "toggled", G_CALLBACK(cb_minlk), NULL);
            w_spin_min = gtk_spin_button_new_with_range(0, 100, 1);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(w_spin_min), g_min_pct);
            gtk_widget_set_size_request(w_spin_min, 58, -1);
            g_signal_connect(w_spin_min, "value-changed", G_CALLBACK(cb_minpct), NULL);
            row = hrow(w_chk_minlk, lbl(" 数值:", "stat"), 2);
            gtk_box_pack_start(GTK_BOX(row), w_spin_min, FALSE, FALSE, 2);
            gtk_box_pack_start(GTK_BOX(row), lbl("%", "stat"), FALSE, FALSE, 2);
            gtk_box_pack_start(GTK_BOX(L), row, FALSE, FALSE, 0);
        }

        w_lbl_cpu_spd = lbl("当前CPU风扇速度: --", "stat");
        w_lbl_gpu_spd = lbl("当前GPU风扇速度: --", "stat");
        w_lbl_cpu_tmp = lbl("温度: --", "stat");
        w_lbl_gpu_tmp = lbl("温度: --", "stat");
        gtk_box_pack_start(GTK_BOX(L), w_lbl_cpu_spd, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(L), w_lbl_gpu_spd, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(L), w_lbl_cpu_tmp, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(L), w_lbl_gpu_tmp, FALSE, FALSE, 0);

        {
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
            GtkWidget *btn_auto = button_with_class("恢复BIOS控制");
            GtkWidget *btn_stop = button_with_class("停止");
            GtkWidget *btn_30 = button_with_class("双风扇30%");
            g_signal_connect(btn_auto, "clicked", G_CALLBACK(cb_auto_button), NULL);
            g_signal_connect(btn_stop, "clicked", G_CALLBACK(cb_stop_button), NULL);
            g_signal_connect(btn_30, "clicked", G_CALLBACK(cb_both_30), NULL);
            gtk_box_pack_start(GTK_BOX(row), btn_auto, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), btn_stop, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), btn_30, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(L), row, FALSE, FALSE, 4);
        }

        gtk_box_pack_start(GTK_BOX(main_row), L, FALSE, FALSE, 0);
    }

    gtk_box_pack_start(GTK_BOX(main_row), gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE, FALSE, 8);

    {
        GtkWidget *R = gtk_box_new(GTK_ORIENTATION_VERTICAL, 7);
        gtk_widget_set_margin_start(R, 4);
        gtk_widget_set_hexpand(R, TRUE);

        slider_row(R, "CPU静音", &w_scale_cpu_bias, 1, 14, g_cpu_bias,
                   G_CALLBACK(cb_cpu_bias), "CPU激进", &w_lbl_cpu_bias);
        slider_row(R, "GPU静音", &w_scale_gpu_bias, 1, 14, g_gpu_bias,
                   G_CALLBACK(cb_gpu_bias), "GPU激进", &w_lbl_gpu_bias);

        {
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            GtkWidget *ll = lbl("CPU风扇", "slbl");
            GtkWidget *lr = lbl("手动%", "slbl");
            gtk_widget_set_hexpand(row, TRUE);
            w_scale_fan1 = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
            gtk_scale_set_draw_value(GTK_SCALE(w_scale_fan1), TRUE);
            gtk_widget_set_size_request(w_scale_fan1, 195, -1);
            gtk_widget_set_hexpand(w_scale_fan1, TRUE);
            g_signal_connect(w_scale_fan1, "value-changed", G_CALLBACK(cb_fan1_manual), NULL);
            gtk_box_pack_start(GTK_BOX(row), ll, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), w_scale_fan1, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(row), lr, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(R), row, FALSE, FALSE, 0);
        }

        {
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
            GtkWidget *ll = lbl("GPU风扇", "slbl");
            GtkWidget *lr = lbl("手动%", "slbl");
            gtk_widget_set_hexpand(row, TRUE);
            w_scale_fan2 = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
            gtk_scale_set_draw_value(GTK_SCALE(w_scale_fan2), TRUE);
            gtk_widget_set_size_request(w_scale_fan2, 195, -1);
            gtk_widget_set_hexpand(w_scale_fan2, TRUE);
            g_signal_connect(w_scale_fan2, "value-changed", G_CALLBACK(cb_fan2_manual), NULL);
            gtk_box_pack_start(GTK_BOX(row), ll, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), w_scale_fan2, TRUE, TRUE, 0);
            gtk_box_pack_start(GTK_BOX(row), lr, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(R), row, FALSE, FALSE, 0);
        }

        {
            GtkWidget *grid = gtk_grid_new();
            gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
            gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
            w_chk_cpusm = gtk_check_button_new_with_label("CPU智能开关");
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_cpusm), g_cpu_smart);
            g_signal_connect(w_chk_cpusm, "toggled", G_CALLBACK(cb_cpusm), NULL);
            w_chk_gpusm = gtk_check_button_new_with_label("GPU智能开关");
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_gpusm), g_gpu_smart);
            g_signal_connect(w_chk_gpusm, "toggled", G_CALLBACK(cb_gpusm), NULL);
            gtk_grid_attach(GTK_GRID(grid), w_chk_cpusm, 0, 0, 1, 1);
            gtk_grid_attach(GTK_GRID(grid), w_chk_gpusm, 1, 0, 1, 1);
            gtk_grid_attach(GTK_GRID(grid), gtk_check_button_new_with_label("GPU2智能开关"), 0, 1, 1, 1);
            gtk_grid_attach(GTK_GRID(grid), gtk_check_button_new_with_label("第4风扇智能开关"), 1, 1, 1, 1);
            gtk_box_pack_start(GTK_BOX(R), grid, FALSE, FALSE, 0);
        }

        {
            GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
            w_chk_bootsm = gtk_check_button_new_with_label("开机起转时间:");
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(w_chk_bootsm), g_boot_en);
            g_signal_connect(w_chk_bootsm, "toggled", G_CALLBACK(cb_booten), NULL);
            w_spin_bsec = gtk_spin_button_new_with_range(1, 60, 1);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(w_spin_bsec), g_boot_sec);
            gtk_widget_set_size_request(w_spin_bsec, 50, -1);
            g_signal_connect(w_spin_bsec, "value-changed", G_CALLBACK(cb_bootsec), NULL);
            w_spin_bspd = gtk_spin_button_new_with_range(0, 100, 1);
            gtk_spin_button_set_value(GTK_SPIN_BUTTON(w_spin_bspd), g_boot_pct);
            gtk_widget_set_size_request(w_spin_bspd, 55, -1);
            g_signal_connect(w_spin_bspd, "value-changed", G_CALLBACK(cb_bootpct), NULL);
            gtk_box_pack_start(GTK_BOX(row), w_chk_bootsm, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), w_spin_bsec, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), lbl("秒", "stat"), FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), lbl("起转速度:", "stat"), FALSE, FALSE, 6);
            gtk_box_pack_start(GTK_BOX(row), w_spin_bspd, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(row), lbl("%", "stat"), FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(R), row, FALSE, FALSE, 0);
        }

        gtk_box_pack_start(GTK_BOX(main_row), R, TRUE, TRUE, 0);
    }

    gtk_widget_show_all(win);
}

int main(int argc, char **argv)
{
    normalize_gtk_environment();
    gtk_init(&argc, &argv);
    load_config();
    build_window();
    refresh_fan_status();
    poll_all(NULL);
    g_timeout_add(REFRESH_MS, poll_all, NULL);
    gtk_main();
    return 0;
}
