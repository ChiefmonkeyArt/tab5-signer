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
#include <fcntl.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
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
static uint16_t* preview = nullptr;  // RGB565, kPrevW x kPrevH, shown on the canvas
static std::function<void(const std::string&)> on_code_cb;

static bool open_camera() {
    if (fd >= 0) return true;
    static esp_video_init_csi_config_t csi = {};
    csi.sccb_config.init_sccb = false;
    csi.sccb_config.i2c_handle = bsp_i2c_get_handle();
    csi.sccb_config.freq = 400000;
    csi.reset_pin = -1;
    csi.pwdn_pin = -1;
    esp_video_init_config_t cfg = {};
    cfg.csi = &csi;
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
    uint32_t last_log = 0;
    ESP_LOGI(TAG, "scanning %lux%lu", (unsigned long)cam_w, (unsigned long)cam_h);
    while (running && gray) {
        v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) break;
        const uint16_t* px = reinterpret_cast<const uint16_t*>(bufs[b.index]);
        // Decode every other frame on the unmirrored, unrotated image.
        std::string found;
        if ((frame++ & 1) == 0) {
            rgb565_to_gray(px, int(cam_w), int(cam_h), 1, gray);
            int seen = 0;
            for (auto& s : reader.decode(gray, int(cam_w), int(cam_h), &seen))
                if (!s.empty()) {
                    found = s;
                    break;
                }
            uint32_t now = uint32_t(esp_timer_get_time() / 1000);
            if (now - last_log > 2000) {
                last_log = now;
                uint32_t sum = 0;
                for (uint32_t i = 0; i < cam_w * cam_h; i += 97) sum += gray[i];
                ESP_LOGI(TAG, "frame %d: brightness %lu/255, QR shapes seen %d", frame,
                         (unsigned long)(sum / ((cam_w * cam_h + 96) / 97)), seen);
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
    if (!preview || !open_camera()) {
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
}

}  // namespace t5
