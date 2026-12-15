/*
 * Signaling + DataChannel harness.
 *
 * Connects to an MQTT signaling endpoint exactly like the examples do, but
 * without any media: no codecs are configured, so the only thing on the wire is
 * SDP, ICE and SCTP. That makes it usable as a device stand-in for the browser
 * test page in examples/web/, and as a regression test for the signaling layer.
 *
 * Usage:
 *   test_signaling <url> [token] [label]
 *
 *   url    mqtt://host:port/topic/path  or  mqtts://host:port/topic/path
 *   token  base64(user:password), optional
 *   label  text answered to an incoming "ping" (default "pong")
 *
 * It runs until the peer connection reports CLOSED/FAILED or the process is
 * interrupted.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <signal.h>
#include <unistd.h>
#endif

#include "peer.h"

static volatile int g_running = 1;
static PeerConnection* g_pc = NULL;
static const char* g_reply = "pong";

static void sleep_ms(int ms) {
#if defined(_WIN32)
  Sleep((DWORD)ms);
#else
  usleep(ms * 1000);
#endif
}

static void on_state(PeerConnectionState state, void* user_data) {
  (void)user_data;
  printf("[state] %s\n", peer_connection_state_to_string(state));
  fflush(stdout);
  if (state == PEER_CONNECTION_FAILED || state == PEER_CONNECTION_CLOSED) {
    g_running = 0;
  }
}

static void on_open(void* user_data) {
  (void)user_data;
  printf("[dc] open\n");
  fflush(stdout);
}

static void on_close(void* user_data) {
  (void)user_data;
  printf("[dc] closed\n");
  fflush(stdout);
}

static void on_message(char* msg, size_t len, void* user_data, uint16_t sid) {
  (void)user_data;
  printf("[dc] sid=%u len=%zu: %.*s\n", sid, len, (int)len, msg);
  fflush(stdout);

  if (len == 4 && memcmp(msg, "ping", 4) == 0) {
    printf("[dc] replying \"%s\"\n", g_reply);
    fflush(stdout);
    peer_connection_datachannel_send(g_pc, (char*)g_reply, strlen(g_reply));
  }
}

#if !defined(_WIN32)
static void on_signal(int sig) {
  (void)sig;
  g_running = 0;
}
#else
static BOOL WINAPI on_console_ctrl(DWORD ctrl_type) {
  (void)ctrl_type;
  g_running = 0;
  return TRUE;
}
#endif

static void usage(const char* prog) {
  fprintf(stderr, "usage: %s <mqtt://host:port/topic/path> [token] [reply-label]\n", prog);
}

int main(int argc, char* argv[]) {
  PeerConfiguration config;
  int i;

  if (argc < 2) {
    usage(argv[0]);
    return 2;
  }

  if (argc >= 4) {
    g_reply = argv[3];
  }

#if defined(_WIN32)
  SetConsoleCtrlHandler(on_console_ctrl, TRUE);
#else
  signal(SIGINT, on_signal);
  signal(SIGTERM, on_signal);
#endif

  memset(&config, 0, sizeof(config));
  // A data-only session: no audio/video codec is configured, so no media path
  // is compiled into the SDP and the peer sets up SCTP straight away.
  config.datachannel = DATA_CHANNEL_STRING;

  if (peer_init() != 0) {
    fprintf(stderr, "peer_init failed\n");
    return 1;
  }

  g_pc = peer_connection_create(&config);
  if (g_pc == NULL) {
    fprintf(stderr, "peer_connection_create failed\n");
    peer_deinit();
    return 1;
  }

  peer_connection_oniceconnectionstatechange(g_pc, on_state);
  peer_connection_ondatachannel(g_pc, on_message, on_open, on_close);

  printf("[sig] connecting to %s\n", argv[1]);
  fflush(stdout);
  if (peer_signaling_connect(argv[1], argc >= 3 ? argv[2] : NULL, g_pc) != 0) {
    fprintf(stderr, "peer_signaling_connect failed\n");
    peer_connection_destroy(g_pc);
    peer_deinit();
    return 1;
  }

  for (i = 0; g_running; i++) {
    if (i < 6) { printf("[tr] iter=%d before sig_loop\n", i); fflush(stdout); }
    peer_signaling_loop();
    if (i < 6) { printf("[tr] iter=%d after sig_loop\n", i); fflush(stdout); }
    peer_connection_loop(g_pc);
    if (i < 6) { printf("[tr] iter=%d after pc_loop\n", i); fflush(stdout); }
    /*
     * Print a heartbeat so it is visible whether the loop keeps running: a
     * blocking transport read would freeze signalling while the peer connection
     * is still idle, which is otherwise indistinguishable from "no messages".
     */
    if ((i % 5000) == 0) {
      printf("[hb] iter=%d state=%s\n", i, peer_connection_state_to_string(peer_connection_get_state(g_pc)));
      fflush(stdout);
    }
    sleep_ms(1);
  }

  printf("[sig] shutting down after %d iterations\n", i);
  peer_signaling_disconnect();
  peer_connection_destroy(g_pc);
  peer_deinit();
  return 0;
}
