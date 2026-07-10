#include <errno.h>
#include <fcntl.h>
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

static int read_u32(int fd, unsigned long req, const char *name, uint32_t *out)
{
	int rc = ioctl(fd, req, out);
	if (rc < 0) {
		fprintf(stderr, "%s: ioctl failed: %s\n", name, strerror(errno));
		return -1;
	}
	return 0;
}

static int write_u32(int fd, unsigned long req, const char *name, uint32_t value)
{
	int rc = ioctl(fd, req, &value);
	if (rc < 0) {
		fprintf(stderr, "%s: ioctl failed: %s\n", name, strerror(errno));
		return -1;
	}
	return 0;
}

static uint32_t fan_pwm_from_info(uint32_t faninfo)
{
	return faninfo & 0xffu;
}

static uint32_t percent_to_pwm(unsigned percent)
{
	if (percent > 100)
		percent = 100;
	return (percent * 255u + 50u) / 100u;
}

static unsigned pwm_to_percent(uint32_t pwm)
{
	if (pwm > 255)
		pwm = 255;
	return (unsigned)((pwm * 100u + 127u) / 255u);
}

static void write_vitals_value(const char *path, unsigned percent)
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

static void write_vitals_status_from_pwm(const uint32_t pwm[3])
{
	if (mkdir(VITALS_DIR, 0755) != 0 && errno != EEXIST)
		return;
	chmod(VITALS_DIR, 0755);
	write_vitals_value(VITALS_CPU_PATH, pwm_to_percent(pwm[0]));
	write_vitals_value(VITALS_GPU_PATH, pwm_to_percent(pwm[1]));
}

static int read_fan_pwms(int fd, uint32_t pwm[3])
{
	uint32_t faninfo[3] = {0, 0, 0};

	if (read_u32(fd, R_CL_FANINFO1, "R_CL_FANINFO1", &faninfo[0]) != 0)
		return -1;
	if (read_u32(fd, R_CL_FANINFO2, "R_CL_FANINFO2", &faninfo[1]) != 0)
		return -1;
	if (read_u32(fd, R_CL_FANINFO3, "R_CL_FANINFO3", &faninfo[2]) != 0)
		return -1;

	for (int i = 0; i < 3; i++)
		pwm[i] = fan_pwm_from_info(faninfo[i]);
	write_vitals_status_from_pwm(pwm);

	return 0;
}

static int set_pwms(int fd, const uint32_t pwm[3])
{
	uint32_t packed = (pwm[0] & 0xffu) | ((pwm[1] & 0xffu) << 8) |
			  ((pwm[2] & 0xffu) << 16);

	if (write_u32(fd, W_CL_FANSPEED, "W_CL_FANSPEED", packed) != 0)
		return -1;

	printf("pwm1=%u (%u%%) pwm2=%u (%u%%) pwm3=%u (%u%%) packed=0x%06x\n",
	       pwm[0], pwm_to_percent(pwm[0]), pwm[1], pwm_to_percent(pwm[1]),
	       pwm[2], pwm_to_percent(pwm[2]), packed);
	write_vitals_status_from_pwm(pwm);
	return 0;
}

static void usage(const char *argv0)
{
	fprintf(stderr,
		"Usage:\n"
		"  %s status\n"
		"  %s both <percent>      # set fan1 and fan2 together\n"
		"  %s manual <percent>    # alias for both\n"
		"  %s fan1 <percent>      # set only fan1, keep fan2 current\n"
		"  %s fan2 <percent>      # set only fan2, keep fan1 current\n"
		"  %s stop                # set fan1 and fan2 to 0\n"
		"  %s auto [arg]          # restore EC/BIOS automatic fan control\n",
		argv0, argv0, argv0, argv0, argv0, argv0, argv0);
}

int main(int argc, char **argv)
{
	int fd;
	char ifname[64] = {0};
	uint32_t value = 0;
	uint32_t fan1 = 0, fan2 = 0, fan3 = 0;

	if (argc < 2) {
		usage(argv[0]);
		return 2;
	}

	fd = open("/dev/tuxedo_io", O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "open /dev/tuxedo_io failed: %s\n", strerror(errno));
		return 1;
	}

	if (strcmp(argv[1], "status") == 0) {
		uint32_t pwms[3] = {0, 0, 0};

		if (read_u32(fd, R_HWCHECK_CL, "R_HWCHECK_CL", &value) == 0)
			printf("clevo_hwcheck=%u\n", value);
		if (ioctl(fd, R_CL_HW_IF_STR, ifname) == 0)
			printf("clevo_interface=%s\n", ifname[0] ? ifname : "(none)");
		else
			fprintf(stderr, "R_CL_HW_IF_STR: ioctl failed: %s\n", strerror(errno));
		if (read_u32(fd, R_CL_FANINFO1, "R_CL_FANINFO1", &fan1) == 0) {
			pwms[0] = fan_pwm_from_info(fan1);
			printf("faninfo1=0x%08x (%u) pwm=%u percent=%u%%\n",
			       fan1, fan1, fan_pwm_from_info(fan1),
			       pwm_to_percent(fan_pwm_from_info(fan1)));
		}
		if (read_u32(fd, R_CL_FANINFO2, "R_CL_FANINFO2", &fan2) == 0) {
			pwms[1] = fan_pwm_from_info(fan2);
			printf("faninfo2=0x%08x (%u) pwm=%u percent=%u%%\n",
			       fan2, fan2, fan_pwm_from_info(fan2),
			       pwm_to_percent(fan_pwm_from_info(fan2)));
		}
		if (read_u32(fd, R_CL_FANINFO3, "R_CL_FANINFO3", &fan3) == 0) {
			pwms[2] = fan_pwm_from_info(fan3);
			printf("faninfo3=0x%08x (%u) pwm=%u percent=%u%%\n",
			       fan3, fan3, fan_pwm_from_info(fan3),
			       pwm_to_percent(fan_pwm_from_info(fan3)));
		}
		write_vitals_status_from_pwm(pwms);
		close(fd);
		return 0;
	}

	if (strcmp(argv[1], "manual") == 0 || strcmp(argv[1], "both") == 0) {
		char *end = NULL;
		unsigned long percent;
		uint32_t pwm;
		uint32_t pwms[3] = {0, 0, 0};

		if (argc != 3) {
			usage(argv[0]);
			close(fd);
			return 2;
		}
		percent = strtoul(argv[2], &end, 10);
		if (!end || *end || percent > 100) {
			fprintf(stderr, "percent must be an integer from 0 to 100\n");
			close(fd);
			return 2;
		}

		pwm = percent_to_pwm((unsigned)percent);
		pwms[0] = pwm;
		pwms[1] = pwm;
		pwms[2] = 0;
		if (set_pwms(fd, pwms) != 0) {
			close(fd);
			return 1;
		}
		close(fd);
		return 0;
	}

	if (strcmp(argv[1], "fan1") == 0 || strcmp(argv[1], "fan2") == 0) {
		char *end = NULL;
		unsigned long percent;
		uint32_t pwms[3] = {0, 0, 0};
		int index = strcmp(argv[1], "fan2") == 0 ? 1 : 0;

		if (argc != 3) {
			usage(argv[0]);
			close(fd);
			return 2;
		}
		percent = strtoul(argv[2], &end, 10);
		if (!end || *end || percent > 100) {
			fprintf(stderr, "percent must be an integer from 0 to 100\n");
			close(fd);
			return 2;
		}
		if (read_fan_pwms(fd, pwms) != 0) {
			close(fd);
			return 1;
		}
		pwms[index] = percent_to_pwm((unsigned)percent);
		if (set_pwms(fd, pwms) != 0) {
			close(fd);
			return 1;
		}
		close(fd);
		return 0;
	}

	if (strcmp(argv[1], "stop") == 0) {
		uint32_t pwms[3] = {0, 0, 0};

		if (argc != 2) {
			usage(argv[0]);
			close(fd);
			return 2;
		}
		if (set_pwms(fd, pwms) != 0) {
			close(fd);
			return 1;
		}
		close(fd);
		return 0;
	}

	if (strcmp(argv[1], "auto") == 0) {
		uint32_t arg = 0;

		if (argc > 3) {
			usage(argv[0]);
			close(fd);
			return 2;
		}
		if (argc == 3) {
			char *end = NULL;
			unsigned long parsed = strtoul(argv[2], &end, 0);
			if (!end || *end || parsed > UINT32_MAX) {
				fprintf(stderr, "auto arg must fit in uint32\n");
				close(fd);
				return 2;
			}
			arg = (uint32_t)parsed;
		}
		if (write_u32(fd, W_CL_FANAUTO, "W_CL_FANAUTO", arg) != 0) {
			close(fd);
			return 1;
		}
		printf("auto=1 arg=0x%08x\n", arg);
		close(fd);
		return 0;
	}

	usage(argv[0]);
	close(fd);
	return 2;
}
