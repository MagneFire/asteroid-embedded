/* unistd.h has a reboot of its own on macOS. */
#ifndef SIM_POSIX_H
#define SIM_POSIX_H
#define reboot host_reboot
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#undef reboot
#endif
