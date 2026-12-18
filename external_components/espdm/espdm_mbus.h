/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 Dragos Poenaru (robotechnology1977)
 *
 * HDLC framing constants (IEC 62056-46)
 * Replaces the original M-Bus framing; the Landis+Gyr E450 at Energienetz
 * Steiermark uses HDLC over M-Bus physical layer, not plain M-Bus telegrams.
 *
 *  Frame layout:
 *    7E  A0 <len_hi:4|0x8> <len_lo>  <dst_addr...>  <src_addr...>
 *    <ctrl>  <HCS_lo> <HCS_hi>
 *    [E6 E7 00]          <- LLC PDU header (3 bytes, present when ctrl & 0x01 == 0)
 *    [E0 <blk_ctrl> <blk_num_hi> <blk_num_lo> <blk_len_hi> <blk_len_lo>]
 *                        <- GBT header (6 bytes), tag 0xE0
 *    <payload ...>
 *    <FCS_lo> <FCS_hi>
 *    7E
 */

static const uint8_t HDLC_FLAG = 0x7E;
static const uint8_t HDLC_LLC_TAG = 0xE6;  // first byte of LLC PDU
static const uint8_t HDLC_LLC_RESP = 0xE7; // LLC response byte
static const uint8_t HDLC_LLC_CTRL = 0x00; // LLC control byte

static const uint8_t GBT_TAG = 0xE0; // General Block Transfer tag

// Minimum number of bytes needed before we can determine frame length
static const int HDLC_MIN_HEADER = 3; // 7E A0 <len_hi> <len_lo> …

// Maximum total wire bytes for a single HDLC frame (Segmented GBT blocks ≤ 255 payload)
static const int HDLC_MAX_FRAME_BYTES = 512;
