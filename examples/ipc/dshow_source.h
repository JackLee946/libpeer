/*
 * dshow_source — USB 摄像头与麦克风采集，经 ffmpeg 编码为 libpeer 需要的格式。
 *
 * 视频: dshow 采集 -> h264_mf (Media Foundation，Intel 上即 Quick Sync 硬编)
 *       输出 Annex-B，SPS/PPS 由 x264 参数 repeat-headers 语义保证每个 IDR 前重发，
 *       因为浏览器中途加入时需要参数集。
 * 音频: dshow 采集 -> swresample 重采样到 8kHz 单声道 s16 -> G.711 A-law
 *
 * 两个采集器各跑一个线程，通过回调把数据交给调用方。回调在采集线程上执行，
 * 调用方需要保证线程安全（libpeer 的 send_* 不是线程安全的）。
 */

#ifndef DSHOW_SOURCE_H_
#define DSHOW_SOURCE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DshowConfig {
  const char* video_device;   /* 为空则用第一个摄像头 */
  const char* audio_device;   /* 为空则用第一个麦克风 */
  int width;
  int height;
  int fps;
  int video_bitrate;          /* bps */
  int video_gop;              /* 关键帧间隔（帧数） */
  int audio_enabled;
  const char* hw_encoder;     /* "h264_mf" 或 "libx264"；为空则自动挑选 */
} DshowConfig;

/* 视频回调: 一段 Annex-B 数据，可能包含多个 NALU（含 SPS/PPS） */
typedef void (*DshowVideoFn)(uint8_t* data, size_t size, int keyframe, void* userdata);

/* 音频回调: 一段 G.711 A-law，20ms 一包（160 字节） */
typedef void (*DshowAudioFn)(uint8_t* data, size_t size, void* userdata);

int dshow_source_start(const DshowConfig* config,
                       DshowVideoFn on_video,
                       DshowAudioFn on_audio,
                       void* userdata);

void dshow_source_stop(void);

/* 已编码的视频帧/字节计数，用于状态显示 */
void dshow_source_stats(uint64_t* frames, uint64_t* bytes);

/* 返回实际使用的编码器名，便于确认是否真的走了硬编 */
const char* dshow_source_encoder_name(void);

#ifdef __cplusplus
}
#endif

#endif  /* DSHOW_SOURCE_H_ */
