/*
 * Copyright (c) 2026 Texas Instruments Incorporated
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * CC1354P10 2.4 GHz IEEE 802.15.4 (O-QPSK) RF command configuration.
 *
 * Source of the values:
 *   - RF setup, overrides and CMD_FS/IEEE_TX/IEEE_RX defaults:
 *     TI SimpleLink SDK radioconfig "cc1354p10_ieee_15_4_pg20"
 *     (setting_ieee_802_15_4.json). The CoEx override block is left out.
 *   - PA table: SDK pasettings.json, design LP-CC1354P-8x8-XD7793-XD24-PA9093,
 *     2300..2583 MHz range (standard PA, +5 dBm max).
 *   - CSMA, RX_ACK and ED_SCAN templates follow the TI OpenThread port
 *     (OT-TI radio.c).
 */

/* Keep the layout of the RF setup commands and tables below, as in the TI RF examples. */
/* clang-format off */
#include "radio_config_cc13x4_cc26x4_ieee.h"
#include DeviceFamily_constructPath(rf_patches/rf_patch_cpe_multi_protocol.h)

/* Standard PA entries carry the raw 16-bit CMD_RADIO_SETUP "txPower" value. */
#define CC13X4_PA_ENTRY(dbm, raw) \
	{ (dbm), { .rawValue = (raw), .paType = RF_TxPowerTable_DefaultPA } }

RF_TxPowerTable_Entry txPowerTable_cc13x4_cc26x4_ieee[CC13X4_TXPOWERTABLE_SIZE] = {
	CC13X4_PA_ENTRY(-20, 0x00C7),
	CC13X4_PA_ENTRY(-18, 0x00C9),
	CC13X4_PA_ENTRY(-15, 0x08CC),
	CC13X4_PA_ENTRY(-12, 0x088A),
	CC13X4_PA_ENTRY(-10, 0x00D2),
	CC13X4_PA_ENTRY(-9, 0x0E8E),
	CC13X4_PA_ENTRY(-6, 0x1693),
	CC13X4_PA_ENTRY(-5, 0x1695),
	CC13X4_PA_ENTRY(-3, 0x1CE6),
	CC13X4_PA_ENTRY(0, 0x2A5E),
	CC13X4_PA_ENTRY(1, 0x3263),
	CC13X4_PA_ENTRY(2, 0x4616),
	CC13X4_PA_ENTRY(3, 0x5C1D),
	CC13X4_PA_ENTRY(4, 0x8029),
	CC13X4_PA_ENTRY(5, 0x003F),
	RF_TxPowerTable_TERMINATION_ENTRY
};

/* TI-RTOS RF mode object */
RF_Mode RF_prop_cc13x4_ieee = {
	.rfMode = RF_MODE_AUTO,
	.cpePatchFxn = &rf_patch_cpe_multi_protocol,
	.mcePatchFxn = 0,
	.rfePatchFxn = 0,
};

/* Common overrides (CMD_RADIO_SETUP_PA.pRegOverride) */
static uint32_t pOverrides_cc13x4_ieee[] = {
	/* Rx: Set DCDC settings drive strength and deadtime trim */
	(uint32_t)0x00C188C3,
	/* IEEE 802.15.4: Set pilot tone length to 35 us */
	HW_REG_OVERRIDE(0x5334, 0x0690),
	HW_REG_OVERRIDE(0x6024, 0x5B20),
	/* IEEE 802.15.4: Enable fast settling during pilot tone */
	(uint32_t)0x10108413,
	/* IEEE 802.15.4: Compensate for modified pilot tone length */
	(uint32_t)0x037B02A3,
	END_OVERRIDE
};

/*
 * Standard PA overrides (CMD_RADIO_SETUP_PA.pRegOverrideTxStd).
 * The RF driver patches the first entry when RF_setTxPower() is called.
 */
static uint32_t pOverridesTxStd_cc13x4_ieee[] = {
	TX_STD_POWER_OVERRIDE(0x003F),
	/* IEEE 15.4: Set IPEAK = 3 and DCDC dither off for TX */
	(uint32_t)0x00F388D3,
	/* Set RTIM offset to default for standard PA */
	(uint32_t)0x00008783,
	/* Set synth mux to default value for standard PA */
	(uint32_t)0x050206C3,
	/* Set TXRX pin to 0 in RX and high impedance in idle/TX */
	HW_REG_OVERRIDE(0x60A8, 0x0401),
	END_OVERRIDE
};

/* CMD_RADIO_SETUP_PA */
rfc_CMD_RADIO_SETUP_PA_t RF_cmdRadioSetup_cc13x4_ieee = {
	.commandNo = 0x0802,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	/* workaround for the RF scheduler, as in the TI OpenThread port */
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.mode = 0x01,
	.loDivider = 0x00,
	.config.frontEndMode = 0x0,
	.config.biasMode = 0x1,
	.config.analogCfgMode = 0x0,
	.config.bNoFsPowerUp = 0x0,
	.config.bSynthNarrowBand = 0x0,
	.txPower = 0x003F,
	.pRegOverride = pOverrides_cc13x4_ieee,
	.pRegOverrideTxStd = pOverridesTxStd_cc13x4_ieee,
	.pRegOverrideTx20 = 0
};

/* CMD_FS */
rfc_CMD_FS_t RF_cmdFs_cc13x4_ieee = {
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
	.frequency = 2405,
	.fractFreq = 0x0000,
	.synthConf.bTxMode = 0x0,
	.synthConf.refFreq = 0x0,
	.__dummy0 = 0x00,
	.__dummy1 = 0x00,
	.__dummy2 = 0x00,
	.__dummy3 = 0x0000
};

/* CMD_IEEE_TX */
rfc_CMD_IEEE_TX_t RF_cmdIeeeTx_cc13x4_ieee = {
	.commandNo = 0x2C01,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.txOpt.bIncludePhyHdr = 0x0,
	.txOpt.bIncludeCrc = 0x0,
	.txOpt.payloadLenMsb = 0x0,
	.payloadLen = 0x1E,
	.pPayload = 0,
	.timeStamp = 0x00000000
};

/*
 * CMD_IEEE_RX
 * The RX entries contain the PSDU including the FCS (OpenThread and the raw
 * mode expect it), followed by RSSI, correlation/CRC status, source index and
 * a 32-bit timestamp. The frame filter is on and the CPE sends immediate ACKs.
 */
rfc_CMD_IEEE_RX_t RF_cmdIeeeRx_cc13x4_ieee = {
	.commandNo = 0x2801,
	.status = 0x0000,
	.pNextOp = 0,
	.startTime = 0x00000000,
	.startTrigger.triggerType = 0x0,
	.startTrigger.bEnaCmd = 0x0,
	.startTrigger.triggerNo = 0x0,
	.startTrigger.pastTrig = 0x1,
	.condition.rule = 0x1,
	.condition.nSkip = 0x0,
	.channel = 11,
	.rxConfig.bAutoFlushCrc = 0x1,
	.rxConfig.bAutoFlushIgn = 0x1,
	.rxConfig.bIncludePhyHdr = 0x0,
	.rxConfig.bIncludeCrc = 0x1,
	.rxConfig.bAppendRssi = 0x1,
	.rxConfig.bAppendCorrCrc = 0x1,
	.rxConfig.bAppendSrcInd = 0x1,
	.rxConfig.bAppendTimestamp = 0x1,
	.pRxQ = 0,
	.pOutput = 0,
	.frameFiltOpt.frameFiltEn = 0x1,
	.frameFiltOpt.frameFiltStop = 0x1,
	.frameFiltOpt.autoAckEn = 0x1,
	.frameFiltOpt.slottedAckEn = 0x0,
	.frameFiltOpt.autoPendEn = 0x0,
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
	.localExtAddr = 0x0000000000000000,
	.localShortAddr = 0xFFFF,
	.localPanID = 0xFFFF,
	.__dummy1 = 0x000000,
	.endTrigger.triggerType = 0x1,
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x0,
	.endTime = 0x00000000
};

/* CMD_IEEE_CSMA (template; fields are overwritten at runtime) */
rfc_CMD_IEEE_CSMA_t RF_cmdIeeeCsma_cc13x4_ieee = {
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

/* CMD_IEEE_RX_ACK (template; fields are overwritten at runtime) */
rfc_CMD_IEEE_RX_ACK_t RF_cmdIeeeRxAck_cc13x4_ieee = {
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
	.endTrigger.triggerType = 0x2, /* TRIG_REL_PREVEND */
	.endTrigger.bEnaCmd = 0x0,
	.endTrigger.triggerNo = 0x0,
	.endTrigger.pastTrig = 0x0,
	.endTime = 0x00000000
};

/* CMD_IEEE_ED_SCAN (template; fields are overwritten at runtime) */
rfc_CMD_IEEE_ED_SCAN_t RF_cmdIeeeEdScan_cc13x4_ieee = {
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
