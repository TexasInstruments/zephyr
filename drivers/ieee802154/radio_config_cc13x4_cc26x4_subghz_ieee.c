/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * CC1354P10_1 Sub-1 GHz IEEE 802.15.4 RF command configuration.
 *
 * RF setup/overrides/PA data are taken from the TI generated
 * rfPacketTx_LP_EM_CC1354P10_1_freertos_ticlang configuration (TI SimpleLink SDK).
 * IEEE CSMA/RX_ACK/ED command templates follow the TI OpenThread port (OT-TI).
 */

/* Keep the layout of the RF setup commands and tables below, as in the TI RF examples. */
/* clang-format off */
#include "radio_config_cc13x4_cc26x4_subghz_ieee.h"
#include DeviceFamily_constructPath(rf_patches/rf_patch_cpe_multi_protocol.h)
#include DeviceFamily_constructPath(rf_patches/rf_patch_mce_tweed.h)

/* ********************************************************************************* */
/*   RF Frontend configuration */
/* ********************************************************************************* */
/* RF design based on: LP_EM_CC1354P10_1 */

/* TX Power tables */
/* The RF_TxPowerTable_DEFAULT_PA_ENTRY and RF_TxPowerTable_HIGH_PA_ENTRY macros are */
/* defined in RF.h. */
/* The following arguments are required: */
/* RF_TxPowerTable_DEFAULT_PA_ENTRY(bias, gain, boost, coefficient) */
/* RF_TxPowerTable_HIGH_PA_ENTRY(bias, ibboost, boost, coefficient, ldoTrim) */
/* See the Technical Reference Manual for further details about the "txPower" Command field. */
/* The PA settings require the CCFG_FORCE_VDDR_HH = 0 unless stated otherwise. */

/* 868 MHz, 13 dBm */
RF_TxPowerTable_Entry
txPowerTable_cc13x4_subghz_868_pa13[CC13X4_SUBGHZ_TXPOWERTABLE_868_PA13_SIZE] = {
	{-20, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(21, 3, 0, 0, 3) }, /* 0x0300D5 */
	{-19, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(24, 3, 0, 0, 3) }, /* 0x0300D8 */
	{-18, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(27, 3, 0, 4, 3) }, /* 0x0308DB */
	{-17, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(31, 3, 0, 4, 3) }, /* 0x0308DF */
	{-16, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(15, 3, 0, 4, 2) }, /* 0x0208CF */
	{-15, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(17, 3, 0, 4, 2) }, /* 0x0208D1 */
	{-14, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(47, 3, 0, 4, 3) }, /* 0x0308EF */
	{-13, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(22, 3, 0, 7, 2) }, /* 0x020ED6 */
	{-12, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(25, 3, 0, 7, 2) }, /* 0x020ED9 */
	{-11, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(29, 3, 0, 7, 2) }, /* 0x020EDD */
	{-10, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(33, 3, 0, 11, 2) }, /* 0x0216E1 */
	{-9, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(39, 3, 0, 11, 2) }, /* 0x0216E7 */
	{-8, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(56, 2, 0, 7, 3) }, /* 0x030EB8 */
	{-7, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(19, 3, 0, 14, 1) }, /* 0x011CD3 */
	{-6, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(28, 2, 0, 14, 2) }, /* 0x021C9C */
	{-5, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(33, 2, 0, 14, 2) }, /* 0x021CA1 */
	{-4, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(29, 3, 0, 21, 1) }, /* 0x012ADD */
	{-3, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(35, 3, 0, 25, 1) }, /* 0x0132E3 */
	{-2, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(54, 2, 0, 21, 2) }, /* 0x022AB6 */
	{-1, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(50, 3, 0, 35, 1) }, /* 0x0146F2 */
	{0, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(23, 2, 0, 25, 1) }, /* 0x013297 */
	{1, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(27, 2, 0, 28, 1) }, /* 0x01389B */
	{2, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(37, 1, 0, 35, 2) }, /* 0x024665 */
	{3, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(45, 1, 0, 39, 2) }, /* 0x024E6D */
	{4, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(49, 2, 0, 51, 1) }, /* 0x0166B1 */
	{5, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(17, 1, 0, 28, 1) }, /* 0x013851 */
	{6, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(22, 1, 0, 35, 1) }, /* 0x014656 */
	{7, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(28, 1, 0, 42, 1) }, /* 0x01545C */
	{8, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(37, 1, 0, 56, 1) }, /* 0x017065 */
	{9, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(35, 2, 0, 60, 0) }, /* 0x0078A3 */
	{10, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(14, 1, 0, 32, 0) }, /* 0x00404E */
	{11, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(31, 1, 0, 74, 0) }, /* 0x00945F */
	{12, RF_TxPowerTable_CC13x4Sub1GHz_DEFAULT_PA_ENTRY(51, 0, 0, 95, 0) }, /* 0x00BE33 */
	RF_TxPowerTable_TERMINATION_ENTRY
};

/* 868 MHz, 20 dBm (High PA) */
RF_TxPowerTable_Entry
txPowerTable_cc13x4_subghz_868_pa20[CC13X4_SUBGHZ_TXPOWERTABLE_868_PA20_SIZE] = {
	{14, RF_TxPowerTable_HIGH_PA_ENTRY(13, 0, 0, 28, 0) }, /* 0x00380D */
	{15, RF_TxPowerTable_HIGH_PA_ENTRY(18, 0, 0, 36, 0) }, /* 0x004812 */
	{16, RF_TxPowerTable_HIGH_PA_ENTRY(24, 0, 0, 43, 0) }, /* 0x005618 */
	{17, RF_TxPowerTable_HIGH_PA_ENTRY(28, 0, 0, 51, 2) }, /* 0x02661C */
	{18, RF_TxPowerTable_HIGH_PA_ENTRY(34, 0, 0, 64, 4) }, /* 0x048022 */
	{19, RF_TxPowerTable_HIGH_PA_ENTRY(15, 3, 0, 36, 4) }, /* 0x0448CF */
	{20, RF_TxPowerTable_HIGH_PA_ENTRY(18, 3, 0, 71, 27) }, /* 0x1B8ED2 */
	RF_TxPowerTable_TERMINATION_ENTRY
};


/* TI-RTOS RF Mode Object */
RF_Mode RF_prop_cc13x4_subghz_ieee = {
	.rfMode = RF_MODE_AUTO,
	.cpePatchFxn = &rf_patch_cpe_multi_protocol,
	.mcePatchFxn = &rf_patch_mce_tweed,
	.rfePatchFxn = 0
};

/* Overrides for CMD_RADIO_SETUP_PA */
uint32_t pOverrides_cc13x4_subghz_ieee[] = {
	0x00001047,
	0x0C5CE83B,
	0x4001405D,
	0x081411C1,
	0x004388D3,
	0x000F8883,
	0x3648004B,
	0x151F6078,
	0x004388D3,
	0x50884446,
	0x0020609C,
	0x00FC88A3,
	0x7D1F0002,
	0xC0080021,
	0x0010003D,
	0x00000000,
	0x40064041,
	0x00000000,
	0x05030201,
	0x23170F09,
	0x6D574331,
	0xC0AE9A84,
	0xE4E1D9CE,
	0xFFFFFFFF
};


/* TX power overrides for Sub-1 GHz standard PA (default, up to 13 dBm).
 * Generated by SysConfig RadioConfig 1.20.0 / SmartRF Studio 2.32.0 for
 * LP_EM_CC1354P10_1 (868 MHz IEEE 802.15.4). These are required by RF_setTxPower()
 * to apply a new TX power at runtime; without them the RF driver silently falls
 * back to patching cmd_radio_setup_pa.txPower directly.
 *
 * TXSUB1_POWER_OVERRIDE(rawValue): programs the PA to the 22-bit rawValue.
 * The last entry in pOverridesTxStd_cc13x4_subghz_ieee uses 0x00BE33 (= 12 dBm, the
 * highest default-PA level in txPowerTable_cc13x4_subghz_868_pa13[]).
 */
uint32_t pOverridesTxStd_cc13x4_subghz_ieee[] = {
	/* TX sub-1GHz power override (placeholder; updated by RF_setTxPower) */
	TXSUB1_POWER_OVERRIDE(0x00BE33),
	/* ANADIV: LO divider=5 (868 MHz), differential front-end */
	(uint32_t)0x11310703,
	/* PA ramp: wait 0x1A ticks of 16/24 us = 17.3 us before turning off */
	HW_REG_OVERRIDE(0x6028, 0x001A),
	/* TXRX pin: 0 in RX, high-Z in idle/TX */
	HW_REG_OVERRIDE(0x60A8, 0x0401),
	(uint32_t)0xFFFFFFFF
};

/* TX power overrides for Sub-1 GHz high PA (up to 20 dBm).
 * TX20_POWER_OVERRIDE(rawValue): programs the high PA.
 * 0x001B8ED2 = 20 dBm entry from txPowerTable_cc13x4_subghz_868_pa20[].
 */
uint32_t pOverridesTx20_cc13x4_subghz_ieee[] = {
	/* TX HighPA power override (placeholder; updated by RF_setTxPower) */
	TX20_POWER_OVERRIDE(0x001B8ED2),
	/* ANADIV: LO divider=5, differential front-end, high-PA mode */
	(uint32_t)0x11C10703,
	/* PA ramp: wait 0x1F ticks of 16/24 us = 20.3 us before turning off */
	HW_REG_OVERRIDE(0x6028, 0x001F),
	/* TXRX pin: 0 in RX/TX, high-Z in idle */
	HW_REG_OVERRIDE(0x60A8, 0x0001),
	(uint32_t)0xFFFFFFFF
};

/* CMD_RADIO_SETUP_PA */
/* Radio Setup Command for Pre-Defined Schemes */
rfc_CMD_RADIO_SETUP_PA_t RF_cmdRadioSetup_cc13x4_subghz_ieee = {
	.commandNo = 0x0802,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x0,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.mode = 0x01,
	.loDivider = 0x05,
	.config.frontEndMode = 0x0,
	.config.biasMode = 0x1,
	.config.analogCfgMode = 0x0,
	.config.bNoFsPowerUp = 0x0,
	.config.bSynthNarrowBand = 0x0,
	.txPower = 0x003F,
	.pRegOverride = pOverrides_cc13x4_subghz_ieee,
	.pRegOverrideTxStd = pOverridesTxStd_cc13x4_subghz_ieee,
	.pRegOverrideTx20 = pOverridesTx20_cc13x4_subghz_ieee
};

/* CMD_FS */
/* Frequency Synthesizer Programming Command */
rfc_CMD_FS_t RF_cmdFs_cc13x4_subghz_ieee = {
	.commandNo = 0x0803,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x0,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.frequency = 906,
	.fractFreq = 0x0000,
	.synthConf.bTxMode = 0x0,
	.synthConf.refFreq = 0x0,
	.__dummy0 = 0x00,
	.__dummy1 = 0x00,
	.__dummy2 = 0x00,
	.__dummy3 = 0x0000
};

/* CMD_IEEE_TX */
/* IEEE 802.15.4 Transmit Command */
rfc_CMD_IEEE_TX_t RF_cmdIeeeTx_cc13x4_subghz_ieee = {
	.commandNo = 0x2C01,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x0,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.txOpt.bIncludePhyHdr = 0x0,
	.txOpt.bIncludeCrc = 0x0,
	.txOpt.payloadLenMsb = 0x0,
	.payloadLen = 0x1E,
	.pPayload = 0,
	.timeStamp = 0x00000000
};

/* CMD_IEEE_RX */
/* IEEE 802.15.4 Receive Command */
rfc_CMD_IEEE_RX_t RF_cmdIeeeRx_cc13x4_subghz_ieee = {
	.commandNo = 0x2801,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x0,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.channel = 0x00,
	.rxConfig.bAutoFlushCrc = 0x1,
	.rxConfig.bAutoFlushIgn = 0x0,
	.rxConfig.bIncludePhyHdr = 0x0,
	.rxConfig.bIncludeCrc = 0x0,
	.rxConfig.bAppendRssi = 0x1,
	.rxConfig.bAppendCorrCrc = 0x1,
	.rxConfig.bAppendSrcInd = 0x1,
	.rxConfig.bAppendTimestamp = 0x1,
	.pRxQ = 0,
	.pOutput = 0,
	.frameFiltOpt.frameFiltEn = 0x1,
	.frameFiltOpt.frameFiltStop = 0x1,
	.frameFiltOpt.autoAckEn = 0x0,
	.frameFiltOpt.slottedAckEn = 0x0,
	.frameFiltOpt.autoPendEn = 0x1,
	.frameFiltOpt.defaultPend = 0x0,
	.frameFiltOpt.bPendDataReqOnly = 0x1,
	.frameFiltOpt.bPanCoord = 0x0,
	.frameFiltOpt.maxFrameVersion = 0x3,
	.frameFiltOpt.fcfReservedMask = 0x0,
	.frameFiltOpt.modifyFtFilter = 0x0,
	.frameFiltOpt.bStrictLenFilter = 0x0,
	.frameTypes.bAcceptFt0Beacon = 0x1,
	.frameTypes.bAcceptFt1Data = 0x1,
	.frameTypes.bAcceptFt2Ack = 0x1,
	.frameTypes.bAcceptFt3MacCmd = 0x1,
	.frameTypes.bAcceptFt4Reserved = 0x0,
	.frameTypes.bAcceptFt5Reserved = 0x0,
	.frameTypes.bAcceptFt6Reserved = 0x0,
	.frameTypes.bAcceptFt7Reserved = 0x0,
	.ccaOpt.ccaEnEnergy = 0x1,
	.ccaOpt.ccaEnCorr = 0x1,
	.ccaOpt.ccaEnSync = 0x1,
	.ccaOpt.ccaCorrOp = 0x1,
	.ccaOpt.ccaSyncOp = 0x1,
	.ccaOpt.ccaCorrThr = 0x1,
	.ccaRssiThr = -90,
	.__dummy0 = 0x00,
	.numExtEntries = 0x00,
	.numShortEntries = 0x00,
	.pExtEntryList = 0,
	.pShortEntryList = 0,
	.localExtAddr = 0x12345678,
	.localShortAddr = 0xABBA,
	.localPanID = 0x0000,
	.__dummy1 = 0x000000,
	.endTrigger.triggerType = 0x1,
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x0,
	.endTime = 0x00000000
};

/* CMD_IEEE_CSMA */
/* IEEE 802.15.4 CSMA-CA Command (template; fields overwritten at runtime) */
rfc_CMD_IEEE_CSMA_t RF_cmdIeeeCsma_cc13x4_subghz_ieee = {
	.commandNo = 0x2C02,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.randomState = 0x0000,
	.macMaxBE = 0x05,
	.macMaxCSMABackoffs = 0x04,
	.csmaConfig.initCW = 0x01,
	.csmaConfig.bSlotted = 0x0,
	.csmaConfig.rxOffMode = 0x0,
	.NB = 0x00,
	.BE = 0x03,
	.remainingPeriods = 0x00,
	.lastRssi = 0x00,
	.endTrigger.triggerType = 0x1,
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x0,
	.lastTimeStamp = 0x00000000,
	.endTime = 0x00000000
};

/* CMD_IEEE_RX_ACK */
/* IEEE 802.15.4 Receive Acknowledgment Command (template; fields overwritten at runtime) */
rfc_CMD_IEEE_RX_ACK_t RF_cmdIeeeRxAck_cc13x4_subghz_ieee = {
	.commandNo = 0x2C03,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.seqNo = 0x00,
	.endTrigger.triggerType = 0x2,  /* TRIG_REL_PREVEND */
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x0,
	.endTime = 0x00000000
};

/* CMD_IEEE_ED_SCAN */
/* IEEE 802.15.4 Energy Detect Scan Command (template; fields overwritten at runtime) */
rfc_CMD_IEEE_ED_SCAN_t RF_cmdIeeeEdScan_cc13x4_subghz_ieee = {
	.commandNo = 0x2802,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.channel = 0x00,
	.ccaOpt.ccaEnEnergy = 0x1,
	.ccaOpt.ccaEnCorr = 0x1,
	.ccaOpt.ccaEnSync = 0x1,
	.ccaOpt.ccaCorrOp = 0x1,
	.ccaOpt.ccaSyncOp = 0x0,
	.ccaOpt.ccaCorrThr = 0x3,
	.ccaRssiThr = -90,
	.__dummy0 = 0x00,
	.maxRssi = 0x00,
	.endTrigger.triggerType = 0x1,
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x1,
	.endTime = 0x00000000
};
/* clang-format on */
