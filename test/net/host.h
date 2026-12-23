/**
 * @file host.h
 * @brief Included before every file when the network code is built for the PC: removes Xtensa assembly.
 * @author Érick Radmann
 */
#pragma once
/* the system headers use both words, so they come first */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define __asm__
#define volatile(...) do {} while (0)
