//
// rrserver/au.pipe.c: Pipe/socket interface for audio samples
//    This is part of rustyrig-fw.
// https://github.com/pripyatautomations/rustyrig-fw
//
// SPDX-License-Identifier: GPL-2.0-only
//
// Here we deal with common GUI operations between HMI and framebuffer
//
#include <stddef.h>
#include <stdarg.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <unistd.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <errno.h>
#include <stdio.h>
#include <sys/un.h>
#include <fcntl.h>
#include <librustyaxe/core.h>
#include <librrprotocol/rrprotocol.h>
#include <rrserver/au.h>
#include <rrserver/au.pipe.h>
#include <fwdsp/fwdsp-shared.h>

bool pipe_init(rr_au_pipe_device_t *device, const char *pipe_name) {
   if (!device || !pipe_name) {
      return true;
   }
   device->pipe_fd = open(pipe_name, O_RDWR);

   return device->pipe_fd >= 0;
}

bool pipe_write_samples(rr_au_pipe_device_t *device, const void *samples, size_t size) {
   if (!device || !samples || size <= 0) {
      return true;
   }

   return (write(device->pipe_fd, samples, size) == size);
}

bool pipe_read_samples(rr_au_pipe_device_t *device, void *buffer, size_t size) {
   if (!device || !buffer || size <= 0) {
      return true;
   }

   return read(device->pipe_fd, buffer, size) == size;
}

void pipe_cleanup(rr_au_pipe_device_t *device) {
   if (!device) {
      return;
   }

   if (device->pipe_fd >= 0) {
      close(device->pipe_fd);
   }
}

rr_au_backend_interface_t au_backend_pipe = {
   .backend_type = AU_BACKEND_PIPE,
   //    .init = pipe_init,
   //    .write_samples = pipe_write_samples,
   //    .read_samples = pipe_read_samples,
   //    .cleanup = pipe_cleanup
};

///////////////////
// Audio Sockets //
///////////////////
static char *rx_socket_path;

int rx_server_fd = -1;
int rx_client_fd = -1;

static int au_start_listener(const char *path) {
   if (!path) {
      return -1;
   }
   struct sockaddr_un addr = {0};
   int fd;

   fd = socket(AF_UNIX, SOCK_STREAM, 0);

   if (fd < 0) {
      Log(LOG_WARN,"au","Cannot create fwdsp audio UNIX socket '%s': %s",path,strerror(errno));
      return -1;
   }
   unlink(path);

   addr.sun_family = AF_UNIX;
   strlcpy(addr.sun_path, path, sizeof(addr.sun_path));

   if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
      Log(LOG_WARN,"au","Cannot bind fwdsp audio UNIX socket '%s': %s",path,strerror(errno));
      close(fd);

      return -1;
   }

   if (listen(fd, 5) < 0) {
      Log(LOG_WARN,"au","Cannot listen on fwdsp audio UNIX socket '%s': %s",path,strerror(errno));
      close(fd);

      return -1;
   }

   // Make the socket non-blocking
   if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
      Log(LOG_WARN,"au","Cannot make fwdsp audio socket '%s' nonblocking: %s",path,strerror(errno));
      close(fd);

      return -1;
   }
   Log(LOG_INFO, "au", "fwdsp audio UNIX socket listening at %s", path);

   return fd;
}

void close_client(void) {
   if (rx_client_fd >= 0) {
      close(rx_client_fd);
      rx_client_fd = -1;
   }
}

void close_server(void) {
   if (rx_server_fd >= 0) {
      close(rx_server_fd);
      rx_server_fd = -1;
      unlink(rx_socket_path);
   }
}

void au_unix_socket_init(void) {
   const char *home = getenv("HOME");

   if (!home || !*home) {
      Log(LOG_WARN, "au", "HOME is not set; cannot create audio socket in HOME/dev");

      return;
   }
   char *dir = g_strdup_printf("%s/dev", home);

   if (g_mkdir_with_parents(dir, 0755)) {
      Log(LOG_WARN, "au", "Cannot create audio socket directory %s: %s", dir, strerror(errno));
      g_free(dir);

      return;
   }

   if (!rx_socket_path) {
      rx_socket_path = g_build_filename(dir, "fwdsp.rx.sock", NULL);
   }
   g_free(dir);
   rx_server_fd = au_start_listener(rx_socket_path);

   if (rx_server_fd < 0) {
      Log(LOG_WARN, "au", "fwdsp audio socket listener unavailable at %s; local fwdsp RX will not connect",rx_socket_path);
   }
}

void au_unix_socket_cleanup(void) {
   close_client();
   close_server();
}

void au_unix_socket_poll(void) {
   // Accept new connections if any
   int client_fd = accept(rx_server_fd, NULL, NULL);

   if (client_fd >= 0) {
      Log(LOG_INFO, "audio", "fwdsp connected on UNIX socket (fd=%d)", client_fd);

      // Set non-blocking for client socket
      fcntl(client_fd, F_SETFL, O_NONBLOCK);
      rx_client_fd = client_fd;

      return; // accept one connection per poll, or loop if you want multiple
   } else if (errno != EAGAIN) {
      perror("accept");
   }

   if (rx_client_fd < 0) {
      // No connected client
      return;
   }
   // Read from the client socket
   uint8_t buf[800];
   ssize_t n = read(rx_client_fd, buf, sizeof(buf));

   if (n > 0) {
      // XXX: We need to find the channel ID associated with the connection
      // XXX: Then send it using void au_send_to_ws(const void *data, size_t len, int
      // channel) {
      //
      //      Log(LOG_DEBUG, "audio", "Read %zd bytes from UNIX socket client (fd=%d)", n,
      // rx_client_fd);
      //      broadcast_audio_to_ws_clients(buf, n);
   } else if (n == 0) {
      // Client closed connection
      Log(LOG_INFO, "au", "fwdsp disconnected (fd=%d)", rx_client_fd);
      close(rx_client_fd);
      rx_client_fd = -1;
   } else if (n < 0) {
      if (errno == EAGAIN) {
         // No data available, not an error
         return;
      }
      // Real error reading
      Log(LOG_WARN, "au", "fwdsp read error on UNIX socket client (fd=%d), closing. error %d:%s", rx_client_fd, errno, strerror(errno));
      close(rx_client_fd);
      rx_client_fd = -1;
   }
}
