#include "capture.hpp"

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"
#include "linux-dmabuf-v1-client-protocol.h"

#include <cstring>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xf86drm.h>

static void handle_session_buffer_size(void *data, ext_image_copy_capture_session_v1 *, uint32_t w, uint32_t h) {
  static_cast<LiveCapture *>(data)->on_buffer_size(w, h);
}

static void handle_session_shm_format(void *data, ext_image_copy_capture_session_v1 *, uint32_t fmt) {
  static_cast<LiveCapture *>(data)->on_shm_format(fmt);
}

static void handle_session_dmabuf_device(void *data, ext_image_copy_capture_session_v1 *, wl_array *device) {
  if (device && device->size == sizeof(dev_t)) {
    dev_t dev_id = 0;
    std::memcpy(&dev_id, device->data, sizeof(dev_t));
    static_cast<LiveCapture *>(data)->on_dmabuf_device(dev_id);
  }
}

static void handle_session_dmabuf_format(void *data, ext_image_copy_capture_session_v1 *, uint32_t fmt,
                                         wl_array *mods) {
  if (!mods || mods->size == 0) {
    return;
  }
  size_t count = mods->size / sizeof(uint64_t);
  static_cast<LiveCapture *>(data)->on_dmabuf_format(fmt, static_cast<const uint64_t *>(mods->data), count);
}

static void handle_session_done(void *data, ext_image_copy_capture_session_v1 *) {
  static_cast<LiveCapture *>(data)->on_session_done();
}

static void handle_session_stopped(void *data, ext_image_copy_capture_session_v1 *) {
  static_cast<LiveCapture *>(data)->on_session_stopped();
}

const ext_image_copy_capture_session_v1_listener kSessionListener = {
    .buffer_size = handle_session_buffer_size,
    .shm_format = handle_session_shm_format,
    .dmabuf_device = handle_session_dmabuf_device,
    .dmabuf_format = handle_session_dmabuf_format,
    .done = handle_session_done,
    .stopped = handle_session_stopped,
};

static void handle_frame_transform(void *d, ext_image_copy_capture_frame_v1 *, uint32_t t) {
  static_cast<LiveCapture *>(d)->on_transform(t);
}
static void handle_frame_damage(void *, ext_image_copy_capture_frame_v1 *, int32_t, int32_t, int32_t, int32_t) {}
static void handle_frame_presentation_time(void *, ext_image_copy_capture_frame_v1 *, uint32_t, uint32_t, uint32_t) {}

static void handle_frame_ready(void *data, ext_image_copy_capture_frame_v1 *frame) {
  static_cast<LiveCapture *>(data)->on_frame_ready(frame);
}

static void handle_frame_failed(void *data, ext_image_copy_capture_frame_v1 *frame, uint32_t reason) {
  static_cast<LiveCapture *>(data)->on_frame_failed(frame, reason);
}

const ext_image_copy_capture_frame_v1_listener kFrameListener = {
    .transform = handle_frame_transform,
    .damage = handle_frame_damage,
    .presentation_time = handle_frame_presentation_time,
    .ready = handle_frame_ready,
    .failed = handle_frame_failed,
};

void CaptureGlobals::init_gl(EGLDisplay display, bool external) {
  egl_display = display;
  if (!external)
    return;
  create_image = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  image_target_tex =
      reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(eglGetProcAddress("glEGLImageTargetTexture2DOES"));
}

gbm_device *CaptureGlobals::ensure_gbm(dev_t dev_id) {
  if (dev_id == 0) {
    return nullptr;
  }
  if (gbm)
    return gbm_dev_id == dev_id ? gbm : nullptr;
  drmDevice *dev = nullptr;
  if (drmGetDeviceFromDevId(dev_id, 0, &dev) != 0 || !dev) {
    return nullptr;
  }
  const char *node = nullptr;
  if ((dev->available_nodes & (1 << DRM_NODE_RENDER)) != 0) {
    node = dev->nodes[DRM_NODE_RENDER];
  } else if ((dev->available_nodes & (1 << DRM_NODE_PRIMARY)) != 0) {
    node = dev->nodes[DRM_NODE_PRIMARY];
  }
  if (node) {
    drm_fd = open(node, O_RDWR | O_CLOEXEC);
    if (drm_fd >= 0) {
      gbm = gbm_create_device(drm_fd);
      if (gbm) {
        gbm_dev_id = dev_id;
      } else {
        close(drm_fd);
        drm_fd = -1;
      }
    }
  }
  drmFreeDevice(&dev);
  return gbm;
}

void CaptureGlobals::destroy_gbm() {
  if (gbm) {
    gbm_device_destroy(gbm);
    gbm = nullptr;
  }
  if (drm_fd >= 0) {
    close(drm_fd);
    drm_fd = -1;
  }
  gbm_dev_id = 0;
}

LiveCapture::LiveCapture(CaptureGlobals *globals, ext_foreign_toplevel_handle_v1 *toplevel) : globals_(globals) {
  if (!globals_ || !toplevel || !globals_->source_mgr || !globals_->copy_mgr) {
    stopped_ = true;
    return;
  }
  source_ = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(globals_->source_mgr, toplevel);
  if (!source_) {
    stopped_ = true;
    return;
  }
  session_ = ext_image_copy_capture_manager_v1_create_session(globals_->copy_mgr, source_, 0);
  if (!session_) {
    stopped_ = true;
    return;
  }
  ext_image_copy_capture_session_v1_add_listener(session_, &kSessionListener, this);
}

LiveCapture::~LiveCapture() { stop(); }

void LiveCapture::stop() {
  stopped_ = true;
  if (frame_) {
    ext_image_copy_capture_frame_v1_destroy(frame_);
    frame_ = nullptr;
  }
  if (session_) {
    ext_image_copy_capture_session_v1_destroy(session_);
    session_ = nullptr;
  }
  if (source_) {
    ext_image_capture_source_v1_destroy(source_);
    source_ = nullptr;
  }
  destroy_slot(slots_[0]);
  destroy_slot(slots_[1]);
  front_ = -1;
  back_ = 0;
}

void LiveCapture::on_buffer_size(uint32_t w, uint32_t h) {
  pending_w_ = w;
  pending_h_ = h;
}

void LiveCapture::on_shm_format(uint32_t fmt) {
  if (fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_XRGB8888)
    format_ = fmt;
}

void LiveCapture::on_dmabuf_device(dev_t dev_id) { dmabuf_dev_ = dev_id; }

void LiveCapture::on_dmabuf_format(uint32_t fmt, const uint64_t *mods, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    uint64_t mod;
    std::memcpy(&mod, reinterpret_cast<const uint8_t *>(mods) + i * sizeof(mod), sizeof(mod));
    dmabuf_formats_.emplace_back(fmt, mod);
  }
}

void LiveCapture::on_session_done() {
  if (stopped_ || pending_w_ == 0 || pending_h_ == 0) {
    return;
  }
  last_format_ = format_;
  rebuild();
  pending_w_ = pending_h_ = 0;
  dmabuf_dev_ = 0;
  dmabuf_formats_.clear();
  format_ = UINT32_MAX;
}

void LiveCapture::rebuild() {
  if (frame_) {
    ext_image_copy_capture_frame_v1_destroy(frame_);
    frame_ = nullptr;
  }
  for (auto &slot : slots_)
    destroy_slot(slot);
  front_ = -1;
  back_ = 0;
  globals_->dirty = true;
  if (pending_w_ > INT32_MAX / 4 || pending_h_ > INT32_MAX / (pending_w_ * 4) || !allocate_slot(slots_[0]) ||
      !allocate_slot(slots_[1])) {
    stop();
    return;
  }
  request_next_frame();
}

void LiveCapture::on_session_stopped() {
  stop();
  globals_->dirty = true;
}

bool LiveCapture::allocate_slot(CaptureSlot &slot) { return allocate_dmabuf_slot(slot) || allocate_shm_slot(slot); }

bool LiveCapture::allocate_dmabuf_slot(CaptureSlot &slot) {
  if (dma_failed_ || !globals_->dmabuf || !globals_->destroy_image || !globals_->create_image ||
      !globals_->image_target_tex || dmabuf_dev_ == 0) {
    return false;
  }
  gbm_device *gbm = globals_->ensure_gbm(dmabuf_dev_);
  if (!gbm) {
    return false;
  }

  uint32_t chosen_fmt = 0;
  std::vector<uint64_t> mods;
  for (uint32_t candidate : {static_cast<uint32_t>(DRM_FORMAT_XRGB8888), static_cast<uint32_t>(DRM_FORMAT_ARGB8888)}) {
    mods.clear();
    bool saw_fmt = false;
    for (const auto &[fmt, mod] : dmabuf_formats_) {
      if (fmt == candidate) {
        saw_fmt = true;
        if (mod != DRM_FORMAT_MOD_INVALID) {
          mods.push_back(mod);
        }
      }
    }
    if (saw_fmt) {
      chosen_fmt = candidate;
      break;
    }
  }
  if (chosen_fmt == 0) {
    return false;
  }

  gbm_bo *bo = nullptr;
  if (!mods.empty()) {
    bo = gbm_bo_create_with_modifiers2(gbm, pending_w_, pending_h_, chosen_fmt, mods.data(),
                                       static_cast<unsigned int>(mods.size()), 0);
  }
  if (!bo && mods.empty()) {
    bo = gbm_bo_create(gbm, pending_w_, pending_h_, chosen_fmt, GBM_BO_USE_RENDERING);
  }
  if (!bo) {
    return false;
  }

  int planes = gbm_bo_get_plane_count(bo);
  if (planes <= 0 || planes > 4) {
    gbm_bo_destroy(bo);
    return false;
  }
  uint64_t mod = gbm_bo_get_modifier(bo);

  int fds[4] = {-1, -1, -1, -1};
  uint32_t offsets[4] = {0, 0, 0, 0};
  uint32_t strides[4] = {0, 0, 0, 0};
  for (int i = 0; i < planes; ++i) {
    fds[i] = gbm_bo_get_fd_for_plane(bo, i);
    if (fds[i] < 0) {
      fds[i] = (i == 0) ? gbm_bo_get_fd(bo) : -1;
    }
    if (fds[i] < 0) {
      for (int j = 0; j < i; ++j) {
        close(fds[j]);
      }
      gbm_bo_destroy(bo);
      return false;
    }
    offsets[i] = gbm_bo_get_offset(bo, i);
    strides[i] = gbm_bo_get_stride_for_plane(bo, i);
  }

  zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(globals_->dmabuf);
  for (int i = 0; i < planes; ++i) {
    zwp_linux_buffer_params_v1_add(params, fds[i], static_cast<uint32_t>(i), offsets[i], strides[i],
                                   static_cast<uint32_t>(mod >> 32), static_cast<uint32_t>(mod & 0xFFFFFFFFU));
  }
  wl_buffer *buf = zwp_linux_buffer_params_v1_create_immed(params, static_cast<int32_t>(pending_w_),
                                                           static_cast<int32_t>(pending_h_), chosen_fmt, 0);
  zwp_linux_buffer_params_v1_destroy(params);
  if (!buf) {
    for (int i = 0; i < planes; ++i) {
      close(fds[i]);
    }
    gbm_bo_destroy(bo);
    return false;
  }

  static constexpr EGLint kFdAttrs[4] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT,
                                         EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
  static constexpr EGLint kOffAttrs[4] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
                                          EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
  static constexpr EGLint kPitchAttrs[4] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT,
                                            EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
  static constexpr EGLint kModLoAttrs[4] = {EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
                                            EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
  static constexpr EGLint kModHiAttrs[4] = {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT,
                                            EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};

  EGLint attrs[64];
  int k = 0;
  attrs[k++] = EGL_WIDTH;
  attrs[k++] = static_cast<EGLint>(pending_w_);
  attrs[k++] = EGL_HEIGHT;
  attrs[k++] = static_cast<EGLint>(pending_h_);
  attrs[k++] = EGL_LINUX_DRM_FOURCC_EXT;
  attrs[k++] = static_cast<EGLint>(chosen_fmt);
  for (int i = 0; i < planes; ++i) {
    attrs[k++] = kFdAttrs[i];
    attrs[k++] = fds[i];
    attrs[k++] = kOffAttrs[i];
    attrs[k++] = static_cast<EGLint>(offsets[i]);
    attrs[k++] = kPitchAttrs[i];
    attrs[k++] = static_cast<EGLint>(strides[i]);
    if (mod != DRM_FORMAT_MOD_INVALID) {
      attrs[k++] = kModLoAttrs[i];
      attrs[k++] = static_cast<EGLint>(mod & 0xFFFFFFFFU);
      attrs[k++] = kModHiAttrs[i];
      attrs[k++] = static_cast<EGLint>(mod >> 32);
    }
  }
  attrs[k++] = EGL_NONE;

  EGLImageKHR img =
      globals_->create_image(globals_->egl_display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attrs);
  for (int i = 0; i < planes; ++i) {
    close(fds[i]);
  }
  if (img == EGL_NO_IMAGE_KHR) {
    wl_buffer_destroy(buf);
    gbm_bo_destroy(bo);
    return false;
  }

  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  globals_->image_target_tex(GL_TEXTURE_EXTERNAL_OES, img);
  glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
  if (glGetError() != GL_NO_ERROR) {
    glDeleteTextures(1, &tex);
    globals_->destroy_image(globals_->egl_display, img);
    wl_buffer_destroy(buf);
    gbm_bo_destroy(bo);
    return false;
  }

  slot.buffer = buf;
  slot.bo = bo;
  slot.egl_image = img;
  slot.tex = tex;
  slot.width = pending_w_;
  slot.height = pending_h_;
  slot.is_external = true;
  slot.has_pixels = false;
  return true;
}

bool LiveCapture::allocate_shm_slot(CaptureSlot &slot) {
  if (!globals_->shm || format_ == UINT32_MAX) {
    return false;
  }
  uint32_t stride = pending_w_ * 4;
  size_t size = static_cast<size_t>(stride) * pending_h_;
  int fd = memfd_create("wlskim-shm", MFD_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  if (ftruncate(fd, static_cast<off_t>(size)) != 0) {
    close(fd);
    return false;
  }
  void *data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) {
    close(fd);
    return false;
  }
  uint32_t fmt = format_;
  wl_shm_pool *pool = wl_shm_create_pool(globals_->shm, fd, static_cast<int32_t>(size));
  wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, static_cast<int32_t>(pending_w_),
                                             static_cast<int32_t>(pending_h_), static_cast<int32_t>(stride), fmt);
  wl_shm_pool_destroy(pool);
  close(fd);
  if (!buf) {
    munmap(data, size);
    return false;
  }

  GLuint tex = 0;
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(pending_w_), static_cast<GLsizei>(pending_h_), 0,
               GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
  glBindTexture(GL_TEXTURE_2D, 0);

  slot.buffer = buf;
  slot.tex = tex;
  slot.shm_data = data;
  slot.shm_size = size;
  rgba_.resize(size);
  slot.width = pending_w_;
  slot.height = pending_h_;
  slot.is_external = false;
  slot.has_pixels = false;
  return true;
}

void LiveCapture::destroy_slot(CaptureSlot &slot) {
  if (slot.tex != 0) {
    glDeleteTextures(1, &slot.tex);
    slot.tex = 0;
  }
  if (slot.egl_image != EGL_NO_IMAGE_KHR && globals_ && globals_->destroy_image) {
    globals_->destroy_image(globals_->egl_display, slot.egl_image);
    slot.egl_image = EGL_NO_IMAGE_KHR;
  }
  if (slot.buffer) {
    wl_buffer_destroy(slot.buffer);
    slot.buffer = nullptr;
  }
  if (slot.bo) {
    gbm_bo_destroy(slot.bo);
    slot.bo = nullptr;
  }
  if (slot.shm_data && slot.shm_data != MAP_FAILED) {
    munmap(slot.shm_data, slot.shm_size);
    slot.shm_data = nullptr;
  }
  slot.shm_size = 0;
  slot.width = 0;
  slot.height = 0;
  slot.has_pixels = false;
}

void LiveCapture::request_next_frame() {
  if (stopped_ || !session_ || frame_ || !slots_[back_].buffer) {
    return;
  }
  frame_ = ext_image_copy_capture_session_v1_create_frame(session_);
  if (!frame_) {
    return;
  }
  ext_image_copy_capture_frame_v1_add_listener(frame_, &kFrameListener, this);
  ext_image_copy_capture_frame_v1_attach_buffer(frame_, slots_[back_].buffer);
  ext_image_copy_capture_frame_v1_damage_buffer(frame_, 0, 0, static_cast<int32_t>(slots_[back_].width),
                                                static_cast<int32_t>(slots_[back_].height));
  ext_image_copy_capture_frame_v1_capture(frame_);
}

void LiveCapture::on_frame_ready(ext_image_copy_capture_frame_v1 *frame) {
  ext_image_copy_capture_frame_v1_destroy(frame);
  frame_ = nullptr;
  if (stopped_) {
    return;
  }
  CaptureSlot &slot = slots_[back_];
  if (!slot.is_external && slot.shm_data) {
    auto &rgba = rgba_;
    const auto *src = static_cast<const uint8_t *>(slot.shm_data);
    for (size_t i = 0; i + 3 < slot.shm_size; i += 4) {
      rgba[i + 0] = src[i + 2];
      rgba[i + 1] = src[i + 1];
      rgba[i + 2] = src[i + 0];
      rgba[i + 3] = 255;
    }
    glBindTexture(GL_TEXTURE_2D, slot.tex);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(slot.width), static_cast<GLsizei>(slot.height),
                    GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    glBindTexture(GL_TEXTURE_2D, 0);
  }
  slot.has_pixels = true;
  front_ = back_;
  back_ = 1 - back_;
  globals_->dirty = true;
  request_next_frame();
}

void LiveCapture::on_frame_failed(ext_image_copy_capture_frame_v1 *frame, uint32_t reason) {
  ext_image_copy_capture_frame_v1_destroy(frame);
  frame_ = nullptr;
  if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_STOPPED) {
    on_session_stopped();
    return;
  }
  if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS)
    return;
  if (slots_[back_].is_external && !dma_failed_) {
    dma_failed_ = true;
    pending_w_ = slots_[back_].width;
    pending_h_ = slots_[back_].height;
    format_ = last_format_;
    rebuild();
    pending_w_ = pending_h_ = 0;
    format_ = UINT32_MAX;
    return;
  }
  on_session_stopped();
}
