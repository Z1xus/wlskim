#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char **argv) {
  const char *usage = "usage: wlskim [next|prev|toggle|quit]\n";
  if (argc > 2) {
    fputs(usage, stderr);
    return 2;
  }
  char cmd = 'n';
  if (argc > 1) {
    if (strcmp(argv[1], "next") == 0) {
      cmd = 'n';
    } else if (strcmp(argv[1], "prev") == 0) {
      cmd = 'p';
    } else if (strcmp(argv[1], "toggle") == 0) {
      cmd = 't';
    } else if (strcmp(argv[1], "quit") == 0) {
      cmd = 'q';
    } else {
      if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0) {
        fputs(usage, stdout);
        return 0;
      }
      fputs(usage, stderr);
      return 2;
    }
  }

  const char *runtime = getenv("XDG_RUNTIME_DIR");
  const char *display = getenv("WAYLAND_DISPLAY");
  if (!runtime || !*runtime) {
    return 1;
  }
  if (!display || !*display) {
    display = "wayland-0";
  }

  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/wlskim-%s.sock", runtime, display);
  if (n <= 0 || (size_t)n >= sizeof(addr.sun_path)) {
    return 1;
  }

  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) {
    return 1;
  }
  ssize_t nbytes;
  do {
    nbytes = sendto(fd, &cmd, 1, 0, (struct sockaddr *)&addr, sizeof(addr));
  } while (nbytes < 0 && errno == EINTR);
  if (nbytes < 0)
    perror("wlskim");
  close(fd);
  return nbytes != 1;
}
