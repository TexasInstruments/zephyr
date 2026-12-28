# Copyright (c) 2026 Texas Instruments Incorporated
# SPDX-License-Identifier: Apache-2.0

config WISUN_RCP_HOST_MT_MSG_SIZE
	int "MT message buffer size (bytes)"
	default 2064
	range 2061 65535
	help
	  Every MT frame to or from the RCP (header, payload and FCS) must fit.
	  The size is set by received frames, not by CONFIG_WISUN_RCP_HOST_PHY_MTU:
	  a neighbour (the border router) may send any 802.15.4g PSDU up to
	  2047 bytes, and the RCP forwards it as DATA_IND = 8 fixed bytes +
	  PSDU, framed as MT (5 header + 1 FCS): 6 + 8 + 2047 = 2061 bytes.
	  A smaller buffer drops large unicast frames ("MT rx frame of N bytes
	  exceeds buffer").

config WISUN_RCP_HOST_MT_MSG_COUNT
	int "Number of full-size MT message buffers"
	default 4
	range 2 64
	help
	  Buffers of WISUN_RCP_HOST_MT_MSG_SIZE bytes for data frames in both
	  directions. Frames that fit a small buffer do not use them unless
	  the small buffers ran out.

config WISUN_RCP_HOST_MT_SMALL_MSG_SIZE
	int "Small MT message buffer size (bytes)"
	default 64
	range 16 512
	help
	  Whole-frame size (header, payload and FCS) of the small buffers.
	  Confirms, responses and attribute sets are a few tens of bytes.

config WISUN_RCP_HOST_MT_SMALL_MSG_COUNT
	int "Number of small MT message buffers"
	default 32
	range 1 128
	help
	  The RCP answers every request with a response and a confirm, and
	  the start-up sequence sends about 40 requests before the stack
	  thread reads the first confirm. With too few buffers the link drops
	  frames ("MT rx: no free message").
