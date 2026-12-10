/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * drm_master_probe - L5b board diagnostic (docs/VIM1S.md): open a DRM node and
 * try DRM_IOCTL_SET_MASTER with raw ioctls (no libdrm), printing the result.
 * Proved that the dev image's kiosk Wayland compositor (vim1s-session ->
 * vim1s-compositor) permanently holds DRM master on card1: SET_MASTER returns
 * -EBUSY while it runs and succeeds with it paused, which is the real root
 * cause of every "Could not queue pageflip: -13"/CRTC warning on earlier
 * kmsdrm measurement runs (not the ssh/no-VT session model).
 *
 * Build (static aarch64 cross, run on the board):
 *   aarch64-linux-gnu-gcc -O2 -Wall -static -o drm_master_probe drm_master_probe.c
 * Usage:
 *   ./drm_master_probe /dev/dri/card1          try SET_MASTER, release, exit
 *   ./drm_master_probe /dev/dri/card1 5        hold master for 5 s first
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* from <drm.h>: DRM_IOCTL_SET_MASTER = _IO('d', 0x1e), UNSET_MASTER = 0x1f */
#define DRM_IOCTL_SET_MASTER   _IO(0x64, 0x1e)
#define DRM_IOCTL_UNSET_MASTER _IO(0x64, 0x1f)

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <drm-node> [keep_secs]\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        perror("open");
        return 1;
    }
    errno = 0;
    int r = ioctl(fd, DRM_IOCTL_SET_MASTER);
    printf("SET_MASTER %s rc=%d errno=%d (%s) pid=%d\n",
           argv[1], r, errno, strerror(errno), getpid());
    if (r == 0 && argc > 2) {
        int s = atoi(argv[2]);
        printf("holding master for %ds ...\n", s);
        sleep(s);
        ioctl(fd, DRM_IOCTL_UNSET_MASTER);
        printf("master released\n");
    }
    close(fd);
    return r == 0 ? 0 : 3;
}
