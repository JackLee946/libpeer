/*
 * ipc_demo — 把 USB 摄像头和麦克风变成一个可通过浏览器观看的“网络摄像机”。
 *
 * 数据流:
 *   dshow 采集 -> h264_mf (QSV 硬编) -> Annex-B -> libpeer RTP  -> 浏览器
 *   dshow 采集 -> swresample 8k mono   -> G.711    -> libpeer RTP  -> 浏览器
 *
 * 信令沿用 libpeer 的 MQTT 传输，topic 由 URL 的 path 决定：
 *   mqtts://<broker>/public/<id>   ->  订阅 /public/<id>/invoke
 *                                     发布   /public/<id>/result
 * 网页端（examples/ipc/web/index.html）使用同样的 topic。
 *
 * 用法:
 *   ipc_demo -u mqtts://broker.emqx.io/public/ipc1
 *   ipc_demo -u <url> -W 1280 -H 720 -f 15 -b 2000
 *   ipc_demo --list          列出可用的摄像头和麦克风
 */

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#include "dshow_source.h"

/*
 * 默认信令地址。末段的 "ipc-demo" 必须和观看页里的 DEFAULT_DEVICE_ID 一致，
 * 两边靠这个约定对上 topic，用户既不用传参也不用在界面上填 id。
 */
#ifndef DEFAULT_SIGNALING_URL
#define DEFAULT_SIGNALING_URL "mqtts://broker.emqx.io:8883/public/ipc-demo"
#endif
#include "peer.h"

#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>

typedef struct App {
  PeerConnection* pc;
  PeerConnectionState state;

  /* 采集线程与 peer_connection_loop / signaling_loop 不在同一线程，
   * libpeer 的 send_* 不是线程安全的，用这把锁串行化。 */
#if defined(_WIN32)
  CRITICAL_SECTION lock;
#define APP_LOCK(a) EnterCriticalSection(&(a)->lock)
#define APP_UNLOCK(a) LeaveCriticalSection(&(a)->lock)
#else
  pthread_mutex_t lock;
#define APP_LOCK(a) pthread_mutex_lock(&(a)->lock)
#define APP_UNLOCK(a) pthread_mutex_unlock(&(a)->lock)
#endif

  uint64_t frames_sent;
  uint64_t frames_dropped;
  uint64_t audio_packets;
  int signaling_thread_started;
  int sctp_ready;
  int datachannel_opened;

} App;

static volatile int g_running = 1;
static App g_app;

static void sleep_ms(int ms);

/*
 * 信令线程：只跑 peer_signaling_loop()。
 * 它与 peer_connection_loop() 分开，避免 TLS 读超时拖慢 ICE 检查。
 * POSIX 构建下用不兼容的签名，因此仅在 Windows 上启用。
 */
#if defined(_WIN32)
static unsigned __stdcall signaling_thread(void* arg) {
  (void)arg;
  printf("[sig] thread started\n");
  fflush(stdout);
  while (g_running) {
    peer_signaling_loop();
    sleep_ms(1);
  }
  printf("[sig] thread exiting\n");
  fflush(stdout);
  return 0;
}
#endif

#if defined(_WIN32)
static BOOL WINAPI on_console_ctrl(DWORD type) {
  (void)type;
  g_running = 0;
  return TRUE;
}
#else
static void on_signal(int sig) {
  (void)sig;
  g_running = 0;
}
#endif

static void sleep_ms(int ms) {
#if defined(_WIN32)
  Sleep((DWORD)ms);
#else
  usleep(ms * 1000);
#endif
}

/* ------------------------------------------------------------------ 回调 */

static void on_state(PeerConnectionState state, void* userdata) {
  App* app = (App*)userdata;
  app->state = state;
  printf("[pc] state: %s\n", peer_connection_state_to_string(state));
  fflush(stdout);
  /*
   * 浏览器关掉页面后，设备发出的 STUN keepalive 收不到应答，15 秒后进 CLOSED。
   *
   * 这里不退出：IPC 要长期在线。信令层的 offer 分发允许在 CLOSED 状态接受新的
   * offer（src/peer_signaling.c:198），而 peer_connection_set_local_description
   * 在生成新 offer 时会重置候选、DTLS 和 SCTP，所以下一个 viewer 可以直接连上。
   */
}


/*
 * SDP 里带 m=application 还不够：DCEP 的 OPEN 帧必须由一方主动发出，浏览器
 * 才会触发 ondatachannel。libpeer 始终是 offerer，所以由我们在这里开通道。
 *
 * 触发点用 sctp_ready（SCTP 关联真正 open 的回调），而不是
 * state == CONNECTED：ICE/DTLS 完成后 PC 状态就变成 connected 了，但 SCTP
 * 的 COOKIE 交换还没走完，此时 create_datachannel 会连续失败好几次。
 *
 * stream id 用 1 而不是默认的 0：peer_connection_set_local_description 在
 * SDP_TYPE_OFFER 时把本端定为 DTLS server（src/peer_connection.c:469），而
 * RFC 8832 §6 规定 DTLS client 用偶数、server 用奇数 stream id。用 0 会和
 * 浏览器自己保留的 0 号通道撞车，浏览器就不会触发 ondatachannel。
 */
static void maybe_open_datachannel(App* app) {
  if (app->datachannel_opened || !app->sctp_ready) return;

  APP_LOCK(app);
  if (peer_connection_create_datachannel_sid(app->pc, DATA_CHANNEL_RELIABLE, 0, 0,
                                             "ipc", "ipc", 1) >= 0) {
    app->datachannel_opened = 1;
    printf("[dc] create_datachannel(\"ipc\", sid=1) sent\n");
    fflush(stdout);
  }
  APP_UNLOCK(app);
}

static void on_dc_open(void* userdata) {
  App* app = (App*)userdata;
  app->sctp_ready = 1;
  printf("[dc] open\n");
  fflush(stdout);
}


static void on_dc_close(void* userdata) {
  (void)userdata;
  printf("[dc] closed\n");
  fflush(stdout);
}

static void on_dc_message(char* msg, size_t len, void* userdata, uint16_t sid) {
  App* app = (App*)userdata;
  printf("[dc] sid=%u %.*s\n", sid, (int)len, msg);
  fflush(stdout);

  /* 网页可以发指令过来，这里只实现一个最简单的码率/帧率查询。 */
  if (len >= 5 && memcmp(msg, "stats", 5) == 0) {
    char reply[128];
    snprintf(reply, sizeof(reply), "{\"frames\":%" PRIu64 ",\"audio\":%" PRIu64 "}",
             app->frames_sent, app->audio_packets);
    APP_LOCK(app);
    peer_connection_datachannel_send(app->pc, reply, strlen(reply));
    APP_UNLOCK(app);
  }
}

/* 采集线程回调：拿到一帧 Annex-B 就交给 libpeer 打包成 RTP。 */
static void on_video(uint8_t* data, size_t size, int keyframe, void* userdata) {
  App* app = (App*)userdata;
  int ret;

  if (app->state != PEER_CONNECTION_CONNECTED) {
    app->frames_dropped++;
    return;
  }

  APP_LOCK(app);
  ret = peer_connection_send_video(app->pc, data, size);
  APP_UNLOCK(app);

  if (ret == 0) {
    app->frames_sent++;
    if (keyframe) {
      printf("[vid] keyframe %zu bytes\n", size);
      fflush(stdout);
    }
  } else {
    app->frames_dropped++;
  }
}

static void on_audio(uint8_t* data, size_t size, void* userdata) {
  App* app = (App*)userdata;

  if (app->state != PEER_CONNECTION_CONNECTED) return;

  APP_LOCK(app);
  peer_connection_send_audio(app->pc, data, size);
  APP_UNLOCK(app);
  app->audio_packets++;
}

/* --------------------------------------------------------------- 设备枚举 */

static int list_devices(void) {
  /* dshow 是 avdevice 里的设备，必须先注册才能被 av_find_input_format 找到。 */
  avdevice_register_all();

  printf("Listing capture devices (ffmpeg prints them on the console):\n\n");
  fflush(stdout);
  {
    AVFormatContext* fmt = NULL;
    AVDictionary* opts = NULL;
    const AVInputFormat* ifmt = av_find_input_format("dshow");
    if (ifmt == NULL) {
      fprintf(stderr, "dshow input not available in this ffmpeg build\n");
      return 1;
    }
    av_dict_set(&opts, "list_devices", "true", 0);
    avformat_open_input(&fmt, "video=dummy", ifmt, &opts);
    if (fmt) avformat_close_input(&fmt);
    av_dict_free(&opts);
  }
  return 0;
}

/* ------------------------------------------------------------------- main */

static void usage(const char* prog) {
  fprintf(stderr,
          "usage: %s [options]\n"
          "\n"
          "  不带任何参数即可运行，默认信令:\n"
          "    " DEFAULT_SIGNALING_URL "\n"
          "\n"
          "  -u <url>       mqtts://<broker>:<port>/public/<id>  (optional)\n"
          "  -t <token>     base64(user:password) for the broker, optional\n"
          "  -W <width>     capture width  (default 640)\n"
          "  -H <height>    capture height (default 480)\n"
          "  -f <fps>       frame rate     (default 15)\n"
          "  -b <kbps>      video bitrate  (default 1500)\n"
          "  -g <frames>    keyframe interval (default = fps)\n"
          "  -d <name>      video device name (default: first available)\n"
          "  -a <name>      audio device name (default: first available)\n"
          "  --no-audio     disable audio capture\n"
          "  --sw-encode    force libx264 instead of the hardware encoder\n"
          "  --list         list capture devices and exit\n",
          prog);
}

int main(int argc, char* argv[]) {
  const char* url = NULL;
  const char* token = NULL;
  DshowConfig src_cfg;
  PeerConfiguration pc_cfg;
  int i;

  /* 输出重定向到文件时 stdout 是全缓冲，进程被强杀会丢掉日志。 */
  setvbuf(stdout, NULL, _IONBF, 0);
  setvbuf(stderr, NULL, _IONBF, 0);

  memset(&src_cfg, 0, sizeof(src_cfg));
  src_cfg.width = 640;
  src_cfg.height = 480;
  src_cfg.fps = 15;
  src_cfg.video_bitrate = 1500000;
  src_cfg.audio_enabled = 1;

  for (i = 1; i < argc; i++) {
    if (strcmp(argv[i], "-u") == 0 && i + 1 < argc) {
      url = argv[++i];
    } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
      token = argv[++i];
    } else if (strcmp(argv[i], "-W") == 0 && i + 1 < argc) {
      src_cfg.width = atoi(argv[++i]);
    } else if (strcmp(argv[i], "-H") == 0 && i + 1 < argc) {
      src_cfg.height = atoi(argv[++i]);
    } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
      src_cfg.fps = atoi(argv[++i]);
    } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
      src_cfg.video_bitrate = atoi(argv[++i]) * 1000;
    } else if (strcmp(argv[i], "-g") == 0 && i + 1 < argc) {
      src_cfg.video_gop = atoi(argv[++i]);
    } else if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
      src_cfg.video_device = argv[++i];
    } else if (strcmp(argv[i], "-a") == 0 && i + 1 < argc) {
      src_cfg.audio_device = argv[++i];
    } else if (strcmp(argv[i], "--no-audio") == 0) {
      src_cfg.audio_enabled = 0;
    } else if (strcmp(argv[i], "--sw-encode") == 0) {
      src_cfg.hw_encoder = "libx264";
    } else if (strcmp(argv[i], "--list") == 0) {
      return list_devices();
    } else {
      usage(argv[0]);
      return 2;
    }
  }

  /*
   * 不给 -u 时用默认信令地址，和设备 ID 的默认值。
   *
   * 观看页（examples/ipc/web）里写死了同样的 "ipc-demo"，两边约定一致，
   * 所以日常使用不需要传任何参数、也不需要在界面上输入 id：
   *   ipc_demo.exe                       ← 直接跑
   * 页面打开后点「连接」即可。
   *
   * 需要多台设备或换 broker 时再用 -u 指定，例如：
   *   ipc_demo.exe -u mqtts://broker.emqx.io:8883/public/cam2
   */
  if (url == NULL) {
    url = DEFAULT_SIGNALING_URL;
  }

#if defined(_WIN32)
  SetConsoleCtrlHandler(on_console_ctrl, TRUE);
#else
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
#endif

  memset(&g_app, 0, sizeof(g_app));
#if defined(_WIN32)
  InitializeCriticalSection(&g_app.lock);
#else
  pthread_mutex_init(&g_app.lock, NULL);
#endif

  memset(&pc_cfg, 0, sizeof(pc_cfg));
  pc_cfg.video_codec = CODEC_H264;
  pc_cfg.audio_codec = src_cfg.audio_enabled ? CODEC_PCMA : CODEC_NONE;
  pc_cfg.datachannel = DATA_CHANNEL_STRING;
  pc_cfg.user_data = &g_app;

  /*
   * IPC_TEST_NO_PEER=1 只启动采集，不碰 libpeer。
   * 用来隔离判断采集问题是否由 libpeer（Winsock / TLS）引起。
   */
  if (getenv("IPC_TEST_NO_PEER")) {
    printf("[cap] capture-only mode (libpeer disabled)\n");
    fflush(stdout);
    if (dshow_source_start(&src_cfg, on_video, on_audio, &g_app) != 0) {
      fprintf(stderr, "capture failed to start\n");
      return 1;
    }
    printf("[cap] encoder: %s\n", dshow_source_encoder_name());
    fflush(stdout);
    sleep_ms(15000);
    {
      uint64_t f = 0, b = 0;
      dshow_source_stats(&f, &b);
      printf("[cap] frames=%" PRIu64 " bytes=%" PRIu64 "\n", f, b);
    }
    dshow_source_stop();
    return 0;
  }

  if (peer_init() != 0) {
    fprintf(stderr, "peer_init failed\n");
    return 1;
  }

  g_app.pc = peer_connection_create(&pc_cfg);
  if (g_app.pc == NULL) {
    fprintf(stderr, "peer_connection_create failed\n");
    peer_deinit();
    return 1;
  }

  peer_connection_oniceconnectionstatechange(g_app.pc, on_state);
  peer_connection_ondatachannel(g_app.pc, on_dc_message, on_dc_open, on_dc_close);

  printf("[sig] connecting to %s\n", url);
  fflush(stdout);
  if (peer_signaling_connect(url, token, g_app.pc) != 0) {
    fprintf(stderr, "peer_signaling_connect failed\n");
    peer_connection_destroy(g_app.pc);
    peer_deinit();
    return 1;
  }

  printf("[cap] starting capture %dx%d @%dfps, %d kbps\n",
         src_cfg.width, src_cfg.height, src_cfg.fps, src_cfg.video_bitrate / 1000);
  fflush(stdout);
  if (dshow_source_start(&src_cfg, on_video, on_audio, &g_app) != 0) {
    fprintf(stderr, "capture failed to start\n");
    peer_signaling_disconnect();
    peer_connection_destroy(g_app.pc);
    peer_deinit();
    return 1;
  }

  printf("[cap] encoder: %s\n", dshow_source_encoder_name());
  printf("[run] open the viewer page and press Connect\n");
  printf("[run]   http://127.0.0.1:8801/   (serve examples/ipc/web on port 8801)\n");
  fflush(stdout);

  /*
   * 信令单独一个线程。
   *
   * peer_signaling_loop() 内部是 MQTT_ProcessLoop，它调用 TLS 读，没有数据时
   * 会等 CONFIG_TLS_READ_TIMEOUT（默认 3 秒）才返回。如果它和
   * peer_connection_loop() 串在同一个循环里，ICE 的连通性检查（要求每
   * AGENT_CONNCHECK_PERIOD=100ms 发一个 STUN 包）就完全被打断，连接永远
   * 停在 checking。
   */
#if defined(_WIN32)
  {
    HANDLE h = CreateThread(NULL, 0, signaling_thread, NULL, 0, NULL);
    if (h != NULL) {
      g_app.signaling_thread_started = 1;
      printf("[sig] signaling thread created\n");
    } else {
      printf("[sig] CreateThread FAILED: %lu\n", (unsigned long)GetLastError());
    }
    fflush(stdout);
  }
#endif

  while (g_running) {
    peer_connection_loop(g_app.pc);
    maybe_open_datachannel(&g_app);
    sleep_ms(1);
  }

  printf("\n[run] shutting down\n");
  dshow_source_stop();

  {
    uint64_t f = 0, b = 0;
    dshow_source_stats(&f, &b);
    printf("[run] video frames=%" PRIu64 " bytes=%" PRIu64 " audio packets=%" PRIu64
           " dropped=%" PRIu64 "\n",
           f, b, g_app.audio_packets, g_app.frames_dropped);
  }

  peer_signaling_disconnect();
  peer_connection_destroy(g_app.pc);
  peer_deinit();
  return 0;
}
