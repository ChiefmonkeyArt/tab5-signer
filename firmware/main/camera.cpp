// Camera QR scanning on the Tab5 (MIPI-CSI sensor through esp_video / V4L2).
// Based on the capture loop in M5Stack's Tab5 firmware (MIT).
#include "camera.h"

#include <bsp/m5stack_tab5.h>
#include <driver/ppa.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_video_device.h>
#include <esp_video_init.h>
#include <esp_video_isp_ioctl.h>
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>

#include "t5/qr.h"

namespace t5 {

static const char* TAG = "camera";
static constexpr int kBufs = 2;
static constexpr int kPrevW = 640, kPrevH = 360;  // scaled frame size (half of 1280x720)
// The sensor is mounted for landscape; the UI is portrait, so the preview is
// turned a quarter and shown kPrevH wide by kPrevW tall.
static constexpr ppa_srm_rotation_angle_t kPrevRotation = PPA_SRM_ROTATION_ANGLE_270;

static int fd = -1;
static uint32_t cam_w = 0, cam_h = 0;
static uint8_t* bufs[kBufs];
static std::atomic<bool> running{false};
static std::atomic<bool> task_alive{false};
static lv_obj_t* canvas = nullptr;
static lv_obj_t* hint = nullptr;   // live feedback under the preview
static lv_obj_t* frame_box = nullptr;
static uint16_t* preview = nullptr;  // RGB565, kPrevW x kPrevH, shown on the canvas
static std::function<void(const std::string&)> on_code_cb;

static bool set_isp_ctrl(int isp, uint32_t id, void* data, size_t size) {
    v4l2_ext_control c = {};
    c.id = id;
    c.size = size;
    c.p_u8 = static_cast<uint8_t*>(data);
    v4l2_ext_controls cs = {};
    cs.ctrl_class = V4L2_CTRL_CLASS_USER;
    cs.count = 1;
    cs.controls = &c;
    return ioctl(isp, VIDIOC_S_EXT_CTRLS, &cs) == 0;
}

// The vendored camera stack has no tuning file for the SC202CS, so its
// adaptive denoise and sharpen steps run untuned and leave the picture soft.
// Fixed settings from Espressif's SC202CS tuning (lowest gain step) instead:
// light denoise, real sharpening. Dense QR codes need crisp module edges.
static void tune_isp() {
    int isp = open(ESP_VIDEO_ISP1_DEVICE_NAME, O_RDWR);
    if (isp < 0) {
        ESP_LOGW(TAG, "no ISP device to tune");
        return;
    }
    esp_video_isp_bf_t bf = {};
    bf.enable = true;
    bf.level = 3;
    const uint8_t bfm[9] = {2, 4, 2, 4, 5, 4, 2, 4, 2};
    for (int i = 0; i < 9; i++) bf.matrix[i / 3][i % 3] = bfm[i];
    esp_video_isp_sharpen_t sh = {};
    sh.enable = true;
    sh.h_thresh = 16;
    sh.l_thresh = 5;
    sh.h_coeff = 1.625f;
    sh.m_coeff = 1.525f;
    const uint8_t shm[9] = {1, 2, 1, 2, 1, 2, 1, 2, 1};
    for (int i = 0; i < 9; i++) sh.matrix[i / 3][i % 3] = shm[i];
    bool ok_bf = set_isp_ctrl(isp, V4L2_CID_USER_ESP_ISP_BF, &bf, sizeof bf);
    bool ok_sh = set_isp_ctrl(isp, V4L2_CID_USER_ESP_ISP_SHARPEN, &sh, sizeof sh);
    ESP_LOGI(TAG, "ISP tuned: denoise %s, sharpen %s", ok_bf ? "light" : "FAILED", ok_sh ? "on" : "FAILED");
    close(isp);
}

static bool open_camera() {
    if (fd >= 0) return true;
    static esp_video_init_csi_config_t csi = {};
    csi.sccb_config.init_sccb = false;
    csi.sccb_config.i2c_handle = bsp_i2c_get_handle();
    csi.sccb_config.freq = 400000;
    csi.reset_pin = -1;
    csi.pwdn_pin = -1;
    // Only auto white balance and exposure: the adaptive denoise/sharpen
    // algorithms have no SC202CS tuning and would undo tune_isp().
    static const char* ipa_names[] = {"awb.gray", "agc.threshold"};
    static esp_video_init_isp_config_t isp_cfg = {};
    isp_cfg.ipa_nums = 2;
    isp_cfg.ipa_names = ipa_names;
    esp_video_init_config_t cfg = {};
    cfg.csi = &csi;
    cfg.isp = &isp_cfg;
    bsp_cam_osc_init();
    if (esp_video_init(&cfg) != ESP_OK) {
        ESP_LOGE(TAG, "no camera found");
        return false;
    }
    int f = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (f < 0) return false;
    v4l2_format fmt = {};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(f, VIDIOC_G_FMT, &fmt) != 0) goto fail;
    if (fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_RGB565) {
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
        if (ioctl(f, VIDIOC_S_FMT, &fmt) != 0) goto fail;
    }
    cam_w = fmt.fmt.pix.width;
    cam_h = fmt.fmt.pix.height;
    {
        v4l2_requestbuffers req = {};
        req.count = kBufs;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(f, VIDIOC_REQBUFS, &req) != 0) goto fail;
        for (int i = 0; i < kBufs; i++) {
            v4l2_buffer b = {};
            b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
            b.memory = V4L2_MEMORY_MMAP;
            b.index = i;
            if (ioctl(f, VIDIOC_QUERYBUF, &b) != 0) goto fail;
            bufs[i] = static_cast<uint8_t*>(mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, f, b.m.offset));
            if (!bufs[i] || ioctl(f, VIDIOC_QBUF, &b) != 0) goto fail;
        }
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(f, VIDIOC_STREAMON, &type) != 0) goto fail;
    }
    tune_isp();
    ESP_LOGI(TAG, "camera %lux%lu", (unsigned long)cam_w, (unsigned long)cam_h);
    fd = f;
    return true;
fail:
    ESP_LOGE(TAG, "camera setup failed");
    close(f);
    return false;
}

static void scan_task(void*) {
    ppa_client_handle_t ppa = nullptr;
    ppa_client_config_t pc = {};
    pc.oper_type = PPA_OPERATION_SRM;
    pc.max_pending_trans_num = 1;
    ppa_register_client(&pc, &ppa);
    QrReader reader;
    // Decode at full resolution: phone-screen QR codes held a little way off are
    // too small to read at half size.
    uint8_t* gray = static_cast<uint8_t*>(heap_caps_malloc(size_t(cam_w) * cam_h, MALLOC_CAP_SPIRAM));
    int frame = 0;
    uint32_t last_log = 0, last_pic = 0;
    int swap = -1;  // RGB565 byte order: -1 not yet measured
    ESP_LOGI(TAG, "scanning %lux%lu", (unsigned long)cam_w, (unsigned long)cam_h);
    while (running && gray) {
        v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) break;
        const uint16_t* px = reinterpret_cast<const uint16_t*>(bufs[b.index]);
        // Decode every other frame on the unmirrored, unrotated image.
        std::string found;
        if (swap < 0 && frame == 6) {  // let exposure settle first
            int a = rgb565_roughness(px, int(cam_w), int(cam_h), false);
            int b2 = rgb565_roughness(px, int(cam_w), int(cam_h), true);
            swap = b2 < a ? 1 : 0;
            ESP_LOGI(TAG, "byte order: roughness as-is %d, swapped %d -> %s", a, b2, swap ? "swapped" : "as-is");
        }
        if ((frame++ & 1) == 0) {
            rgb565_to_gray(px, int(cam_w), int(cam_h), 1, gray, swap == 1);
            int seen = 0;
            for (auto& s : reader.decode(gray, int(cam_w), int(cam_h), &seen))
                if (!s.empty()) {
                    found = s;
                    break;
                }
            if (found.empty() && seen == 0) {
                // Half size is sharper for codes held close to a fixed-focus lens.
                rgb565_to_gray(px, int(cam_w), int(cam_h), 2, gray, swap == 1);
                int seen2 = 0;
                for (auto& s : reader.decode(gray, int(cam_w / 2), int(cam_h / 2), &seen2))
                    if (!s.empty()) {
                        found = s;
                        break;
                    }
                seen = seen2;
                rgb565_to_gray(px, int(cam_w), int(cam_h), 1, gray, swap == 1);
            }
            // Live feedback, so the person holding the code knows what to do.
            int rough = rgb565_roughness(px, int(cam_w), int(cam_h), swap == 1);
            const char* msg = seen > 0   ? "QR code seen - hold still"
                              : rough < 4 ? "Blurry - move the code further away"
                                          : "Looking for a QR code";
            static const char* last_msg = nullptr;
            if (msg != last_msg && bsp_display_lock(50)) {
                if (running && hint && lv_obj_is_valid(hint)) {
                    lv_label_set_text(hint, msg);
                    if (frame_box && lv_obj_is_valid(frame_box))
                        lv_obj_set_style_border_color(frame_box,
                                                      seen > 0 ? lv_color_hex(0x2ecc71) : lv_color_white(), 0);
                }
                bsp_display_unlock();
                last_msg = msg;
            }
            uint32_t now = uint32_t(esp_timer_get_time() / 1000);
            if (now - last_log > 2000) {
                last_log = now;
                uint32_t sum = 0;
                for (uint32_t i = 0; i < cam_w * cam_h; i += 97) sum += gray[i];
                ESP_LOGI(TAG, "frame %d: brightness %lu/255, sharpness %d, QR shapes seen %d", frame,
                         (unsigned long)(sum / ((cam_w * cam_h + 96) / 97)), rough, seen);
            }
            if (now - last_pic > 10000) {
                // Small text picture of what the reader sees (unrotated sensor view).
                last_pic = now;
                static const char ramp[] = " .:-=+*#%@";
                printf("camera picture %lux%lu, 64x24:\n", (unsigned long)cam_w, (unsigned long)cam_h);
                for (int ty = 0; ty < 24; ty++) {
                    char line[66];
                    for (int tx = 0; tx < 64; tx++) {
                        uint32_t s2 = 0, n2 = 0;
                        uint32_t y0 = ty * cam_h / 24, y1 = (ty + 1) * cam_h / 24;
                        uint32_t x0 = tx * cam_w / 64, x1 = (tx + 1) * cam_w / 64;
                        for (uint32_t yy = y0; yy < y1; yy += 4)
                            for (uint32_t xx = x0; xx < x1; xx += 4) {
                                s2 += gray[yy * cam_w + xx];
                                n2++;
                            }
                        line[tx] = ramp[(n2 ? s2 / n2 : 0) * 9 / 255];
                    }
                    line[64] = 0;
                    printf("cam|%s|\n", line);
                }
            }
        }
        // Mirrored, half-size preview (feels like a mirror for the front camera).
        ppa_srm_oper_config_t srm = {};
        srm.in.buffer = bufs[b.index];
        srm.in.pic_w = cam_w;
        srm.in.pic_h = cam_h;
        srm.in.block_w = cam_w;
        srm.in.block_h = cam_h;
        srm.in.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        srm.out.buffer = preview;
        srm.out.buffer_size = kPrevW * kPrevH * 2;
        srm.out.pic_w = kPrevH;  // turned a quarter: portrait
        srm.out.pic_h = kPrevW;
        srm.out.srm_cm = PPA_SRM_COLOR_MODE_RGB565;
        srm.rotation_angle = kPrevRotation;
        srm.scale_x = float(kPrevW) / float(cam_w);
        srm.scale_y = float(kPrevH) / float(cam_h);
        srm.mirror_x = true;
        srm.mode = PPA_TRANS_MODE_BLOCKING;
        ppa_do_scale_rotate_mirror(ppa, &srm);
        ioctl(fd, VIDIOC_QBUF, &b);
        if (bsp_display_lock(50)) {
            if (running && canvas && lv_obj_is_valid(canvas)) lv_obj_invalidate(canvas);
            bsp_display_unlock();
        }
        if (!found.empty()) {
            running = false;
            auto cb = on_code_cb;
            ui_post([cb, found] {
                if (cb) cb(found);
            });
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    if (gray) heap_caps_free(gray);
    ppa_unregister_client(ppa);
    task_alive = false;
    vTaskDelete(nullptr);
}

void camera_scan_start(lv_obj_t* parent, std::function<void(const std::string&)> on_code) {
    camera_scan_stop();
    on_code_cb = std::move(on_code);
    if (!preview)
        preview = static_cast<uint16_t*>(
            heap_caps_aligned_calloc(64, kPrevW * kPrevH, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA));
    canvas = lv_canvas_create(parent);
    lv_canvas_set_buffer(canvas, preview, kPrevH, kPrevW, LV_COLOR_FORMAT_RGB565);
    lv_obj_center(canvas);
    lv_obj_t* frame = lv_obj_create(parent);  // target square
    lv_obj_set_size(frame, 340, 340);
    lv_obj_center(frame);
    lv_obj_set_style_bg_opa(frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(frame, lv_color_white(), 0);
    lv_obj_set_style_border_width(frame, 4, 0);
    lv_obj_set_style_radius(frame, 24, 0);
    frame_box = frame;
    hint = lv_label_create(parent);
    lv_label_set_text(hint, "Starting camera...");
    lv_obj_set_style_text_color(hint, lv_color_white(), 0);
    lv_obj_set_style_text_font(hint, &lv_font_montserrat_24, 0);
    lv_obj_set_style_bg_color(hint, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(hint, LV_OPA_60, 0);
    lv_obj_set_style_pad_all(hint, 10, 0);
    lv_obj_set_style_radius(hint, 12, 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -24);
    if (!preview || !open_camera()) {
        lv_obj_delete(hint);
        hint = nullptr;
        lv_obj_t* l = lv_label_create(parent);
        lv_label_set_text(l, "Camera not available");
        lv_obj_set_style_text_color(l, lv_color_white(), 0);
        lv_obj_center(l);
        return;
    }
    running = true;
    task_alive = true;
    xTaskCreatePinnedToCore(scan_task, "qrscan", 24 * 1024, nullptr, 4, nullptr, 1);
}

void camera_scan_stop() {
    running = false;
    // Called with the display lock held; the task only waits 50 ms for it.
    for (int i = 0; i < 40 && task_alive; i++) vTaskDelay(pdMS_TO_TICKS(10));
    canvas = nullptr;
    hint = nullptr;
    frame_box = nullptr;
}

}  // namespace t5
