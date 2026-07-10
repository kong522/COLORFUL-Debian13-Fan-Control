/*
 * skyfd-fan-vitalsd.c - export Skyfd fan percentages for GNOME Vitals.
 *
 * This helper reads tuxedo_io/Clevo fan info and writes percentage values to:
 *   /run/skyfd-fan-vitals/cpu_fan
 *   /run/skyfd-fan-vitals/gpu_fan
 *
 * It does not set fan speeds.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tuxedo-drivers-4.22.2-colorful/tuxedo_io/tuxedo_io_ioctl.h"

#define VITALS_DIR "/run/skyfd-fan-vitals"
#define VITALS_CPU_PATH VITALS_DIR "/cpu_fan"
#define VITALS_GPU_PATH VITALS_DIR "/gpu_fan"

static volatile sig_atomic_t g_running = 1;

static void on_signal(int sig)
{
    (void)sig;
    g_running = 0;
}

static unsigned pwm_to_percent(uint32_t pwm)
{
    if (pwm > 255)
        pwm = 255;
    return (unsigned)((pwm * 100u + 127u) / 255u);
}

static uint32_t fan_pwm_from_info(uint32_t faninfo)
{
    return faninfo & 0xffu;
}

static void write_value(const char *path, unsigned percent)
{
    char tmp[160];
    FILE *f;

    if (percent > 100)
        percent = 100;

    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    f = fopen(tmp, "w");
    if (!f)
        return;

    fprintf(f, "%.4f\n", (double)percent / 100.0);
    fclose(f);
    chmod(tmp, 0644);
    rename(tmp, path);
    chmod(path, 0644);
}

static void clear_values(void)
{
    unlink(VITALS_CPU_PATH);
    unlink(VITALS_GPU_PATH);
}

static int ensure_output_dir(void)
{
    if (mkdir(VITALS_DIR, 0755) != 0 && errno != EEXIST)
        return -1;
    chmod(VITALS_DIR, 0755);
    return 0;
}

int main(int argc, char **argv)
{
    int interval_ms = 1000;
    int fd;

    if (argc > 2) {
        fprintf(stderr, "Usage: %s [interval-ms]\n", argv[0]);
        return 2;
    }
    if (argc == 2) {
        interval_ms = atoi(argv[1]);
        if (interval_ms < 200)
            interval_ms = 200;
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    if (ensure_output_dir() != 0) {
        fprintf(stderr, "create %s failed: %s\n", VITALS_DIR, strerror(errno));
        return 1;
    }

    fd = open("/dev/tuxedo_io", O_RDWR);
    if (fd < 0) {
        clear_values();
        fprintf(stderr, "open /dev/tuxedo_io failed: %s\n", strerror(errno));
        return 1;
    }

    while (g_running) {
        uint32_t fan1 = 0, fan2 = 0;

        if (ioctl(fd, R_CL_FANINFO1, &fan1) == 0 &&
            ioctl(fd, R_CL_FANINFO2, &fan2) == 0) {
            write_value(VITALS_CPU_PATH, pwm_to_percent(fan_pwm_from_info(fan1)));
            write_value(VITALS_GPU_PATH, pwm_to_percent(fan_pwm_from_info(fan2)));
        } else {
            clear_values();
        }

        usleep((useconds_t)interval_ms * 1000u);
    }

    close(fd);
    clear_values();
    return 0;
}
