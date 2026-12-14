#include <srtp2/srtp.h>
#include <stdio.h>
#include <stdlib.h>

#include "compat.h"
#include "peer.h"
#include "sctp.h"
#include "socket.h"
#include "utils.h"

int peer_init() {
  if (socket_global_init() != 0) {
    LOGE("socket subsystem init failed");
    return -1;
  }

  if (srtp_init() != srtp_err_status_ok) {
    LOGE("libsrtp init failed");
    socket_global_deinit();
    return -1;
  }
  sctp_usrsctp_init();
  return 0;
}

void peer_deinit() {
  srtp_shutdown();
  sctp_usrsctp_deinit();
  socket_global_deinit();
}
