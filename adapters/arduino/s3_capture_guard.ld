/* SPDX-License-Identifier: GPL-3.0-only */
ASSERT(_iram_end <= 0x403c0000, "SDR capture bank overlaps IRAM alias")
ASSERT(_data_end <= 0x3fcd0000, "SDR capture bank overlaps DRAM data")
ASSERT(_bss_end <= 0x3fcd0000, "SDR capture bank overlaps DRAM BSS")
ASSERT(DEFINED(field_sdr_capture_bank_anchor), "SDR pre-heap bank reservation object missing")
