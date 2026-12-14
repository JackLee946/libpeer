/*
 * End-to-end loopback test for the peer connection state machine.
 *
 * Two PeerConnections run in their own threads and exchange SDP directly. That
 * exercises the full stack -- ICE connectivity checks, DTLS handshake with
 * fingerprint verification, SRTP key derivation and SCTP association -- with
 * host candidates only, so no STUN/TURN server and no external network are
 * needed. This makes it usable as a self-contained regression test on Windows,
 * Linux and macOS.
 *
 * Each peer needs its own thread because the DTLS handshake blocks inside the
 * receive callback until a record arrives.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

#include "peer.h"

#define MAX_ITERATIONS 4000
#define DATACHANNEL_LABEL "libpeer-loopback"
#define OFFER_MESSAGE "ping-from-offerer"
#define ANSWER_MESSAGE "pong-from-answerer"

typedef struct TestState {
  PeerConnection* offerer;
  PeerConnection* answerer;

  volatile int stop;
  volatile int offerer_connected;
  volatile int answerer_connected;
  volatile int offerer_got_message;
  volatile int answerer_got_message;
  volatile int datachannel_requested;
} TestState;

/* --- small threading shim ------------------------------------------------ */

#if defined(_WIN32)

typedef HANDLE test_thread_t;

static void sleep_ms(int ms) {
  Sleep((DWORD)ms);
}

static int thread_start(test_thread_t* thread, unsigned(__stdcall* fn)(void*), void* arg) {
  *thread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)fn, arg, 0, NULL);
  return *thread != NULL ? 0 : -1;
}

static void thread_join(test_thread_t thread) {
  WaitForSingleObject(thread, INFINITE);
  CloseHandle(thread);
}

#else

typedef pthread_t test_thread_t;

static void sleep_ms(int ms) {
  usleep(ms * 1000);
}

static int thread_start(test_thread_t* thread, void* (*fn)(void*), void* arg) {
  return pthread_create(thread, NULL, fn, arg);
}
static void thread_join(test_thread_t thread) {
  pthread_join(thread, NULL);
}

#endif

/* --- callbacks ----------------------------------------------------------- */

static void on_offerer_state(PeerConnectionState state, void* user_data) {
  TestState* test = (TestState*)user_data;
  test->offerer_connected = (state == PEER_CONNECTION_CONNECTED);
  printf("offerer state: %s\n", peer_connection_state_to_string(state));
}

static void on_answerer_state(PeerConnectionState state, void* user_data) {
  TestState* test = (TestState*)user_data;
  test->answerer_connected = (state == PEER_CONNECTION_CONNECTED);
  printf("answerer state: %s\n", peer_connection_state_to_string(state));
}

static void on_offerer_message(char* msg, size_t len, void* userdata, uint16_t sid) {
  TestState* test = (TestState*)userdata;
  printf("offerer received: %.*s\n", (int)len, msg);
  if (len == strlen(ANSWER_MESSAGE) && memcmp(msg, ANSWER_MESSAGE, len) == 0) {
    test->offerer_got_message = 1;
  }
}

static void on_answerer_message(char* msg, size_t len, void* userdata, uint16_t sid) {
  TestState* test = (TestState*)userdata;
  printf("answerer received: %.*s\n", (int)len, msg);
  if (len == strlen(OFFER_MESSAGE) && memcmp(msg, OFFER_MESSAGE, len) == 0) {
    test->answerer_got_message = 1;
  }
}

/* --- peer loop ----------------------------------------------------------- */

static void peer_loop(PeerConnection* pc) {
  while (peer_connection_get_state(pc) != PEER_CONNECTION_CLOSED) {
    peer_connection_loop(pc);
    sleep_ms(1);
  }
}

#if defined(_WIN32)
static unsigned __stdcall offerer_thread(void* arg) {
  peer_loop((PeerConnection*)arg);
  return 0;
}

static unsigned __stdcall answerer_thread(void* arg) {
  peer_loop((PeerConnection*)arg);
  return 0;
}
#else
static void* offerer_thread(void* arg) {
  peer_loop((PeerConnection*)arg);
  return NULL;
}

static void* answerer_thread(void* arg) {
  peer_loop((PeerConnection*)arg);
  return NULL;
}
#endif

int main(void) {
  TestState test;
  PeerConfiguration config;
  const char* offer;
  const char* answer;
  test_thread_t offerer_handle, answerer_handle;
  int i;
  int result = 1;

  memset(&test, 0, sizeof(test));
  memset(&config, 0, sizeof(config));
  config.datachannel = DATA_CHANNEL_STRING;
  config.user_data = &test;

  if (peer_init() != 0) {
    fprintf(stderr, "peer_init failed\n");
    return 1;
  }

  test.offerer = peer_connection_create(&config);
  test.answerer = peer_connection_create(&config);
  if (test.offerer == NULL || test.answerer == NULL) {
    fprintf(stderr, "peer_connection_create failed\n");
    peer_deinit();
    return 1;
  }

  peer_connection_oniceconnectionstatechange(test.offerer, on_offerer_state);
  peer_connection_oniceconnectionstatechange(test.answerer, on_answerer_state);
  peer_connection_ondatachannel(test.offerer, on_offerer_message, NULL, NULL);
  peer_connection_ondatachannel(test.answerer, on_answerer_message, NULL, NULL);

  offer = peer_connection_create_offer(test.offerer);
  if (offer == NULL) {
    fprintf(stderr, "create_offer failed\n");
    goto cleanup;
  }
  peer_connection_set_remote_description(test.answerer, offer, SDP_TYPE_OFFER);

  answer = peer_connection_create_answer(test.answerer);
  if (answer == NULL) {
    fprintf(stderr, "create_answer failed\n");
    goto cleanup;
  }
  peer_connection_set_remote_description(test.offerer, answer, SDP_TYPE_ANSWER);

  if (thread_start(&offerer_handle, offerer_thread, test.offerer) != 0 ||
      thread_start(&answerer_handle, answerer_thread, test.answerer) != 0) {
    fprintf(stderr, "failed to start peer threads\n");
    goto cleanup;
  }

  for (i = 0; i < MAX_ITERATIONS; i++) {
    if (test.offerer_connected && test.answerer_connected && !test.datachannel_requested) {
      peer_connection_create_datachannel(test.offerer, DATA_CHANNEL_RELIABLE, 0, 0, DATACHANNEL_LABEL, "loopback");
      test.datachannel_requested = 1;
    }

    if (test.datachannel_requested && !test.answerer_got_message) {
      peer_connection_datachannel_send(test.offerer, OFFER_MESSAGE, strlen(OFFER_MESSAGE));
    }

    if (test.answerer_got_message && !test.offerer_got_message) {
      peer_connection_datachannel_send(test.answerer, ANSWER_MESSAGE, strlen(ANSWER_MESSAGE));
    }

    if (test.offerer_got_message && test.answerer_got_message) {
      result = 0;
      break;
    }

    sleep_ms(1);
  }

  printf("\niterations: %d\n", i);
  printf("offerer connected: %d, answerer connected: %d\n", test.offerer_connected, test.answerer_connected);
  printf("offerer got message: %d, answerer got message: %d\n", test.offerer_got_message, test.answerer_got_message);

  if (result == 0) {
    printf("PASS\n");
  } else {
    printf("FAIL\n");
  }

  /* Stop the peer threads before tearing the connections down. */
  peer_connection_close(test.offerer);
  peer_connection_close(test.answerer);
  thread_join(offerer_handle);
  thread_join(answerer_handle);

cleanup:
  peer_connection_destroy(test.offerer);
  peer_connection_destroy(test.answerer);
  peer_deinit();
  return result;
}
