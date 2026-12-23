/**
 * @file bluetoothModule.h
 * @brief What radioModule.c puts in the table of functions for the kernel (documented in bluetoothModule.c).
 * @author Érick Radmann
 */
#pragma once
#include <stdint.h>

/** Functions of the kernel, which use the CALL0 ABI; the layout must match net/bluetoothController.cpp. */
struct KernelServices {
    void* semaphoreCreate; /* (limit, initial) */
    void* semaphoreDelete; /* (semaphore) */
    void* semaphoreTake;   /* (semaphore, milliseconds) */
    void* semaphoreGive;   /* (semaphore) */
    void* taskCreate;      /* (function, argument, stack bytes, name) */
    void* taskDelete;      /* (task or 0) */
    void* allocate;        /* (bytes) */
    void* release;         /* (pointer) */
    void* attach;          /* (line, function, argument) */
    void* enable;          /* (mask of lines) */
    void* raise;           /* (line) */
    void* received;        /* (packet, length) */
};

/** Packet to send. */
struct Packet {
    uint8_t* data;
    uint32_t length;
};

int bluetoothStart(const struct KernelServices* given);
int bluetoothStop(int unused);
int bluetoothSend(struct Packet* p);
