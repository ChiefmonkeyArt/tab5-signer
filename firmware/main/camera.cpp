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
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "audio.h"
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

// ---------------------------------------------------------------- decoding
// The preview and the decoder run apart. A full-size decode takes most of a
// second, and when both shared one loop the preview stalled at about 1 fps.
// Now the preview task shows every frame and hands one to the decoder only
// when it is idle; the decoder runs on the other core at low priority.
static uint8_t* dec_rgb = nullptr;  // copy of one camera frame for the decoder
static SemaphoreHandle_t dec_ready = nullptr;
static std::atomic<bool> dec_busy{false};
static std::atomic<bool> dec_alive{false};
static std::atomic<bool> dec_found{false};
static std::string dec_result;  // written once, before dec_found is set
static std::atomic<bool> dec_inverted{false};
static std::atomic<int> dec_swap{-1};  // RGB565 byte order: -1 not yet measured

static void decode_task(void*) {
    QrReader reader;
    uint8_t* gray = static_cast<uint8_t*>(heap_caps_malloc(size_t(cam_w) * cam_h, MALLOC_CAP_SPIRAM));
    const uint16_t* px = reinterpret_cast<const uint16_t*>(dec_rgb);
    bool invert = false;  // alternate decodes: dark-theme sites show light-on-dark codes
    const char* last_msg = nullptr;  // per scan, so the hint updates every time
    uint32_t last_log = 0;
    int decodes = 0;
    while (running && gray) {
        if (xSemaphoreTake(dec_ready, pdMS_TO_TICKS(50)) != pdTRUE) continue;
        if (!running) break;
        bool swap = dec_swap.load() == 1;
        invert = !invert;
        auto to_gray = [&](int step) {
            rgb565_to_gray(px, int(cam_w), int(cam_h), step, gray, swap);
            if (invert)
                for (size_t i = 0, n = size_t(cam_w / step) * (cam_h / step); i < n; i++) gray[i] = 255 - gray[i];
        };
        std::string found;
        // Full resolution first: phone-screen codes held a little way off are small.
        to_gray(1);
        int seen = 0;
        for (auto& r : reader.decode(gray, int(cam_w), int(cam_h), &seen))
            if (!r.empty()) {
                found = r;
                break;
            }
        if (found.empty() && seen == 0) {
            // Half size is sharper for codes held close to a fixed-focus lens.
            to_gray(2);
            int seen2 = 0;
            for (auto& r : reader.decode(gray, int(cam_w / 2), int(cam_h / 2), &seen2))
                if (!r.empty()) {
                    found = r;
                    break;
                }
            seen = seen2;
        }
        decodes++;
        if (!found.empty()) {
            dec_result = found;
            dec_inverted = invert;
            dec_found = true;
            break;
        }
        // Live feedback, so the person holding the code knows what to do.
        int rough = rgb565_roughness(px, int(cam_w), int(cam_h), swap);
        const char* msg = seen > 0   ? "QR code seen - hold still"
                          : rough < 4 ? "Blurry - move the code further away"
                                      : "Looking for a QR code";
        if (msg != last_msg && bsp_display_lock(50)) {
            if (running && hint && lv_obj_is_valid(hint)) {
                lv_label_set_text(hint, msg);
                if (frame_box && lv_obj_is_valid(frame_box))
                    lv_obj_set_style_border_color(frame_box, seen > 0 ? lv_color_hex(0x2ecc71) : lv_color_white(), 0);
            }
            bsp_display_unlock();
            last_msg = msg;
        }
        uint32_t now = uint32_t(esp_timer_get_time() / 1000);
        if (now - last_log > 10000) {
            last_log = now;
            ESP_LOGI(TAG, "decode %d: sharpness %d, QR shapes seen %d", decodes, rough, seen);
        }
        dec_busy = false;
        vTaskDelay(pdMS_TO_TICKS(10));  // let the idle task and Wi-Fi breathe
    }
    if (gray) heap_caps_free(gray);
    dec_busy = false;
    dec_alive = false;
    vTaskDeleteWithCaps(nullptr);
}

// A short two-note chime when a code is read.
static void play_ping() {
    static std::vector<int16_t> ping;
    if (ping.empty()) {
        const int rate = 16000;
        const float notes[2] = {1318.5f, 1760.0f};  // E6 then A6
        const int lens[2] = {rate * 70 / 1000, rate * 180 / 1000};
        for (int k = 0; k < 2; k++)
            for (int i = 0; i < lens[k]; i++) {
                float t = float(i) / rate;
                float env = std::min(1.0f, t / 0.003f) * std::exp(-t / (k ? 0.06f : 0.03f));
                float v = std::sin(6.2831853f * notes[k] * t) + 0.2f * std::sin(6.2831853f * 2 * notes[k] * t);
                ping.push_back(int16_t(6000.0f * env * v));
            }
    }
    audio_play(ping, 16000);
}

// ---------------------------------------------------------------- preview
static void scan_task(void*) {
    ppa_client_handle_t ppa = nullptr;
    ppa_client_config_t pc = {};
    pc.oper_type = PPA_OPERATION_SRM;
    pc.max_pending_trans_num = 1;
    ppa_register_client(&pc, &ppa);
    int frame = 0, shown = 0;
    uint32_t t0 = uint32_t(esp_timer_get_time() / 1000);
    dec_found = false;
    dec_busy = false;
    dec_swap = -1;
    if (!dec_ready) dec_ready = xSemaphoreCreateBinary();
    xSemaphoreTake(dec_ready, 0);
    size_t frame_bytes = size_t(cam_w) * cam_h * 2;
    if (!dec_rgb) dec_rgb = static_cast<uint8_t*>(heap_caps_malloc(frame_bytes, MALLOC_CAP_SPIRAM));
    dec_alive = dec_rgb && dec_ready &&
                xTaskCreatePinnedToCoreWithCaps(decode_task, "qrdecode", 24 * 1024, nullptr, 2, nullptr, 0,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS;
    if (!dec_alive) ESP_LOGE(TAG, "could not start the QR decoder");
    ESP_LOGI(TAG, "scanning %lux%lu", (unsigned long)cam_w, (unsigned long)cam_h);
    while (running) {
        v4l2_buffer b = {};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) break;
        const uint16_t* px = reinterpret_cast<const uint16_t*>(bufs[b.index]);
        if (dec_swap < 0 && frame == 6) {  // let exposure settle first
            int a = rgb565_roughness(px, int(cam_w), int(cam_h), false);
            int b2 = rgb565_roughness(px, int(cam_w), int(cam_h), true);
            dec_swap = b2 < a ? 1 : 0;
            ESP_LOGI(TAG, "byte order: roughness as-is %d, swapped %d -> %s", a, b2, dec_swap ? "swapped" : "as-is");
        }
        // Hand this frame to the decoder if it is free.
        if (dec_alive && dec_swap >= 0 && !dec_busy && !dec_found) {
            dec_busy = true;
            memcpy(dec_rgb, bufs[b.index], frame_bytes);
            xSemaphoreGive(dec_ready);
        }
        // Mirrored, half-size, portrait preview. Drawn under the display lock
        // so the screen never shows a half-written frame.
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
        if (bsp_display_lock(50)) {
            ppa_do_scale_rotate_mirror(ppa, &srm);
            if (running && canvas && lv_obj_is_valid(canvas)) lv_obj_invalidate(canvas);
            bsp_display_unlock();
        }
        ioctl(fd, VIDIOC_QBUF, &b);
        frame++;
        shown++;
        uint32_t now = uint32_t(esp_timer_get_time() / 1000);
        if (now - t0 >= 10000) {
            ESP_LOGI(TAG, "preview %.1f fps", shown * 1000.0f / float(now - t0));
            t0 = now;
            shown = 0;
        }
        if (dec_found) {
            std::string found = dec_result;
            ESP_LOGI(TAG, "read a QR code (%u characters%s)", unsigned(found.size()),
                     dec_inverted ? ", light on dark" : "");
            running = false;
            play_ping();
            auto cb = on_code_cb;
            ui_post([cb, found] {
                if (cb) cb(found);
            });
        }
        vTaskDelay(1);
    }
    running = false;
    for (int i = 0; i < 300 && dec_alive; i++) vTaskDelay(pdMS_TO_TICKS(10));
    ppa_unregister_client(ppa);
    task_alive = false;
    vTaskDeleteWithCaps(nullptr);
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
    if (task_alive) {  // the last scan has not wound down yet
        lv_label_set_text(hint, "Camera busy - go back and try again");
        return;
    }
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
    // Stack in PSRAM: by the time the scanner opens, relay TLS sessions have
    // used most of the internal RAM and a 24 KB internal stack can fail.
    if (xTaskCreatePinnedToCoreWithCaps(scan_task, "qrscan", 24 * 1024, nullptr, 4, nullptr, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        running = false;
        task_alive = false;
        ESP_LOGE(TAG, "could not start the scanner (internal RAM free %u)",
                 unsigned(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
        lv_label_set_text(hint, "Scanner could not start - go back and try again");
    }
}

void camera_scan_stop() {
    running = false;
    // Called with the display lock held; the tasks only wait 50 ms for it.
    // A decode already under way can take about a second to finish.
    for (int i = 0; i < 150 && task_alive; i++) vTaskDelay(pdMS_TO_TICKS(10));
    canvas = nullptr;
    hint = nullptr;
    frame_box = nullptr;
}

}  // namespace t5
