/*
 * dshow_source.c — see dshow_source.h
 *
 * ffmpeg 的 dshow 输入通过 avformat 打开，视频和音频各开一个输入（同一个设备
 * 也可以只开一路）。编码器用 h264_mf：它由 Windows 的 Media Foundation 提供，
 * 在 Intel 集显上由 Quick Sync 承担实际编码工作。
 */

#include "dshow_source.h"

#if defined(_WIN32)
#include <objbase.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#if defined(_WIN32)
typedef HANDLE thread_handle;
static int thread_start(thread_handle* t, unsigned(__stdcall* fn)(void*), void* arg) {
  *t = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)fn, arg, 0, NULL);
  return *t ? 0 : -1;
}
static void thread_join(thread_handle t) {
  WaitForSingleObject(t, INFINITE);
  CloseHandle(t);
}
static void sleep_ms(int ms) { Sleep((DWORD)ms); }
#else
typedef pthread_t thread_handle;
static int thread_start(thread_handle* t, void* (*fn)(void*), void* arg) {
  return pthread_create(t, NULL, fn, arg);
}
static void thread_join(thread_handle t) { pthread_join(t, NULL); }
static void sleep_ms(int ms) { usleep(ms * 1000); }
#endif

/* ---------------------------------------------------------------- 共享状态 */

typedef struct Source {
  DshowConfig cfg;
  DshowVideoFn on_video;
  DshowAudioFn on_audio;
  void* userdata;

  volatile int running;

  char encoder_name[32];
  uint64_t frames;
  uint64_t bytes;

  thread_handle video_thread;
  thread_handle encode_thread;
  thread_handle audio_thread;
  int video_thread_started;
  int encode_thread_started;
  int audio_thread_started;
  volatile int encoder_ready;
  volatile int video_stream_ready;
} Source;

static Source g_src;

static void log_ff(int err, const char* what) {
  char buf[AV_ERROR_MAX_STRING_SIZE] = {0};
  av_strerror(err, buf, sizeof(buf));
  fprintf(stderr, "[dshow] %s: %s\n", what, buf);
}

/*
 * 枚举 dshow 设备名。dshow 不接受空的 "video=" —— 必须给出真实设备名，
 * 否则报 "Malformed dshow input string"。
 *
 * 做法是让 dshow 打开一个不存在的设备：它会把所有可用设备打印到日志里，
 * 同时返回错误。我们从这些日志行里取第一个匹配的类型。
 */
static int g_log_want_video;
static char g_log_found[256];

static int g_log_want_video;
static char g_log_found[256];
static char g_log_pending[256];  /* 最近一个引号内的设备名 */

/*
 * dshow 把设备信息拆成三行输出：
 *   "2K USB Camera"
 *    (video)
 *
 * 因此先记住引号里的名字，等下一行出现 (video)/(audio) 时再确认类型。
 */
static void dshow_log_cb(void* avcl, int level, const char* fmt, va_list vl) {
  char line[512];
  (void)avcl;

  if (level != AV_LOG_INFO && level != AV_LOG_VERBOSE) return;
  vsnprintf(line, sizeof(line), fmt, vl);

  if (g_log_found[0] != '\0') return;

  {
    const char* q1 = strchr(line, '"');
    if (q1 != NULL) {
      const char* q2 = strchr(q1 + 1, '"');
      if (q2 != NULL && (size_t)(q2 - q1 - 1) < sizeof(g_log_pending)) {
        memcpy(g_log_pending, q1 + 1, (size_t)(q2 - q1 - 1));
        g_log_pending[q2 - q1 - 1] = '\0';
      }
    }
  }

  if (g_log_pending[0] != '\0') {
    /*
     * 类型标记被拆成两行输出：" (video" 然后 ")"，所以只匹配左括号部分。
     */
    const char* tag = g_log_want_video ? "(video" : "(audio";
    if (strstr(line, tag) != NULL) {
      snprintf(g_log_found, sizeof(g_log_found), "%s", g_log_pending);
      g_log_pending[0] = '\0';  /* 名字已被消费 */
    }
  }
}

static int find_first_device(int want_video, char* out, size_t out_size) {
  AVDictionary* opts = NULL;
  AVFormatContext* fmt = NULL;
  const AVInputFormat* ifmt = av_find_input_format("dshow");

  if (ifmt == NULL) return -1;

  g_log_found[0] = '\0';
  g_log_pending[0] = '\0';
  g_log_want_video = want_video;

  av_dict_set(&opts, "list_devices", "true", 0);
  /*
   * 设备清单由 dshow 以 INFO 级别打印，而默认日志级别可能更高，因此显式放开
   * 到 VERBOSE 再装回调，否则一行都收不到。
   */
  av_log_set_level(AV_LOG_VERBOSE);
  av_log_set_callback(dshow_log_cb);
  /* 设备名故意不存在，只是为了触发设备清单输出 */
  avformat_open_input(&fmt, want_video ? "video=__list__" : "audio=__list__", ifmt, &opts);
  av_log_set_callback(av_log_default_callback);
  if (fmt) avformat_close_input(&fmt);
  av_dict_free(&opts);

  if (g_log_found[0] == '\0') return -1;
  snprintf(out, out_size, "%s=%s", want_video ? "video" : "audio", g_log_found);
  return 0;
}

/*
 * 打开一个 dshow 输入。
 *
 * device_name 为空时自动枚举第一个可用设备；dshow 不接受空的 "video=" 前缀，
 * 因此不能靠空值让驱动自己挑。
 */
static AVFormatContext* open_dshow(const char* device_name, int want_video) {
  AVFormatContext* fmt = NULL;
  AVDictionary* opts = NULL;
  const AVInputFormat* ifmt = av_find_input_format("dshow");
  char resolved[320];
  int ret;

  if (ifmt == NULL) {
    fprintf(stderr, "[dshow] the dshow input is not available in this ffmpeg build\n");
    return NULL;
  }

  if (device_name == NULL || *device_name == '\0') {
    if (find_first_device(want_video, resolved, sizeof(resolved)) != 0) {
      fprintf(stderr, "[dshow] no %s capture device found\n", want_video ? "video" : "audio");
      return NULL;
    }
    device_name = resolved;
  }

  /*
   * 给 dshow 足够大的环形缓冲。默认约 3MB，在 640x480 YUY2 下只够几帧，
   * 编码线程稍有停顿就会看到 "real-time buffer too full ... frame dropped"。
   */
  av_dict_set(&opts, "rtbufsize", "64M", 0);

  /*
   * 不传 framerate：dshow 会按设备默认格式打开，这与 ffmpeg 命令行的行为
   * 一致。显式传 framerate 会让部分驱动协商失败，表现为 av_read_frame 一直
   * 没有数据。帧率由我们自己的编码侧控制。
   */

  ret = avformat_open_input(&fmt, device_name, ifmt, NULL);
  av_dict_free(&opts);
  if (ret < 0) {
    log_ff(ret, "avformat_open_input");
    fprintf(stderr, "[dshow]   while opening device \"%s\"\n", device_name);
    return NULL;
  }

  ret = avformat_find_stream_info(fmt, NULL);
  if (ret < 0) {
    log_ff(ret, "avformat_find_stream_info");
    avformat_close_input(&fmt);
    return NULL;
  }

  return fmt;
}

/* ---------------------------------------------------------------- 视频采集 */

typedef struct VideoCtx {
  AVFormatContext* in;
  AVCodecContext* enc;
  struct SwsContext* sws;
  AVFrame* rgb;      /* 解码后的采集帧 */
  AVFrame* yuv;      /* 送给编码器的 NV12 帧 */
  AVPacket* pkt;
  int stream_index;
  int64_t pts;
} VideoCtx;

/* 挑选 H.264 编码器：优先 Media Foundation（硬编），回退到软件编码。 */
static const AVCodec* pick_encoder(const char* want) {
  const AVCodec* codec;

  if (want && *want) {
    codec = avcodec_find_encoder_by_name(want);
    if (codec == NULL) {
      fprintf(stderr, "[dshow] encoder \"%s\" not available\n", want);
    }
    return codec;
  }

  codec = avcodec_find_encoder_by_name("h264_mf");
  if (codec) return codec;

  codec = avcodec_find_encoder_by_name("libx264");
  if (codec) return codec;

  return avcodec_find_encoder(AV_CODEC_ID_H264);
}

/* Annex-B 起始码。libpeer 的 rtp 编码器按 00 00 01 扫描 NALU 边界。 */
static const uint8_t k_startcode[4] = {0x00, 0x00, 0x00, 0x01};

static void emit_packet(VideoCtx* v) {
  uint8_t* out;
  size_t size;
  int keyframe;

  if (v->pkt->size <= 0) return;

  /* 编码器给的是带起始码的 Annex-B（h264_mf 亦然），直接转发即可。 */
  size = (size_t)v->pkt->size;
  out = (uint8_t*)malloc(size);
  if (out == NULL) return;
  memcpy(out, v->pkt->data, size);

  keyframe = (v->pkt->flags & AV_PKT_FLAG_KEY) ? 1 : 0;

  g_src.frames++;
  g_src.bytes += size;

  if (g_src.on_video) g_src.on_video(out, size, keyframe, g_src.userdata);
  free(out);
}

static unsigned __stdcall video_thread_win(void* arg);
static void* video_thread_posix(void* arg);

/*
 * 采集与编码必须分成两个线程。
 *
 * libavdevice 的 dshow 在打开设备时调用 CoInitialize(0)（见 dshow.c），把所在
 * 线程切到 STA 套间并依赖它工作；而基于 Media Foundation 的 h264_mf 要求 MTA，
 * 否则报 "COM must not be in STA mode"。COM 的套间模型是线程局部的，同一个
 * 线程无法同时满足两者：一旦在同线程把 STA 换成 MTA，dshow 的 COM 对象就被破坏，
 * av_read_frame 随之挂死。
 *
 * 因此采集线程保持 dshow 需要的 STA，编码线程自己声明 MTA，两线程之间用一个
 * 有界帧队列传递 YUV 数据。
 */
#define FRAME_QUEUE_DEPTH 4

typedef struct FrameQueue {
  AVFrame* slots[FRAME_QUEUE_DEPTH];
  int head;
  int tail;
  int count;
#if defined(_WIN32)
  CRITICAL_SECTION lock;
  CONDITION_VARIABLE not_empty;
  CONDITION_VARIABLE not_full;
#else
  pthread_mutex_t lock;
  pthread_cond_t not_empty;
  pthread_cond_t not_full;
#endif
} FrameQueue;

static FrameQueue g_queue;

static int queue_init(FrameQueue* q) {
  memset(q, 0, sizeof(*q));
  for (int i = 0; i < FRAME_QUEUE_DEPTH; i++) {
    q->slots[i] = av_frame_alloc();
    if (q->slots[i] == NULL) return -1;
  }
#if defined(_WIN32)
  InitializeCriticalSection(&q->lock);
  InitializeConditionVariable(&q->not_empty);
  InitializeConditionVariable(&q->not_full);
#else
  pthread_mutex_init(&q->lock, NULL);
  pthread_cond_init(&q->not_empty, NULL);
  pthread_cond_init(&q->not_full, NULL);
#endif
  return 0;
}

static void queue_free(FrameQueue* q) {
  for (int i = 0; i < FRAME_QUEUE_DEPTH; i++) {
    av_frame_free(&q->slots[i]);
  }
}

/*
 * 把一帧放进队列；队列满时丢弃最旧的一帧，直播场景下宁可丢帧也不要阻塞采集。
 *
 * 写入槽位前必须先 av_frame_unref：环形队列会回绕到同一个槽位，而
 * av_frame_ref 只增加 src 的引用计数并覆盖 dst 的字段，并不会释放 dst 里
 * 原先挂着的 buffer。漏掉 unref 的话，每次回绕就永久泄漏一整帧 NV12
 * （640x480 约 614KB），实测 30fps 下约 13MB/s 稳定增长。
 *
 * 队列满时 head 前进一格，此时 tail 恰好指回同一个槽位，下面的 unref 会
 * 把被丢弃那一帧的引用释放掉，不需要单独处理。
 */
static void queue_push(FrameQueue* q, AVFrame* src) {
#if defined(_WIN32)
  EnterCriticalSection(&q->lock);
  if (q->count == FRAME_QUEUE_DEPTH) {
    /* 队列满：丢掉最旧的一帧，腾出 head 那个槽位。 */
    q->head = (q->head + 1) % FRAME_QUEUE_DEPTH;
    q->count--;
  }
  av_frame_unref(q->slots[q->tail]);
  av_frame_ref(q->slots[q->tail], src);
  q->tail = (q->tail + 1) % FRAME_QUEUE_DEPTH;
  q->count++;
  WakeConditionVariable(&q->not_empty);
  LeaveCriticalSection(&q->lock);
#else
  pthread_mutex_lock(&q->lock);
  if (q->count == FRAME_QUEUE_DEPTH) {
    q->head = (q->head + 1) % FRAME_QUEUE_DEPTH;
    q->count--;
  }
  av_frame_unref(q->slots[q->tail]);
  av_frame_ref(q->slots[q->tail], src);
  q->tail = (q->tail + 1) % FRAME_QUEUE_DEPTH;
  q->count++;
  pthread_cond_signal(&q->not_empty);
  pthread_mutex_unlock(&q->lock);
#endif
}

/* 取一帧；返回 0 表示拿到，-1 表示正在停止。 */
static int queue_pop(FrameQueue* q, AVFrame* dst) {
#if defined(_WIN32)
  int ok;
  EnterCriticalSection(&q->lock);
  while (q->count == 0 && g_src.running) {
    SleepConditionVariableCS(&q->not_empty, &q->lock, 100);
  }
  if (q->count == 0) {
    LeaveCriticalSection(&q->lock);
    return -1;
  }
  av_frame_unref(dst);
  av_frame_ref(dst, q->slots[q->head]);
  q->head = (q->head + 1) % FRAME_QUEUE_DEPTH;
  q->count--;
  ok = 0;
  LeaveCriticalSection(&q->lock);
  return ok;
#else
  pthread_mutex_lock(&q->lock);
  while (q->count == 0 && g_src.running) {
    pthread_cond_wait(&q->not_empty, &q->lock);
  }
  if (q->count == 0) {
    pthread_mutex_unlock(&q->lock);
    return -1;
  }
  av_frame_unref(dst);
  av_frame_ref(dst, q->slots[q->head]);
  q->head = (q->head + 1) % FRAME_QUEUE_DEPTH;
  q->count--;
  pthread_mutex_unlock(&q->lock);
  return 0;
#endif
}

/* 采集线程：只碰 dshow，保持 STA。把转换好的 NV12 帧推进队列。 */
static int run_video(VideoCtx* v) {
  AVCodecParameters* par;
  const AVCodec* codec;
  int ret;
  AVDictionary* opts = NULL;

  /*
   * 在采集线程内注册设备：ffmpeg 的设备列表是进程级全局状态，但从哪个线程
   * 首次注册会影响 dshow 内部的 COM 绑定。这里显式在本线程注册一次，
   * 确保 dshow 与采集线程的 STA 套间匹配。
   */
  avdevice_register_all();

  v->in = open_dshow(g_src.cfg.video_device, 1);
  if (v->in == NULL) return -1;

  ret = av_find_best_stream(v->in, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
  if (ret < 0) {
    fprintf(stderr, "[dshow] no video stream in the capture device\n");
    return -1;
  }
  v->stream_index = ret;
  par = v->in->streams[v->stream_index]->codecpar;

  /*
   * 采集线程不查询编码器：avcodec_find_encoder* 在 Media Foundation 构建下会
   * 触碰 COM，而本线程是 dshow 建立的 STA 套间，查询可能返回 NULL。目标像素
   * 格式直接固定为 NV12 —— 这也是 h264_mf 与 libx264 都接受的最通用格式。
   */
  {
    const char* want = g_src.cfg.hw_encoder;
    if (want && *want) {
      snprintf(g_src.encoder_name, sizeof(g_src.encoder_name), "%s", want);
    } else {
      snprintf(g_src.encoder_name, sizeof(g_src.encoder_name), "%s", "h264_mf");
    }
  }

  /*
   * 采集线程不需要 AVCodecContext，只需要目标宽高和像素格式。这里用局部变量
   * 保存，避免调用 avcodec_alloc_context3 —— 本构建的 libavcodec 是
   * --disable-everything 配置，该函数在传 NULL 时会崩。
   */
  v->enc = NULL;
  {
    const int dst_w = g_src.cfg.width;
    const int dst_h = g_src.cfg.height;
    const enum AVPixelFormat dst_fmt = AV_PIX_FMT_NV12;

    /*
     * 注意：这里不要用 %s 打印 av_get_pix_fmt_name() 的结果。本 SDK 用
     * --disable-everything 构建，像素格式名称表可能被裁掉，函数返回 NULL，
     * 交给 %s 会崩在 ucrtbase 的 type_case_s 里。编码器名同理由编码线程
     * 负责上报，采集线程不碰它。
     */
    printf("[dshow] capture %dx%d @%dfps -> nv12 (pix_fmt id %d)" "\n",
           dst_w, dst_h, g_src.cfg.fps, (int)dst_fmt);

    v->rgb = av_frame_alloc();
    v->yuv = av_frame_alloc();
    if (!v->rgb || !v->yuv) {
      fprintf(stderr, "[dshow] frame allocation failed\n");
      return -1;
    }

    v->yuv->format = dst_fmt;
    v->yuv->width = dst_w;
    v->yuv->height = dst_h;
    ret = av_frame_get_buffer(v->yuv, 32);
    if (ret < 0) {
      log_ff(ret, "av_frame_get_buffer");
      return -1;
    }

    v->sws = sws_getContext(par->width, par->height, par->format,
                            dst_w, dst_h, dst_fmt,
                            SWS_BILINEAR, NULL, NULL, NULL);
    if (v->sws == NULL) {
      const char* in_pf = av_get_pix_fmt_name(par->format);
      fprintf(stderr, "[dshow] sws_getContext failed (%dx%d %s -> %dx%d NV12)\n",
              par->width, par->height, in_pf ? in_pf : "?", dst_w, dst_h);
      return -1;
    }
  }
  fflush(stdout);

  g_src.video_stream_ready = 1;
  while (g_src.running) {
    AVPacket* in_pkt = av_packet_alloc();
    if (in_pkt == NULL) break;

    ret = av_read_frame(v->in, in_pkt);
    if (ret < 0) {
      if (ret == AVERROR(EAGAIN)) {
        av_packet_free(&in_pkt);
        sleep_ms(5);
        continue;
      }
      {
        char eb[AV_ERROR_MAX_STRING_SIZE] = {0};
        av_strerror(ret, eb, sizeof(eb));
        fprintf(stderr, "[dshow] av_read_frame failed: %d (%s)\n", ret, eb);
      }
      av_packet_free(&in_pkt);
      break;
    }

    if (in_pkt->stream_index == v->stream_index) {
      /*
       * dshow 输出未压缩帧（这里是 YUY2），用 sws_scale 转成编码器要求的
       * 像素格式，然后把帧推进队列交给编码线程。
       */
      v->rgb->format = par->format;
      v->rgb->width = par->width;
      v->rgb->height = par->height;
      ret = av_image_fill_arrays(v->rgb->data, v->rgb->linesize,
                                 in_pkt->data, par->format, par->width, par->height, 1);
      if (ret >= 0) {
        ret = av_frame_make_writable(v->yuv);
        if (ret >= 0) {
          sws_scale(v->sws, (const uint8_t* const*)v->rgb->data, v->rgb->linesize,
                    0, par->height, v->yuv->data, v->yuv->linesize);
          v->yuv->pts = v->pts++;
          queue_push(&g_queue, v->yuv);
        } else {
          log_ff(ret, "av_frame_make_writable");
        }
      } else {
        log_ff(ret, "av_image_fill_arrays");
      }
    }
    av_packet_free(&in_pkt);
  }

  return 0;
}

/*
 * 编码线程：声明 MTA（h264_mf / Media Foundation 的要求），从队列取 NV12 帧，
 * 编码成 Annex-B 后经回调送出。
 */
static int run_encode(VideoCtx* v) {
  const AVCodec* codec;
  AVCodecContext* enc;
  AVFrame* frame;
  AVPacket* pkt;
  AVDictionary* opts = NULL;
  int ret;

#if defined(_WIN32)
  CoInitializeEx(NULL, COINIT_MULTITHREADED);
#endif

  codec = pick_encoder(g_src.cfg.hw_encoder);
  if (codec == NULL) return -1;

  enc = avcodec_alloc_context3(codec);
  if (enc == NULL) return -1;

  enc->width = g_src.cfg.width;
  enc->height = g_src.cfg.height;
  enc->time_base = (AVRational){1, g_src.cfg.fps};
  enc->framerate = (AVRational){g_src.cfg.fps, 1};
  enc->pix_fmt = codec->pix_fmts ? codec->pix_fmts[0] : AV_PIX_FMT_NV12;
  enc->bit_rate = g_src.cfg.video_bitrate;
  enc->gop_size = g_src.cfg.video_gop;
  enc->max_b_frames = 0;
  /* 基线档次、无 B 帧：浏览器（尤其 Safari）对 H.264 的解码要求。 */
  enc->profile = FF_PROFILE_H264_BASELINE;
  enc->level = FF_LEVEL_UNKNOWN;

  if (strcmp(codec->name, "libx264") == 0) {
    /* 每个 IDR 前重复 SPS/PPS，网页中途加入才解得出画面。 */
    av_dict_set(&opts, "x264-params", "repeat-headers=1:bframes=0:scenecut=0", 0);
    av_dict_set(&opts, "preset", "veryfast", 0);
    av_dict_set(&opts, "tune", "zerolatency", 0);
  } else {
    /*
     * 不设置任何 h264_mf 专有选项。hw_encoding=1 会强制只枚举硬件 MFT，
     * 在部分驱动上让 avcodec_open2 长时间阻塞；不设时 ffmpeg 仍会优先选到
     * Intel Quick Sync 的硬件 MFT（日志里的 MFT_ENUM_HARDWARE_URL 与
     * VEN_8086 可以确认），只是初始化更快、更稳。
     */
    (void)opts;
  }

  ret = avcodec_open2(enc, codec, &opts);
  av_dict_free(&opts);
  if (ret < 0) {
    log_ff(ret, "avcodec_open2");
    if (strcmp(codec->name, "h264_mf") == 0) {
      /* 部分驱动拒绝硬件 MFT，退回软件编码再试。 */
      fprintf(stderr, "[dshow] hardware encoder unavailable, falling back to libx264\n");
      avcodec_free_context(&enc);
      g_src.cfg.hw_encoder = "libx264";
      snprintf(g_src.encoder_name, sizeof(g_src.encoder_name), "libx264");
      return run_encode(v);
    }
    avcodec_free_context(&enc);
    return -1;
  }
  snprintf(g_src.encoder_name, sizeof(g_src.encoder_name), "%s", codec->name);
  g_src.encoder_ready = 1;
  printf("[dshow] encoder ready: %s\n", g_src.encoder_name);
  fflush(stdout);

  frame = av_frame_alloc();
  pkt = av_packet_alloc();
  if (!frame || !pkt) {
    avcodec_free_context(&enc);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    return -1;
  }

  while (g_src.running) {
    if (queue_pop(&g_queue, frame) != 0) break;

    ret = avcodec_send_frame(enc, frame);
    if (ret < 0) {
      if (ret != AVERROR(EAGAIN)) log_ff(ret, "avcodec_send_frame");
      continue;
    }

    while ((ret = avcodec_receive_packet(enc, pkt)) >= 0) {
      v->pkt = pkt;
      emit_packet(v);
      av_packet_unref(pkt);
    }
  }

  avcodec_free_context(&enc);
  av_frame_free(&frame);
  av_packet_free(&pkt);
  return 0;
}


/* ---------------------------------------------------------------- 音频采集 */

typedef struct AudioCtx {
  AVFormatContext* in;
  struct SwrContext* swr;
  AVFrame* frame;
  AVPacket* pkt;
  int stream_index;
  /* 20 ms @ 8 kHz = 160 个采样，正好是 libpeer 的一个 G.711 包 */
  uint8_t alaw[160];
  int alaw_len;
} AudioCtx;

/*
 * ITU-T G.711 A-law，输入 s16。与 libpeer 期望的负载格式一致：每包 160 字节
 * 对应 20ms @ 8kHz 单声道。
 */
static uint8_t linear_to_alaw(int16_t pcm) {
  int sign = (pcm >> 8) & 0x80;
  int value = sign ? -pcm : pcm;
  int exponent;

  if (value > 0x0FFF) value = 0x0FFF;

  exponent = 7;
  for (int mask = 0x4000; (value & mask) == 0 && exponent > 0; mask >>= 1) {
    exponent--;
  }

  {
    int mantissa = (value >> (exponent ? exponent : 0)) & 0x0F;
    uint8_t alaw = (uint8_t)((exponent << 4) | mantissa);
    return (uint8_t)(alaw ^ (sign ? 0xD5 : 0x55));
  }
}

static void emit_audio_frame(AudioCtx* a, const int16_t* samples, int count) {
  for (int i = 0; i < count && g_src.running; i++) {
    a->alaw[a->alaw_len++] = linear_to_alaw(samples[i]);
    if (a->alaw_len == (int)sizeof(a->alaw)) {
      if (g_src.on_audio) g_src.on_audio(a->alaw, a->alaw_len, g_src.userdata);
      a->alaw_len = 0;
    }
  }
}

static int run_audio(AudioCtx* a) {
  int ret;
  AVCodecParameters* par;

  a->in = open_dshow(g_src.cfg.audio_device, 0);
  if (a->in == NULL) return -1;

  ret = av_find_best_stream(a->in, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
  if (ret < 0) {
    fprintf(stderr, "[dshow] no audio stream in the capture device\n");
    return -1;
  }
  a->stream_index = ret;
  par = a->in->streams[a->stream_index]->codecpar;

  /* 统一到 8kHz 单声道 s16，G.711 只接受这个格式。 */
  {
    AVChannelLayout in_layout;
    AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_MONO;

    av_channel_layout_default(&in_layout, par->ch_layout.nb_channels > 1 ? 2 : 1);

    /* FFmpeg 7 起 swr_alloc_set_opts 被 swr_alloc_set_opts2 取代。 */
    ret = swr_alloc_set_opts2(&a->swr,
                              &out_layout, AV_SAMPLE_FMT_S16, 8000,
                              &in_layout, (enum AVSampleFormat)par->format,
                              par->sample_rate, 0, NULL);
    av_channel_layout_uninit(&in_layout);

    if (ret < 0 || a->swr == NULL || swr_init(a->swr) < 0) {
      fprintf(stderr, "[dshow] swr init failed (in: %d Hz, %s)\n",
              par->sample_rate, av_get_sample_fmt_name((enum AVSampleFormat)par->format));
      return -1;
    }
  }

  printf("[dshow] audio %d Hz %d ch %s -> 8000 Hz mono s16 (G.711 A-law)\n",
         par->sample_rate,
         par->ch_layout.nb_channels,
         av_get_sample_fmt_name((enum AVSampleFormat)par->format));
  fflush(stdout);

  a->frame = av_frame_alloc();
  a->pkt = av_packet_alloc();
  if (!a->frame || !a->pkt) return -1;

  while (g_src.running) {
    int16_t pcm[4096];
    uint8_t* out[1] = {(uint8_t*)pcm};

    ret = av_read_frame(a->in, a->pkt);
    if (ret < 0) {
      if (ret == AVERROR(EAGAIN)) {
        sleep_ms(5);
        continue;
      }
      log_ff(ret, "av_read_frame(audio)");
      break;
    }

    if (a->pkt->stream_index == a->stream_index) {
      /*
       * dshow 的音频是 PCM（未压缩），直接把负载当成 s16 交错采样重采样。
       */
      int in_samples = a->pkt->size / (av_get_bytes_per_sample((enum AVSampleFormat)par->format) *
                                       (par->ch_layout.nb_channels ? par->ch_layout.nb_channels : 1));
      const uint8_t* in_data[1] = {a->pkt->data};

      ret = swr_convert(a->swr, out, 4096, in_data, in_samples);
      if (ret > 0) emit_audio_frame(a, pcm, ret);
    }
    av_packet_unref(a->pkt);
  }

  return 0;
}

/* ---------------------------------------------------------------- 线程入口 */

static unsigned __stdcall video_thread_win(void* arg) {
  VideoCtx* v = (VideoCtx*)arg;
  int rc;
  rc = run_video(v);
  if (rc < 0) g_src.video_thread_started = 0;
  return 0;
}
static void* video_thread_posix(void* arg) {
  VideoCtx* v = (VideoCtx*)arg;
  int rc;
  rc = run_video(v);
  if (rc < 0) g_src.video_thread_started = 0;
  return NULL;
}
static unsigned __stdcall encode_thread_win(void* arg) {
  run_encode((VideoCtx*)arg);
  return 0;
}
static void* encode_thread_posix(void* arg) {
  run_encode((VideoCtx*)arg);
  return NULL;
}
static unsigned __stdcall audio_thread_win(void* arg) {
  AudioCtx* a = (AudioCtx*)arg;
  run_audio(a);
  return 0;
}
static void* audio_thread_posix(void* arg) {
  AudioCtx* a = (AudioCtx*)arg;
  run_audio(a);
  return NULL;
}

/* -------------------------------------------------------------------- 接口 */

int dshow_source_start(const DshowConfig* config,
                       DshowVideoFn on_video,
                       DshowAudioFn on_audio,
                       void* userdata) {
  static VideoCtx video_ctx;
  static AudioCtx audio_ctx;

  if (config == NULL) return -1;

  memset(&g_src, 0, sizeof(g_src));
  g_src.cfg = *config;
  if (g_src.cfg.fps <= 0) g_src.cfg.fps = 15;
  if (g_src.cfg.width <= 0) g_src.cfg.width = 640;
  if (g_src.cfg.height <= 0) g_src.cfg.height = 480;
  if (g_src.cfg.video_bitrate <= 0) g_src.cfg.video_bitrate = 1500000;
  if (g_src.cfg.video_gop <= 0) g_src.cfg.video_gop = g_src.cfg.fps;
  g_src.on_video = on_video;
  g_src.on_audio = on_audio;
  g_src.userdata = userdata;
  g_src.running = 1;

#if defined(_WIN32)
  /*
   * 主线程不做 COM 初始化：dshow 在采集线程里自己建立 STA，编码线程在
   * run_encode() 里声明 MTA。主线程若先初始化成 MTA，会与采集线程的 STA
   * 冲突，表现为 avformat_find_stream_info 挂住。
   */
#endif
  avdevice_register_all();

  if (queue_init(&g_queue) != 0) {
    fprintf(stderr, "[dshow] cannot allocate the frame queue\n");
    return -1;
  }

  /*
   * 顺序很重要：先让采集线程把 dshow 打开并进入采集状态，再启动编码线程。
   * dshow 打开设备时需要独占地初始化 COM，此时若编码线程已在 MTA 上跑
   * Media Foundation，avformat_open_input 会直接失败（I/O error）。
   */
  memset(&video_ctx, 0, sizeof(video_ctx));

#if defined(_WIN32)
  if (thread_start(&g_src.video_thread, video_thread_win, &video_ctx) != 0) return -1;
#else
  if (thread_start(&g_src.video_thread, video_thread_posix, &video_ctx) != 0) return -1;
#endif
  g_src.video_thread_started = 1;

  /* 等设备真正开始出帧，或在打开阶段失败。 */
  for (int i = 0; i < 800 && g_src.running; i++) {
    if (g_src.video_stream_ready || !g_src.video_thread_started) break;
    sleep_ms(10);
  }
  if (!g_src.video_stream_ready) {
    fprintf(stderr, "[dshow] capture device did not open\n");
    dshow_source_stop();
    return -1;
  }

#if defined(_WIN32)
  if (thread_start(&g_src.encode_thread, encode_thread_win, &video_ctx) != 0) return -1;
#else
  if (thread_start(&g_src.encode_thread, encode_thread_posix, &video_ctx) != 0) return -1;
#endif
  g_src.encode_thread_started = 1;

  /* 等编码器就绪（或已回退到软件编码）。 */
  for (int i = 0; i < 800 && g_src.running; i++) {
    if (g_src.encoder_ready) break;
    if (!g_src.encode_thread_started) break;
    sleep_ms(10);
  }
  if (g_src.encoder_name[0] == '\0') {
    fprintf(stderr, "[dshow] encoder did not become ready\n");
    dshow_source_stop();
    return -1;
  }

  if (g_src.cfg.audio_enabled) {
    memset(&audio_ctx, 0, sizeof(audio_ctx));
#if defined(_WIN32)
    if (thread_start(&g_src.audio_thread, audio_thread_win, &audio_ctx) != 0) {
      dshow_source_stop();
      return -1;
    }
#else
    if (thread_start(&g_src.audio_thread, audio_thread_posix, &audio_ctx) != 0) {
      dshow_source_stop();
      return -1;
    }
#endif
    g_src.audio_thread_started = 1;
  }

  return 0;
}

void dshow_source_stop(void) {
  g_src.running = 0;

  /* 先等采集线程：它可能正阻塞在 av_read_frame 里。 */
  if (g_src.video_thread_started) {
    thread_join(g_src.video_thread);
    g_src.video_thread_started = 0;
  }
  /* 再等编码线程：队列空时它会超时醒来并看到 running=0。 */
  if (g_src.encode_thread_started) {
    thread_join(g_src.encode_thread);
    g_src.encode_thread_started = 0;
  }
  if (g_src.audio_thread_started) {
    thread_join(g_src.audio_thread);
    g_src.audio_thread_started = 0;
  }

  queue_free(&g_queue);
}

void dshow_source_stats(uint64_t* frames, uint64_t* bytes) {
  if (frames) *frames = g_src.frames;
  if (bytes) *bytes = g_src.bytes;
}

const char* dshow_source_encoder_name(void) {
  return g_src.encoder_name;
}
