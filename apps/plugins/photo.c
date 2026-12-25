/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Photo, video and audio capture for targets with HAVE_CAMERA.
 * Copyright (C) 2026 Viktor Krapivin
 * SELECT captures/stops, MENU opens options; original BMP output retained.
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
#include "plugin.h"
#include "lib/helper.h"
#include "lib/configfile.h"
#include "lib/camera_record.h"
#include "lib/media_clock.h"
#include "lib/camera_photo.h"
#include "lib/pixel_rotate.h"

#ifdef HAVE_CAMERA

#define PHOTO_DIR       "/DCIM"
#define PHOTO_PREFIX    PHOTO_DIR "/IMG_"
#define PHOTO_FIRST     1
#define PHOTO_LAST      9999

/* Fit the 4:3 sensor image in landscape, then rotate it clockwise into
 * the portrait LCD. The full image is visible, without stretching. */
#define VIEW_W  MIN(LCD_HEIGHT, LCD_WIDTH * 4 / 3)
#define VIEW_H  (VIEW_W * 3 / 4)
#define VIEW_X  ((LCD_WIDTH - VIEW_H) / 2)
#define VIEW_Y  ((LCD_HEIGHT - VIEW_W) / 2)
#define BTN_SHOOT   BUTTON_SELECT
#define BTN_MENU    BUTTON_MENU
#define BTN_QUIT    BUTTON_PLAY

static fb_data view[VIEW_W * VIEW_H];
static fb_data rotated[VIEW_W * VIEW_H];
enum { MODE_PHOTO, MODE_VIDEO, MODE_AUDIO };
static int capture_mode;
static bool record_audio = true;
static bool hardware_video = true;
static int photo_format;
static int jpeg_quality = 90;
static char *format_names[] = { "BMP", "PNG", "JPEG" };
static const char *extensions[] = { "BMP", "PNG", "JPG" };
static int mic_input; /* camera/voice capture defaults to the built-in mic */
static char *mic_names[] = { "Built-in microphone", "Headset microphone" };
static char *mode_names[] = { "Photo", "Video", "Audio recorder" };
static const struct configdata settings[] = {
    { TYPE_ENUM, 0, 3, { .int_p = &photo_format }, "photo format", format_names },
    { TYPE_INT, 10, 100, { .int_p = &jpeg_quality }, "jpeg quality", NULL },
    { TYPE_ENUM, 0, 3, { .int_p = &capture_mode }, "mode", mode_names },
    { TYPE_BOOL, 0, 1, { .bool_p = &hardware_video }, "hardware video", NULL },
    { TYPE_BOOL, 0, 1, { .bool_p = &record_audio }, "video audio", NULL },
    { TYPE_ENUM, 0, 2, { .int_p = &mic_input }, "microphone", mic_names },
};
static const struct camera_api *cam;

/* PNG's Huffman builder and JPEG's DCT need more stack than a menu callback
 * can reliably borrow from the main thread. Keep encoding off that stack. */
static long photo_stack[16384 / sizeof(long)] CACHEALIGN_ATTR;
static struct {
    int fd, result;
    const struct camera_frame *frame;
    void *memory;
    size_t bytes;
} photo_job;

static void photo_encode_thread(void)
{
    photo_job.result = camera_photo_save(photo_job.fd, photo_job.frame,
                       photo_format, jpeg_quality, photo_job.memory, photo_job.bytes);
}

/* ---- Still image files ------------------------------------------------ */
static int save_photo(const struct camera_frame *f, char *name, size_t size,
                       void *memory, size_t bytes)
{
    if (!rb->dir_exists(PHOTO_DIR) && rb->mkdir(PHOTO_DIR) < 0) return -1;
    int fd = -1;
    for (int n = PHOTO_FIRST; n <= PHOTO_LAST; n++) {
        rb->snprintf(name, size, PHOTO_PREFIX "%04d.%s", n, extensions[photo_format]);
        fd = rb->open(name, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd >= 0) break;
        if (!rb->file_exists(name)) return -1;
    }
    if (fd < 0) return -1;
    photo_job.fd = fd; photo_job.frame = f;
    photo_job.memory = memory; photo_job.bytes = bytes; photo_job.result = -1;
    unsigned thread = rb->create_thread(photo_encode_thread, photo_stack,
                      sizeof(photo_stack), 0, "photo save"
                      IF_PRIO(, PRIORITY_USER_INTERFACE) IF_COP(, CPU));
    if (thread) rb->thread_wait(thread);
    int rc = photo_job.result;
    if (rb->close(fd) < 0) rc = -1;
    if (rc) rb->remove(name); /* no incomplete image in the gallery */
    return rc;
}

/* ---- UI ---------------------------------------------------------------- */
static void draw_view(void)
{
    pixel_rotate16(rotated, view, VIEW_W, VIEW_H, 90);
    rb->lcd_bitmap(rotated, VIEW_X, VIEW_Y, VIEW_H, VIEW_W);
}

static void draw_status(const char *line1, const char *line2)
{
    int font_h;
    rb->lcd_getstringsize("M", NULL, &font_h);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_set_background(LCD_BLACK);
    rb->lcd_putsxy(0, 0, line1);
    rb->lcd_putsxy(0, font_h, line2);
}

/* Return the normal plugin status, or 100 to resume the viewfinder. */
static int photo_menu(void)
{
    int selected = 0;
    MENUITEM_STRINGLIST(menu, "Photo", NULL,
                       "Return", "Capture mode", "Record video audio", "Microphone input", "Photo format", "JPEG quality", "Hardware H.264 video", "Quit");
    for (;;) {
        switch (rb->do_menu(&menu, &selected, NULL, false)) {
        case 0: return 100;
        case 1:
        {
            static const struct opt_items modes[] = {
                { "Photo", -1 }, { "Video", -1 }, { "Audio recorder", -1 }
            };
            if (rb->set_option("Capture mode", &capture_mode, RB_INT,
                               modes, ARRAYLEN(modes), NULL))
                return PLUGIN_USB_CONNECTED;
            break;
        }
        case 2:
            if (rb->set_bool("Record video audio", &record_audio))
                return PLUGIN_USB_CONNECTED;
            break;
        case 3:
        {
            static const struct opt_items microphones[] = {
                { "Built-in microphone", -1 }, { "Headset microphone", -1 }
            };
            if (rb->set_option("Microphone input", &mic_input, RB_INT,
                               microphones, ARRAYLEN(microphones), NULL))
                return PLUGIN_USB_CONNECTED;
            break;
        }
        case 4:
        {
            static const struct opt_items formats[] = {
                { "BMP", -1 }, { "PNG", -1 }, { "JPEG", -1 }
            };
            if (rb->set_option("Photo format", &photo_format, RB_INT,
                               formats, ARRAYLEN(formats), NULL))
                return PLUGIN_USB_CONNECTED;
            break;
        }
        case 5:
            if (rb->set_int("JPEG quality", "%", UNIT_INT, &jpeg_quality,
                            NULL, 10, 10, 100, NULL))
                return PLUGIN_USB_CONNECTED;
            break;
        case 6:
            if (rb->set_bool("Hardware H.264 video", &hardware_video))
                return PLUGIN_USB_CONNECTED;
            break;
        case 7: return PLUGIN_OK;
        case MENU_ATTACHED_USB: return PLUGIN_USB_CONNECTED;
        default: return 100;
        }
    }
}

static int start_camera(void *buf, size_t bytes)
{
    if (capture_mode == MODE_AUDIO) return CAMERA_OK;
    int rc = cam->open(buf, bytes);
    if (rc == CAMERA_OK) {
        rc = cam->start();
        if (rc != CAMERA_OK) cam->close();
    }
    return rc;
}

static void finish_recording(const char *path, int cause)
{
    int rc = camera_record_close();
    int error = rc < 0 ? rc : cause;
    if (error <= CAMERA_RECORD_ENCODER_ERROR_BASE)
        rb->splashf(HZ * 2, "Video encoder failed (%d). Check saved clip.",
                    error - CAMERA_RECORD_ENCODER_ERROR_BASE);
    else if (error == CAMERA_ERR_TIMEOUT)
        rb->splash(HZ * 2, "Camera signal timed out. Check saved clip.");
    else if (error == -2)
        rb->splash(HZ * 2, "Audio buffer overflow. Clip saved.");
    else if (error == -3)
        rb->splash(HZ * 2, "Storage cannot keep up. Clip saved.");
    else if (error < 0)
        rb->splashf(HZ * 2, "Recording write failed (%d). Check saved file.", error);
    else if (cause > 0 || rc > 0)
        rb->splash(HZ * 2, "Clip size limit reached");
    else
        rb->splashf(HZ, "Saved %s", path);
    rb->lcd_clear_display();
}

enum plugin_status plugin_start(const void *parameter)
{
    (void)parameter;
    char text[64], name[MAX_PATH] = "";
    struct camera_frame frame;
    int shots = 0, rc;
    unsigned fps_frames = 0, fps = 0;
    uint32_t fps_us;
    uint32_t last_frame_us;
    uint32_t preview_us;
    size_t bufsize;

    cam = rb->camera;
    capture_mode = MODE_PHOTO;
    record_audio = true;
    hardware_video = true;
    mic_input = 0;
    photo_format = CAMERA_PHOTO_BMP;
    jpeg_quality = 90;
    configfile_load("photo.cfg", settings, ARRAYLEN(settings), 1);
    rb->lcd_clear_display();
    rb->lcd_update();
    rb->lcd_setfont(FONT_SYSFIXED);

    uint8_t *buf = rb->plugin_get_audio_buffer(&bufsize);
    size_t camera_bytes = ALIGN_UP(cam->buffer_size(0, 0), CACHEALIGN_SIZE);
    size_t record_bytes = MAX(camera_record_buffer_size(), camera_photo_buffer_size());
    if (!buf || bufsize < camera_bytes + record_bytes) {
        rb->splash(HZ * 2, "Not enough memory for capture");
        return PLUGIN_ERROR;
    }
    void *record_buf = buf + camera_bytes;
    rc = start_camera(buf, camera_bytes);
    if (rc != CAMERA_OK) {
        rb->splashf(HZ * 2, "Camera start failed (%d)", rc);
        return PLUGIN_ERROR;
    }
    bool camera_opened = capture_mode != MODE_AUDIO;
    const struct camera_info *info = cam->get_info();
    rb->cpu_boost(true);
    backlight_ignore_timeout();
    rb->backlight_on();
    fps_us = media_clock_now();
    last_frame_us = preview_us = fps_us;
    rb->splash(HZ, "SELECT: capture/stop  MENU: options  PLAY: exit");
    rb->lcd_clear_display();
    rb->lcd_update();

    enum plugin_status status = PLUGIN_OK;
    for (;;) {
        if (camera_opened) rc = cam->wait_frame(&frame, MAX(1, HZ / 10));
        else { rb->sleep(1); rc = CAMERA_ERR_STATE; }
        /* Preview/stills should show the newest queued image after a menu
         * or save. During recording every queued frame belongs to the clip. */
        if (!camera_record_active()) {
            for (unsigned n=0; rc==CAMERA_OK && info->frames!=frame.sequence && n<8; n++) {
                cam->release_frame();
                rc=cam->wait_frame(&frame,0);
            }
        }
        uint32_t now = media_clock_now();
        bool redraw = (int32_t)(now-preview_us)>=0;
        /* Catch up capture before spending CPU on a display update. */
        if (camera_record_active() && rc==CAMERA_OK && info->frames-frame.sequence>1)
            redraw=false;
        if (rc == CAMERA_OK) last_frame_us = now;
        if (camera_record_active()) {
            /* Evaluate missing capture before encoding/writer scheduling can
             * advance the clock. A successfully acquired frame is evidence
             * of signal, even when processing that frame takes a long time. */
            int err = capture_mode == MODE_VIDEO && rc != CAMERA_OK &&
                      (uint32_t)(now-last_frame_us)>3000000
                      ? CAMERA_ERR_TIMEOUT : 0;
            if (!err) err = camera_record_poll();
            if (!err && capture_mode == MODE_VIDEO && rc == CAMERA_OK)
                err = camera_record_frame(&frame);
            if (err) finish_recording(name, err);
        }
        /* Recording drains PCM and queues the NV12 image before the more
         * expensive preview conversion. Display work has its own cadence. */
        if (redraw) {
            preview_us = media_clock_now() + 100000;
            if (rc == CAMERA_OK) {
                cam->frame_to_rgb565(&frame, view, VIEW_W, VIEW_H, VIEW_W);
                draw_view(); fps_frames++;
            } else if (!camera_opened) rb->lcd_clear_display();
        }
        if (rc == CAMERA_OK && capture_mode != MODE_PHOTO)
            cam->release_frame();
        now = media_clock_now();
        if ((uint32_t)(now-fps_us)>1000000) {
            fps = (uint64_t)fps_frames * 1000000 / (uint32_t)(now-fps_us);
            fps_frames = 0; fps_us = now;
        }
        if (redraw && camera_record_active()) {
            unsigned seconds = camera_record_seconds();
            rb->snprintf(text, sizeof(text), "REC %02u:%02u%s", seconds / 60, seconds % 60,
                         capture_mode == MODE_VIDEO && !record_audio ? "  Silent" : "");
            /* Recording state is ordinary UI, not diagnostic text. */
            rb->lcd_putsxy(0, LCD_HEIGHT - 10, text);
        } else if (redraw && capture_mode == MODE_AUDIO)
            draw_status("Audio recorder", "SELECT to record");
        else if (redraw && capture_mode == MODE_VIDEO)
            rb->lcd_putsxy(0, LCD_HEIGHT - 10, record_audio ? "Video + audio" : "Silent video");
        if (redraw && (rc == CAMERA_OK || capture_mode != MODE_PHOTO))
            rb->lcd_update();

        int button = rb->button_get(false);
        if (button == BTN_SHOOT) {
            if (camera_record_active()) finish_recording(name, 0);
            else if (capture_mode != MODE_PHOTO) {
                camera_record_set_hardware(hardware_video);
                if (capture_mode == MODE_VIDEO && rc != CAMERA_OK)
                    rb->splash(HZ, "Waiting for camera signal");
                else { int record_rc=camera_record_open(record_buf, record_bytes,
                            capture_mode == MODE_VIDEO,
                            capture_mode == MODE_AUDIO || record_audio,
                            mic_input == 0,
                            name, sizeof(name));
                    if (record_rc == CAMERA_ERR_FIRMWARE)
                        rb->splash(HZ * 3, "Missing/invalid nano5g-venc.bin in codecs");
                    else if (record_rc)
                        rb->splashf(HZ * 2, "Could not start recording (%d)",record_rc);
                    else if (camera_opened) {
                        /* Encoder startup may take several capture intervals.
                         * Do not put pre-recording preview frames in the clip. */
                        for (unsigned n=0; n<8 && cam->wait_frame(&frame,0)==CAMERA_OK; n++)
                            cam->release_frame();
                        last_frame_us=media_clock_now();
                    }
                }
            } else if (rc == CAMERA_OK) {
                rb->splash(0, "Saving...");
                int src = save_photo(&frame, name, sizeof(name), record_buf, record_bytes);
                cam->release_frame();
                rc = CAMERA_ERR_STATE;
                if (src == 0) {
                    shots++;
                    rb->splashf(HZ, "Saved %s", name);
                } else rb->splashf(HZ * 2, "Save failed (%d)", src);
                rb->lcd_clear_display();
            } else rb->splash(HZ / 2, "No frame to save");
        } else if (button == BTN_MENU) {
            if (rc == CAMERA_OK) cam->release_frame();
            if (camera_record_active()) finish_recording(name, 0);
            if (camera_opened) cam->close();
            camera_opened = false;
            int choice = photo_menu();
            configfile_save("photo.cfg", settings, ARRAYLEN(settings), 1);
            if (choice != 100) { status = choice; break; }
            rc = start_camera(buf, camera_bytes);
            if (rc != CAMERA_OK) {
                rb->splashf(HZ * 2, "Could not restart camera (%d)", rc);
                status = PLUGIN_ERROR; break;
            }
            camera_opened = capture_mode != MODE_AUDIO;
            rc = CAMERA_ERR_STATE; /* no frame is held after restart */
            fps_frames = fps = 0; fps_us = media_clock_now();
            last_frame_us = preview_us = fps_us;
            rb->lcd_clear_display(); rb->lcd_update();
        } else if (button == BTN_QUIT || button == SYS_POWEROFF || button == SYS_USB_CONNECTED) {
            if (button == SYS_USB_CONNECTED) status = PLUGIN_USB_CONNECTED;
            else if (button == SYS_POWEROFF) status = PLUGIN_POWEROFF;
            break;
        }
        if (rc == CAMERA_OK) cam->release_frame();
    }
    if (camera_opened) { cam->release_frame(); cam->close(); }
    if (camera_record_active()) {
        if (status == PLUGIN_OK) finish_recording(name, 0);
        else camera_record_close(); /* finalize before handing USB/power to core */
    }
    configfile_save("photo.cfg", settings, ARRAYLEN(settings), 1);
    rb->cpu_boost(false);
    backlight_use_settings();
    if (status == PLUGIN_USB_CONNECTED)
        return rb->default_event_handler(SYS_USB_CONNECTED) == SYS_USB_CONNECTED
               ? PLUGIN_USB_CONNECTED : PLUGIN_OK;
    if (status == PLUGIN_POWEROFF)
        rb->default_event_handler(SYS_POWEROFF);
    return status;
}

#endif /* HAVE_CAMERA */
