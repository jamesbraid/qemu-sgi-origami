/* generated from devices/ad1843/registers.toml by defs-gen - do not edit,
 * change the source */
/* SPDX-License-Identifier: BSD-3-Clause */
/* defs-gen 5 */
/* input sha256 793ef35ea85ff56712263566a5b84f60700686034734790eb2096a4e6bb8c0ed */
/* Analog Devices AD1843 stereo codec: the 29 internal registers */
/* Names are AD1843_*; name source: ours. */
/* A register-indexed space has _INDEX numbers, not byte offsets. */
#ifndef HW_AD1843_REGS_H
#define HW_AD1843_REGS_H

#include "hw/core/registerfields.h"

#define AD1843_STATUS_ID_INDEX 0 /* established */
#define AD1843_STATUS_ID_RESET 0xc001u /* established */
FIELD(AD1843_STATUS_ID, INIT, 15, 1) /* established */
FIELD(AD1843_STATUS_ID, PDNO, 14, 1) /* established */
FIELD(AD1843_STATUS_ID, ID, 0, 4) /* established */

#define AD1843_UNDERRUN_PEAK_INDEX 1 /* established */
#define AD1843_UNDERRUN_PEAK_RESET 0x0u /* established */
FIELD(AD1843_UNDERRUN_PEAK, SU2, 9, 1) /* established */
FIELD(AD1843_UNDERRUN_PEAK, SU1, 8, 1) /* established */
FIELD(AD1843_UNDERRUN_PEAK, OVR, 2, 2) /* established */
FIELD(AD1843_UNDERRUN_PEAK, OVL, 0, 2) /* established */

#define AD1843_ADC_INPUT_INDEX 2 /* established */
#define AD1843_ADC_INPUT_RESET 0x0u /* established */
FIELD(AD1843_ADC_INPUT, LSS, 13, 3) /* established */
#define AD1843_ADC_INPUT_LSS_LINE 0 /* established */
#define AD1843_ADC_INPUT_LSS_MIC 1 /* established */
#define AD1843_ADC_INPUT_LSS_AUX1 2 /* established */
#define AD1843_ADC_INPUT_LSS_AUX2 3 /* established */
#define AD1843_ADC_INPUT_LSS_AUX3 4 /* established */
#define AD1843_ADC_INPUT_LSS_MONO_IN 5 /* established */
#define AD1843_ADC_INPUT_LSS_DAC1_OUT 6 /* established */
#define AD1843_ADC_INPUT_LSS_DAC2_OUT 7 /* established */
FIELD(AD1843_ADC_INPUT, LMGE, 12, 1) /* established */
FIELD(AD1843_ADC_INPUT, LIG, 8, 4) /* established */
FIELD(AD1843_ADC_INPUT, RSS, 5, 3) /* established */
#define AD1843_ADC_INPUT_RSS_LINE 0 /* established */
#define AD1843_ADC_INPUT_RSS_MIC 1 /* established */
#define AD1843_ADC_INPUT_RSS_AUX1 2 /* established */
#define AD1843_ADC_INPUT_RSS_AUX2 3 /* established */
#define AD1843_ADC_INPUT_RSS_AUX3 4 /* established */
#define AD1843_ADC_INPUT_RSS_MONO_IN 5 /* established */
#define AD1843_ADC_INPUT_RSS_DAC1_OUT 6 /* established */
#define AD1843_ADC_INPUT_RSS_DAC2_OUT 7 /* established */
FIELD(AD1843_ADC_INPUT, RMGE, 4, 1) /* established */
FIELD(AD1843_ADC_INPUT, RIG, 0, 4) /* established */

#define AD1843_DAC2_TO_DAC1_MIX_INDEX 3 /* inferred */
#define AD1843_DAC2_TO_DAC1_MIX_RESET 0x8888u /* inferred */
FIELD(AD1843_DAC2_TO_DAC1_MIX, LD2MM, 15, 1) /* established */
FIELD(AD1843_DAC2_TO_DAC1_MIX, LD2M, 8, 5) /* established */
FIELD(AD1843_DAC2_TO_DAC1_MIX, RD2MM, 7, 1) /* established */
FIELD(AD1843_DAC2_TO_DAC1_MIX, RD2M, 0, 5) /* established */

#define AD1843_AUX1_MIX_INDEX 4 /* established */
#define AD1843_AUX1_MIX_RESET 0x8888u /* established */
FIELD(AD1843_AUX1_MIX, LX1MM, 15, 1) /* established */
FIELD(AD1843_AUX1_MIX, LX1M, 8, 5) /* established */
FIELD(AD1843_AUX1_MIX, RX1MM, 7, 1) /* established */
FIELD(AD1843_AUX1_MIX, RX1M, 0, 5) /* established */

#define AD1843_AUX2_MIX_INDEX 5 /* established */
#define AD1843_AUX2_MIX_RESET 0x8888u /* established */
FIELD(AD1843_AUX2_MIX, LX2MM, 15, 1) /* established */
FIELD(AD1843_AUX2_MIX, LX2M, 8, 5) /* established */
FIELD(AD1843_AUX2_MIX, RX2MM, 7, 1) /* established */
FIELD(AD1843_AUX2_MIX, RX2M, 0, 5) /* established */

#define AD1843_AUX3_MIX_INDEX 6 /* established */
#define AD1843_AUX3_MIX_RESET 0x8888u /* established */
FIELD(AD1843_AUX3_MIX, LX3MM, 15, 1) /* established */
FIELD(AD1843_AUX3_MIX, LX3M, 8, 5) /* established */
FIELD(AD1843_AUX3_MIX, RX3MM, 7, 1) /* established */
FIELD(AD1843_AUX3_MIX, RX3M, 0, 5) /* established */

#define AD1843_MIC_MIX_INDEX 7 /* established */
#define AD1843_MIC_MIX_RESET 0x8888u /* established */
FIELD(AD1843_MIC_MIX, LMCMM, 15, 1) /* established */
FIELD(AD1843_MIC_MIX, LMCM, 8, 5) /* established */
FIELD(AD1843_MIC_MIX, RMCMM, 7, 1) /* established */
FIELD(AD1843_MIC_MIX, RMCM, 0, 5) /* established */

#define AD1843_MONO_CONTROL_INDEX 8 /* established */
#define AD1843_MONO_CONTROL_RESET 0x8868u /* established */
FIELD(AD1843_MONO_CONTROL, MNMM, 15, 1) /* established */
FIELD(AD1843_MONO_CONTROL, MNM, 8, 5) /* established */
FIELD(AD1843_MONO_CONTROL, ALLMM, 7, 1) /* inferred */
FIELD(AD1843_MONO_CONTROL, MNOM, 6, 1) /* established */
FIELD(AD1843_MONO_CONTROL, HPOM, 5, 1) /* established */
FIELD(AD1843_MONO_CONTROL, HPOS, 4, 1) /* established */
FIELD(AD1843_MONO_CONTROL, SUMM, 3, 1) /* established */
FIELD(AD1843_MONO_CONTROL, DAC2T, 1, 1) /* established */
#define AD1843_MONO_CONTROL_DAC2T_ZERO_CROSS 0 /* established */
#define AD1843_MONO_CONTROL_DAC2T_IMMEDIATE 1 /* established */
FIELD(AD1843_MONO_CONTROL, DAC1T, 0, 1) /* established */
#define AD1843_MONO_CONTROL_DAC1T_ZERO_CROSS 0 /* established */
#define AD1843_MONO_CONTROL_DAC1T_IMMEDIATE 1 /* established */

#define AD1843_DAC1_OUTPUT_INDEX 9 /* established */
#define AD1843_DAC1_OUTPUT_RESET 0x8888u /* established */
FIELD(AD1843_DAC1_OUTPUT, LDA1GM, 15, 1) /* established */
FIELD(AD1843_DAC1_OUTPUT, LDA1G, 8, 6) /* established */
FIELD(AD1843_DAC1_OUTPUT, RDA1GM, 7, 1) /* established */
FIELD(AD1843_DAC1_OUTPUT, RDA1G, 0, 6) /* established */

#define AD1843_DAC2_OUTPUT_INDEX 10 /* established */
#define AD1843_DAC2_OUTPUT_RESET 0x8888u /* established */
FIELD(AD1843_DAC2_OUTPUT, LDA2GM, 15, 1) /* established */
FIELD(AD1843_DAC2_OUTPUT, LDA2G, 8, 6) /* established */
FIELD(AD1843_DAC2_OUTPUT, RDA2GM, 7, 1) /* established */
FIELD(AD1843_DAC2_OUTPUT, RDA2G, 0, 6) /* established */

#define AD1843_DAC1_DIGITAL_ATTENUATION_INDEX 11 /* established */
#define AD1843_DAC1_DIGITAL_ATTENUATION_RESET 0x0u /* established */
FIELD(AD1843_DAC1_DIGITAL_ATTENUATION, LDA1AM, 15, 1) /* established */
FIELD(AD1843_DAC1_DIGITAL_ATTENUATION, LDA1A, 8, 6) /* established */
FIELD(AD1843_DAC1_DIGITAL_ATTENUATION, RDA1AM, 7, 1) /* established */
FIELD(AD1843_DAC1_DIGITAL_ATTENUATION, RDA1A, 0, 6) /* established */

#define AD1843_DAC2_DIGITAL_ATTENUATION_INDEX 12 /* established */
#define AD1843_DAC2_DIGITAL_ATTENUATION_RESET 0x0u /* established */
FIELD(AD1843_DAC2_DIGITAL_ATTENUATION, LDA2AM, 15, 1) /* established */
FIELD(AD1843_DAC2_DIGITAL_ATTENUATION, LDA2A, 8, 6) /* established */
FIELD(AD1843_DAC2_DIGITAL_ATTENUATION, RDA2AM, 7, 1) /* established */
FIELD(AD1843_DAC2_DIGITAL_ATTENUATION, RDA2A, 0, 6) /* established */

#define AD1843_ADC_TO_DAC1_MIX_INDEX 13 /* established */
#define AD1843_ADC_TO_DAC1_MIX_RESET 0x8080u /* established */
FIELD(AD1843_ADC_TO_DAC1_MIX, LAD1MM, 15, 1) /* established */
FIELD(AD1843_ADC_TO_DAC1_MIX, LAD1M, 8, 6) /* established */
FIELD(AD1843_ADC_TO_DAC1_MIX, RAD1MM, 7, 1) /* established */
FIELD(AD1843_ADC_TO_DAC1_MIX, RAD1M, 0, 6) /* established */

#define AD1843_ADC_TO_DAC2_MIX_INDEX 14 /* established */
#define AD1843_ADC_TO_DAC2_MIX_RESET 0x8080u /* established */
FIELD(AD1843_ADC_TO_DAC2_MIX, LAD2MM, 15, 1) /* established */
FIELD(AD1843_ADC_TO_DAC2_MIX, LAD2M, 8, 6) /* established */
FIELD(AD1843_ADC_TO_DAC2_MIX, RAD2MM, 7, 1) /* established */
FIELD(AD1843_ADC_TO_DAC2_MIX, RAD2M, 0, 6) /* established */

#define AD1843_CLOCK_SELECT_INDEX 15 /* established */
#define AD1843_CLOCK_SELECT_RESET 0x0u /* established */
FIELD(AD1843_CLOCK_SELECT, DA2C, 10, 2) /* established */
#define AD1843_CLOCK_SELECT_DA2C_FIXED48K 0 /* established */
#define AD1843_CLOCK_SELECT_DA2C_GEN1 1 /* established */
#define AD1843_CLOCK_SELECT_DA2C_GEN2 2 /* established */
#define AD1843_CLOCK_SELECT_DA2C_GEN3 3 /* established */
FIELD(AD1843_CLOCK_SELECT, DA1C, 8, 2) /* established */
#define AD1843_CLOCK_SELECT_DA1C_FIXED48K 0 /* established */
#define AD1843_CLOCK_SELECT_DA1C_GEN1 1 /* established */
#define AD1843_CLOCK_SELECT_DA1C_GEN2 2 /* established */
#define AD1843_CLOCK_SELECT_DA1C_GEN3 3 /* established */
FIELD(AD1843_CLOCK_SELECT, ADRC, 2, 2) /* inferred */
#define AD1843_CLOCK_SELECT_ADRC_FIXED48K 0 /* established */
#define AD1843_CLOCK_SELECT_ADRC_GEN1 1 /* established */
#define AD1843_CLOCK_SELECT_ADRC_GEN2 2 /* established */
#define AD1843_CLOCK_SELECT_ADRC_GEN3 3 /* established */
FIELD(AD1843_CLOCK_SELECT, ADLC, 0, 2) /* established */
#define AD1843_CLOCK_SELECT_ADLC_FIXED48K 0 /* established */
#define AD1843_CLOCK_SELECT_ADLC_GEN1 1 /* established */
#define AD1843_CLOCK_SELECT_ADLC_GEN2 2 /* established */
#define AD1843_CLOCK_SELECT_ADLC_GEN3 3 /* established */

#define AD1843_CLOCK1_MODE_INDEX 16 /* established */
#define AD1843_CLOCK1_MODE_RESET 0xffu /* established */
FIELD(AD1843_CLOCK1_MODE, C1REF, 15, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1VID, 14, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1PLLG, 13, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1P200, 12, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1X8_7, 11, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1C128, 10, 1) /* established */
FIELD(AD1843_CLOCK1_MODE, C1M_7_4, 4, 4) /* established */
FIELD(AD1843_CLOCK1_MODE, C1M_3_0, 0, 4) /* established */

#define AD1843_CLOCK1_HZ_INDEX 17 /* established */
#define AD1843_CLOCK1_HZ_RESET 0xbb80u /* established */
FIELD(AD1843_CLOCK1_HZ, C1C, 0, 16) /* established */

#define AD1843_CLOCK1_PHASE_INDEX 18 /* established */
#define AD1843_CLOCK1_PHASE_RESET 0x0u /* established */
FIELD(AD1843_CLOCK1_PHASE, C1PD, 8, 1) /* established */
FIELD(AD1843_CLOCK1_PHASE, C1P, 0, 8) /* established */

#define AD1843_CLOCK2_MODE_INDEX 19 /* established */
#define AD1843_CLOCK2_MODE_RESET 0xffu /* established */
FIELD(AD1843_CLOCK2_MODE, C2REF, 15, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2VID, 14, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2PLLG, 13, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2P200, 12, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2X8_7, 11, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2C128, 10, 1) /* established */
FIELD(AD1843_CLOCK2_MODE, C2M_7_4, 4, 4) /* established */
FIELD(AD1843_CLOCK2_MODE, C2M_3_0, 0, 4) /* established */

#define AD1843_CLOCK2_HZ_INDEX 20 /* established */
#define AD1843_CLOCK2_HZ_RESET 0xbb80u /* established */
FIELD(AD1843_CLOCK2_HZ, C2C, 0, 16) /* established */

#define AD1843_CLOCK2_PHASE_INDEX 21 /* established */
#define AD1843_CLOCK2_PHASE_RESET 0x0u /* established */
FIELD(AD1843_CLOCK2_PHASE, C2PD, 8, 1) /* established */
FIELD(AD1843_CLOCK2_PHASE, C2P, 0, 8) /* established */

#define AD1843_CLOCK3_MODE_INDEX 22 /* established */
#define AD1843_CLOCK3_MODE_RESET 0xffu /* established */
FIELD(AD1843_CLOCK3_MODE, C3REF, 15, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3VID, 14, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3PLLG, 13, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3P200, 12, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3X8_7, 11, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3C128, 10, 1) /* established */
FIELD(AD1843_CLOCK3_MODE, C3M_7_4, 4, 4) /* established */
FIELD(AD1843_CLOCK3_MODE, C3M_3_0, 0, 4) /* established */

#define AD1843_CLOCK3_HZ_INDEX 23 /* established */
#define AD1843_CLOCK3_HZ_RESET 0xbb80u /* established */
FIELD(AD1843_CLOCK3_HZ, C3C, 0, 16) /* established */

#define AD1843_CLOCK3_PHASE_INDEX 24 /* established */
#define AD1843_CLOCK3_PHASE_RESET 0x0u /* established */
FIELD(AD1843_CLOCK3_PHASE, C3PD, 8, 1) /* established */
FIELD(AD1843_CLOCK3_PHASE, C3P, 0, 8) /* established */

#define AD1843_DIGITAL_FILTER_INDEX 25 /* established */
#define AD1843_DIGITAL_FILTER_RESET 0x0u /* established */
FIELD(AD1843_DIGITAL_FILTER, DRSFLT, 15, 1) /* established */
FIELD(AD1843_DIGITAL_FILTER, DAMIX, 14, 1) /* established */
FIELD(AD1843_DIGITAL_FILTER, DA2FLT, 9, 1) /* established */
FIELD(AD1843_DIGITAL_FILTER, DA1FLT, 8, 1) /* established */
FIELD(AD1843_DIGITAL_FILTER, DAADR, 6, 2) /* established */
#define AD1843_DIGITAL_FILTER_DAADR_ANALOG 0 /* established */
#define AD1843_DIGITAL_FILTER_DAADR_RESERVED 1 /* established */
#define AD1843_DIGITAL_FILTER_DAADR_DAC1 2 /* established */
#define AD1843_DIGITAL_FILTER_DAADR_DAC2 3 /* established */
FIELD(AD1843_DIGITAL_FILTER, DAADL, 4, 2) /* established */
#define AD1843_DIGITAL_FILTER_DAADL_ANALOG 0 /* established */
#define AD1843_DIGITAL_FILTER_DAADL_RESERVED 1 /* established */
#define AD1843_DIGITAL_FILTER_DAADL_DAC1 2 /* established */
#define AD1843_DIGITAL_FILTER_DAADL_DAC2 3 /* established */
FIELD(AD1843_DIGITAL_FILTER, ADRFLT, 1, 1) /* established */
FIELD(AD1843_DIGITAL_FILTER, ADLFLT, 0, 1) /* established */

#define AD1843_FORMAT_LOCK_INDEX 26 /* established */
#define AD1843_FORMAT_LOCK_RESET 0x0u /* established */
FIELD(AD1843_FORMAT_LOCK, DA2SM, 15, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, DA1SM, 14, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, DA2F, 10, 2) /* established */
#define AD1843_FORMAT_LOCK_DA2F_UNSIGNED8 0 /* established */
#define AD1843_FORMAT_LOCK_DA2F_SIGNED16 1 /* established */
#define AD1843_FORMAT_LOCK_DA2F_MULAW 2 /* established */
#define AD1843_FORMAT_LOCK_DA2F_ALAW 3 /* established */
FIELD(AD1843_FORMAT_LOCK, DA1F, 8, 2) /* established */
#define AD1843_FORMAT_LOCK_DA1F_UNSIGNED8 0 /* established */
#define AD1843_FORMAT_LOCK_DA1F_SIGNED16 1 /* established */
#define AD1843_FORMAT_LOCK_DA1F_MULAW 2 /* established */
#define AD1843_FORMAT_LOCK_DA1F_ALAW 3 /* established */
FIELD(AD1843_FORMAT_LOCK, SCF, 7, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, FRS, 6, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, FRST, 5, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, ADTLK, 4, 1) /* established */
FIELD(AD1843_FORMAT_LOCK, ADRF, 2, 2) /* established */
#define AD1843_FORMAT_LOCK_ADRF_UNSIGNED8 0 /* established */
#define AD1843_FORMAT_LOCK_ADRF_SIGNED16 1 /* established */
#define AD1843_FORMAT_LOCK_ADRF_MULAW 2 /* established */
#define AD1843_FORMAT_LOCK_ADRF_ALAW 3 /* established */
FIELD(AD1843_FORMAT_LOCK, ADLF, 0, 2) /* established */
#define AD1843_FORMAT_LOCK_ADLF_UNSIGNED8 0 /* established */
#define AD1843_FORMAT_LOCK_ADLF_SIGNED16 1 /* established */
#define AD1843_FORMAT_LOCK_ADLF_MULAW 2 /* established */
#define AD1843_FORMAT_LOCK_ADLF_ALAW 3 /* established */

#define AD1843_ENABLES_INDEX 27 /* established */
#define AD1843_ENABLES_RESET 0xc0u /* established */
FIELD(AD1843_ENABLES, DFREE, 15, 1) /* established */
FIELD(AD1843_ENABLES, DDMEN, 12, 1) /* established */
FIELD(AD1843_ENABLES, DA2EN, 9, 1) /* established */
FIELD(AD1843_ENABLES, DA1EN, 8, 1) /* established */
FIELD(AD1843_ENABLES, ANAEN, 7, 1) /* established */
FIELD(AD1843_ENABLES, HPEN, 6, 1) /* established */
FIELD(AD1843_ENABLES, AAMEN, 4, 1) /* established */
FIELD(AD1843_ENABLES, ADREN, 1, 1) /* established */
FIELD(AD1843_ENABLES, ADLEN, 0, 1) /* established */

#define AD1843_POWER_CLOCK_INDEX 28 /* established */
#define AD1843_POWER_CLOCK_RESET 0xc400u /* established */
FIELD(AD1843_POWER_CLOCK, PDNI, 15, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ACEN, 14, 1) /* established */
FIELD(AD1843_POWER_CLOCK, C3EN, 13, 1) /* established */
FIELD(AD1843_POWER_CLOCK, C2EN, 12, 1) /* established */
FIELD(AD1843_POWER_CLOCK, C1EN, 11, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENCLKO, 10, 1) /* established */
FIELD(AD1843_POWER_CLOCK, XCTL, 8, 2) /* established */
FIELD(AD1843_POWER_CLOCK, ENCV3, 7, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENBT3, 6, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENCV2, 5, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENBT2, 4, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENCV1, 3, 1) /* established */
FIELD(AD1843_POWER_CLOCK, ENBT1, 2, 1) /* established */
FIELD(AD1843_POWER_CLOCK, LINRSD, 1, 1) /* established */
#define AD1843_POWER_CLOCK_LINRSD_SINGLE_ENDED 0 /* established */
#define AD1843_POWER_CLOCK_LINRSD_DIFFERENTIAL 1 /* established */
FIELD(AD1843_POWER_CLOCK, LINLSD, 0, 1) /* established */
#define AD1843_POWER_CLOCK_LINLSD_SINGLE_ENDED 0 /* established */
#define AD1843_POWER_CLOCK_LINLSD_DIFFERENTIAL 1 /* established */

#endif /* HW_AD1843_REGS_H */
