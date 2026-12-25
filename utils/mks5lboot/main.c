/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2015 by Cástor Muñoz
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/stat.h>

#include "mks5lboot.h"

/* Win32 compatibility */
#ifndef O_BINARY
#define O_BINARY 0
#endif

#ifdef WIN32
#include <windows.h>
#define sleep_ms(ms) Sleep(ms)
#else
#include <time.h>
static void sleep_ms(unsigned int ms)
{
   struct timespec req;
   req.tv_sec = ms / 1000;
   req.tv_nsec = (ms % 1000) * 1000000;
   nanosleep(&req, NULL);
}
#endif

#define DEFAULT_LOOP_PERIOD 1  /* seconds */

#define _ERR(format, ...) \
    do { \
        snprintf(errstr, errstrsize, "[ERR] "format, __VA_ARGS__); \
        goto error; \
    } while(0)

static int write_file(char *outfile, unsigned char* buf,
                            int bufsize, char* errstr, int errstrsize)
{
    int fd = open(outfile, O_CREAT|O_TRUNC|O_WRONLY|O_BINARY, 0666);
    if (fd < 0)
        _ERR("Could not open %s for writing", outfile);

    if (write(fd, buf, bufsize) != bufsize)
        _ERR("Could not write file %s", outfile);

    return 1;

error:
    return 0;
}

static unsigned char *read_file(char *infile, int *bufsize,
                                    char* errstr, int errstrsize)
{
    unsigned char *buf;
    int fd;
    struct stat s;

    fd = open(infile, O_RDONLY|O_BINARY);
    if (fd < 0)
        _ERR("Could not open %s for reading", infile);

    if (fstat(fd, &s) < 0)
        _ERR("Checking size of input file %s", infile);

    *bufsize = s.st_size;

    buf = malloc(*bufsize);
    if (buf == NULL)
        _ERR("Could not allocate memory for %s", infile);

    if (read(fd, buf, *bufsize) != *bufsize)
        _ERR("Could not read file %s", infile);

    return buf;

error:
    return NULL;
}

static void usage(void)
{
    fprintf(stderr,
    "Usage:\n"
    "  mks5lboot --bl-inst <bootloader.ipod> [-p <pid>] [--single]\n"
    "            --bl-uninst <platform> [-p <pid>]\n"
    "            --dfuscan [--loop [<sec>]] [-p <pid>]\n"
    "            --dfusend <infile.dfu> [-p <pid>]\n"
    "            --dfureset [--loop [<sec>]] [-p <pid>]\n"
    "            --mkdfu-inst <bootloader.ipod> <outfile.dfu> [--single]\n"
    "            --mkdfu-uninst <platform> <outfile.dfu>\n"
    "            --mkdfu-raw <filename.bin> <outfile.dfu>\n"
    "            --mkdfu-n4g <bootloader.bin> <outfile.img1>\n"
    "            --n5g-restore [<firmware.ipsw>] [--from-step <n>] [-d <dev>]\n"
    "                          [--wtf <file>] [--firmware-dfu <file>]\n"
    "                          [--firmware <file>] [--bootloader <file>]\n"
    "                          [--rockbox-build-dir <dir>]\n"
    "            --n5g-download <dir>\n"
    "\n"
    "Commands:\n"
    "  --bl-inst    Install file <bootloader.ipod> into an iPod device\n"
    "               (same as --mkdfu-inst and --dfusend).\n"
    "  --bl-uninst  Remove a bootloader from an iPod device (same as\n"
    "               --mkdfu-uninst and --dfusend).\n"
    "\n"
    "  --dfuscan    scan for DFU USB devices and outputs the status.\n"
    "  --dfusend    send DFU image <infile.dfu> to the device.\n"
    "  --dfureset   reset DFU USB device bus.\n"
    "\n"
    "  --mkdfu-inst    Build a DFU image containing an installer for\n"
    "                  <bootloader.ipod>, save it as <outfile.dfu>.\n"
    "  --mkdfu-uninst  Build a DFU image containing an uninstaler for\n"
    "                  <platform> devices, save it as <outfile.dfu>.\n"
    "  --mkdfu-raw     Build a DFU image containing raw executable\n"
    "                  code, save it ass <outfile.dfu>. <infile.bin>\n"
    "                  is the code you want to run, it is loaded at\n"
    "                  address 0x%08x and executed.\n"
    "  --mkdfu-n4g     Build a Nano 4G IMG1 from <bootloader.bin>. The\n"
    "                  certificate is the S5L8720 Pwnage chain and the\n"
    "                  entry PC is 0x22000000. Save it as <outfile.img1>.\n"
    "\n"
    "  --n5g-restore   Restore an iPod Nano 5G (Linux, as root) with\n"
    "                  <firmware.ipsw>: the recovery images (WTF and\n"
    "                  the restore firmware) are downloaded from Apple,\n"
    "                  sent to the iPod in DFU mode, then the flash is\n"
    "                  repartitioned, Firmware.MSE and the boot loader\n"
    "                  are written, the data partition is formatted\n"
    "                  FAT32 and the iPod reboots. Everything on the\n"
    "                  iPod is lost. Downloads must match the SHA-256\n"
    "                  of Apple's files. Without <firmware.ipsw>, give\n"
    "                  --firmware and --bootloader.\n"
    "  --n5g-download  Download and check the two Nano 5G recovery\n"
    "                  images only: saves both .ipsw and the .dfu files\n"
    "                  in them to <dir>.\n"
    "\n"
    "  <bootloader.ipod> is the rockbox bootloader that you want to\n"
    "  install (previously scrambled with tools/scramble utility).\n"
    "\n"
    "  <platform> is the name of the platform (type of device) for\n"
    "  which the DFU uninstaller will be built. Currently supported\n"
    "  platform names are:\n"
    "    ipod6g:      iPod Classic 6G\n"
    "    ipodnano3g:  iPod Nano 3G\n"
    "\n"
    "Options:\n"
    "  -p, --pid <pid>   Use a specific <pid> (Product Id) USB device,\n"
    "                    if this option is ommited then it uses the\n"
    "                    first USB DFU device found.\n"
    "  -l, --loop <sec>  Run the command every <sec> seconds, default\n"
    "                    period (<sec> ommited) is %d seconds.\n"
    "  --from-step <n>   --n5g-restore: 1 = the iPod is in DFU mode\n"
    "                    (default), 2 = already in WTF mode, 3 = already\n"
    "                    in disk mode (restore firmware running).\n"
    "  -d, --device <dev>  --n5g-restore: the iPod's disk (/dev/sdX)\n"
    "                    instead of waiting for it.\n"
    "  --wtf <file>      --n5g-restore: use this WTF (x12310000_Recovery\n"
    "                    .ipsw or WTF.x1231.RELEASE.dfu) instead of the\n"
    "                    download; not hash-checked.\n"
    "  --firmware-dfu <file>  --n5g-restore: the same for the restore\n"
    "                    firmware (x12460000_Recovery.ipsw or\n"
    "                    FIRMWARE.x1246.RELEASE.dfu).\n"
    "  --firmware <file>  --n5g-restore: Firmware.MSE (or the .ipsw\n"
    "                    holding it) instead of the one in\n"
    "                    <firmware.ipsw>.\n"
    "  --bootloader <file>  --n5g-restore: N33.bootloader.release.rb3\n"
    "                    (or the .ipsw holding it), likewise.\n"
    "  --rockbox-build-dir <dir>  --n5g-restore: copy the contents of\n"
    "                    <dir> to .rockbox on the iPod after the format.\n"
    "  -S, --single      Be careful using this option. The bootloader\n"
    "                    is installed for single boot, the original\n"
    "                    Apple NOR boot is destroyed (if it exists),\n"
    "                    and only Rockbox can be used.\n"
    , DFU_LOADADDR + BIN_OFFSET
    , DEFAULT_LOOP_PERIOD);

    exit(1);
}

int main(int argc, char* argv[])
{
    char *dfuoutfile = NULL;
    char *dfuinfile = NULL;
    char *dfu_arg = NULL;
    int dfu_type = DFU_NONE;
    int n_cmds = 0;
    int scan = 0;
    int pid = 0;
    int reset = 0;
    int loop = 0;
    int single = 0;
    char *n5g_ipsw = NULL;
    char *n5g_device = NULL;
    int n5g_from_step = 1;
    char *n5g_wtf = NULL;
    char *n5g_fwdfu = NULL;
    char *n5g_dir = NULL;
    char *n5g_mse = NULL;
    char *n5g_bl = NULL;
    char *n5g_rbdir = NULL;
    int n5g = 0;
    char errstr[200];
    unsigned char *dfubuf;
    int dfusize;
    int sent;

    fprintf(stderr,
#if defined(WIN32) && defined(USE_LIBUSBAPI)
    "mks5lboot Version " VERSION " (libusb)\n"
#else
    "mks5lboot Version " VERSION "\n"
#endif
    "This is free software; see the source for copying conditions.  There is NO\n"
    "warranty; not even for MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.\n"
    "\n");
    fflush(stderr);

    while (--argc)
    {
        argv++;
        if (!memcmp(*argv, "--bl", 4)) {
            if      (!strcmp(*argv+4, "-inst"))   dfu_type = DFU_INST;
            else if (!strcmp(*argv+4, "-uninst")) dfu_type = DFU_UNINST;
            else usage();
            if (!--argc) usage();
            dfu_arg = *++argv;
            n_cmds++;
        }
        else if (!memcmp(*argv, "--mkdfu", 7)) {
            if      (!strcmp(*argv+7, "-inst"))   dfu_type = DFU_INST;
            else if (!strcmp(*argv+7, "-uninst")) dfu_type = DFU_UNINST;
            else if (!strcmp(*argv+7, "-raw"))    dfu_type = DFU_RAW;
            else if (!strcmp(*argv+7, "-n4g"))    dfu_type = DFU_N4G;
            else usage();
            if (!--argc) usage();
            dfu_arg = *++argv;
            if (!--argc) usage();
            dfuoutfile = *++argv;
            n_cmds++;
        }
        else if (!strcmp(*argv, "--dfusend")) {
            if (!--argc) usage();
            dfuinfile = *++argv;
            n_cmds++;
        }
        else if (!strcmp(*argv, "--n5g-restore")) {
            n5g = 1;
            /* the optional .ipsw is the next argument if it is not an option */
            if (argc > 1 && argv[1][0] != '-') {
                --argc;
                n5g_ipsw = *++argv;
            }
            n_cmds++;
        }
        else if (!strcmp(*argv, "--firmware")) {
            if (!--argc) usage();
            n5g_mse = *++argv;
        }
        else if (!strcmp(*argv, "--bootloader")) {
            if (!--argc) usage();
            n5g_bl = *++argv;
        }
        else if (!strcmp(*argv, "--rockbox-build-dir")) {
            if (!--argc) usage();
            n5g_rbdir = *++argv;
        }
        else if (!strcmp(*argv, "--n5g-download")) {
            if (!--argc) usage();
            n5g_dir = *++argv;
            n_cmds++;
        }
        else if (!strcmp(*argv, "--wtf")) {
            if (!--argc) usage();
            n5g_wtf = *++argv;
        }
        else if (!strcmp(*argv, "--firmware-dfu")) {
            if (!--argc) usage();
            n5g_fwdfu = *++argv;
        }
        else if (!strcmp(*argv, "--from-step")) {
            if (!--argc) usage();
            if (sscanf(*++argv, "%d", &n5g_from_step) != 1 ||
                    n5g_from_step < 1 || n5g_from_step > 3) usage();
        }
        else if (!strcmp(*argv, "--device") || !strcmp(*argv, "-d")) {
            if (!--argc) usage();
            n5g_device = *++argv;
        }
        else if (!strcmp(*argv, "--dfuscan")) {
            scan = 1;
            n_cmds++;
        }
        else if (!strcmp(*argv, "--dfureset")) {
            scan = 1;
            reset = 1;
            n_cmds++;
        }
        else if (!strcmp(*argv, "--pid") || !strcmp(*argv, "-p")) {
            if (!--argc) usage();
            if (sscanf(*++argv, "%x", &pid) != 1) usage();
        }
        else if (!strcmp(*argv, "--loop") || !strcmp (*argv, "-l")) {
            if (!(argc-1) || *(argv+1)[0] == '-') {
                loop = DEFAULT_LOOP_PERIOD;
            }
            else {
                if ((sscanf(*++argv, "%d", &loop) != 1) || !loop) usage();
                argc--;
            }
        }
        else if (!strcmp(*argv, "--single") || !strcmp(*argv, "-S")) {
            single = 1;
        }
        else if (!strcmp(*argv, "--debug")) {
            ipoddfu_debug(1);
        }
        else
            usage();
    }

    if (n_cmds != 1)
        usage();

    if (n5g) {
        if (n5g_restore(n5g_ipsw, n5g_wtf, n5g_fwdfu, n5g_mse, n5g_bl,
                        n5g_rbdir, n5g_device, n5g_from_step, errstr, sizeof(errstr)))
            exit(0);
        goto error;
    }
    if (n5g_dir) {
        if (n5g_download(n5g_dir, errstr, sizeof(errstr)))
            exit(0);
        goto error;
    }

    if ((dfu_type == DFU_INST) && single)
        dfu_type = DFU_INST_SINGLE;

    if (scan) {
        int cnt = 0;
        while (1) {
            int state, res;
            if (loop) printf("[%d] ", cnt);
            else      printf("[INFO] ");
            printf("DFU %s:\n", reset ? "reset":"scan");
            res = ipoddfu_scan(pid, &state, reset, errstr, sizeof(errstr));
            if (res == 0)
                printf("%s\n", errstr);
            else
                printf("[INFO] DFU device state: %d\n", state);
            if (!loop)
                exit(!res);
            fflush(stdout);
            sleep_ms(loop*1000);
            cnt += loop;
        }
    }

    if (dfuinfile)
        dfubuf = read_file(dfuinfile, &dfusize, errstr, sizeof(errstr));
    else if (dfu_type == DFU_N4G)
        dfubuf = mkdfu_n4g(dfu_arg, &dfusize, errstr, sizeof(errstr));
    else
        dfubuf = mkdfu(dfu_type, dfu_arg, &dfusize, errstr, sizeof(errstr));

    if (!dfubuf)
        goto error;

    if (dfuoutfile) {
        if (write_file(dfuoutfile, dfubuf, dfusize, errstr, sizeof(errstr))) {
            printf("[INFO] Created file %s (%d bytes)\n", dfuoutfile, dfusize);
            exit(0);
        }
    }
    else {
        if (dfusize >= 4 && !memcmp(dfubuf, IMG1_IDENT, 4))
            sent = ipoddfu_send_n4g(pid, dfubuf, dfusize,
                                    errstr, sizeof(errstr));
        else
            sent = ipoddfu_send(pid, dfubuf, dfusize,
                                errstr, sizeof(errstr));

        if (sent) {
            printf("[INFO] DFU image sent successfully (%d bytes)\n", dfusize);
            exit(0);
        }
    }

error:
    printf("%s\n", errstr);
    exit(1);
}
