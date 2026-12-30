/* SPDX-License-Identifier: FSL-1.1-ALv2 */
/* nRF52820: 256 KB flash, 32 KB RAM. The last two 4 KB pages hold the settings (hw.cpp, storePage). */
SEARCH_DIR(.)
GROUP(-lgcc -lc)
MEMORY
{
  FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 0x3E000
  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x8000
}
INCLUDE "nrf_common.ld"
