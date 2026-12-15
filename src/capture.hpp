#pragma once

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <cstdint>
#include <gbm.h>
#include <sys/types.h>
#include <utility>
#include <vector>
#include <wayland-client.h>

struct ext_foreign_toplevel_handle_v1;
struct ext_foreign_toplevel_image_capture_source_manager_v1;
struct ext_image_copy_capture_manager_v1;
struct ext_image_capture_source_v1;
struct ext_image_copy_capture_session_v1;
struct ext_image_copy_capture_frame_v1;
struct umbriel_capture_scale_manager_v1;
struct umbriel_capture_scale_v1;
struct zwp_linux_dmabuf_v1;

struct CaptureGlobals {
  wl_shm *shm = nullptr;
  zwp_linux_dmabuf_v1 *dmabuf = nullptr;
  ext_foreign_toplevel_image_capture_source_manager_v1 *source_mgr = nullptr;
  ext_image_copy_capture_manager_v1 *copy_mgr = nullptr;
  umbriel_capture_scale_manager_v1 *scale_mgr = nullptr;

  EGLDisplay egl_display = EGL_NO_DISPLAY;
  PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_tex = nullptr;

  dev_t gbm_dev_id = 0;
  int drm_fd = -1;
  gbm_device *gbm = nullptr;

  bool dirty = false;
  void init_gl(EGLDisplay display, bool external);
  bool consume_dirty() { return std::exchange(dirty, false); }
  gbm_device *ensure_gbm(dev_t dev_id);
  void destroy_gbm();
};

struct CaptureSlot {
  wl_buffer *buffer = nullptr;
  gbm_bo *bo = nullptr;
  EGLImageKHR egl_image = EGL_NO_IMAGE_KHR;
  GLuint tex = 0;
  void *shm_data = nullptr;
  size_t shm_size = 0;
  uint32_t transform = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  bool is_external = false;
  bool has_pixels = false;
};

class LiveCapture {
public:
  LiveCapture(CaptureGlobals *globals, ext_foreign_toplevel_handle_v1 *toplevel);
  ~LiveCapture();

  LiveCapture(const LiveCapture &) = delete;
  LiveCapture &operator=(const LiveCapture &) = delete;

  bool has_frame() const { return front_ >= 0 && slots_[front_].has_pixels; }
  const CaptureSlot &front() const { return slots_[front_]; }

  void stop();

  void on_buffer_size(uint32_t w, uint32_t h);
  void on_shm_format(uint32_t fmt);
  void on_dmabuf_device(dev_t dev_id);
  void on_dmabuf_format(uint32_t fmt, const uint64_t *mods, size_t count);
  void on_session_done();
  void on_session_stopped();
  void on_transform(uint32_t transform) { slots_[back_].transform = transform; }
  void on_frame_ready(ext_image_copy_capture_frame_v1 *frame);
  void on_frame_failed(ext_image_copy_capture_frame_v1 *frame, uint32_t reason);

private:
  bool allocate_slot(CaptureSlot &slot);
  void rebuild();
  bool allocate_dmabuf_slot(CaptureSlot &slot);
  bool allocate_shm_slot(CaptureSlot &slot);
  void destroy_slot(CaptureSlot &slot);
  void request_next_frame();

  CaptureGlobals *globals_ = nullptr;
  ext_image_capture_source_v1 *source_ = nullptr;
  ext_image_copy_capture_session_v1 *session_ = nullptr;
  ext_image_copy_capture_frame_v1 *frame_ = nullptr;

  uint32_t pending_w_ = 0;
  uint32_t pending_h_ = 0;
  uint32_t format_ = UINT32_MAX, last_format_ = UINT32_MAX;
  std::vector<uint8_t> rgba_;
  bool dma_failed_ = false;
  dev_t dmabuf_dev_ = 0;
  std::vector<std::pair<uint32_t, uint64_t>> dmabuf_formats_;

  CaptureSlot slots_[2];
  int front_ = -1;
  int back_ = 0;
  bool stopped_ = false;
};
