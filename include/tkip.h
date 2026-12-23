/**
 * @file tkip.h
 * @brief TKIP decryption, for the broadcasts of networks that still use it.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

#define TKIP_KEY_SIZE     32u
#define TKIP_TRAILER_SIZE 12u /* MAC and checksum */

/**
 * @brief Decrypts and checks a TKIP frame.
 *
 * TKIP is weak: Morley only accepts it for broadcasts, never for its own traffic
 * @param key 16 bytes for encryption and 16 for authentication
 * @param number packet number
 * @param transmitter address of the access point
 * @param destination address of the receiver
 * @param source address of the original sender
 * @param data contents and trailer; decrypted in place
 * @param length content bytes, without the trailer
 * @return false if the frame is not authentic
 * @author Érick Radmann
 */
bool tkipOpen(const u8 key[TKIP_KEY_SIZE], u64 number, const u8 transmitter[6], const u8 destination[6],
              const u8 source[6], u8* data, u32 length);
