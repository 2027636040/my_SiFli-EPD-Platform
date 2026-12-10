/******************************************************************************
 * @file     gcc_arm.ld
 * @brief    GNU Linker Script for SF32LB57x based device
 * @version  V2.0.0
 * @date     21. May 2019
 ******************************************************************************/
#include "rtconfig.h"
#include "mem_map.h"
/*
 * Copyright (c) 2009-2019 Arm Limited. All rights reserved.
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the License); you may
 * not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an AS IS BASIS, WITHOUT
 * WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/*
 *-------- <<< Use Configuration Wizard in Context Menu >>> -------------------
 */

/*---------------------- Flash Configuration ----------------------------------
  <h> Flash Configuration
    <o0> Flash Base Address <0x0-0xFFFFFFFF:8>
    <o1> Flash Size (in Bytes) <0x0-0xFFFFFFFF:8>
  </h>
  -----------------------------------------------------------------------------*/
__ROM_BASE = CODE_START_ADDR;
__ROM_SIZE = CODE_SIZE;

/*--------------------- Embedded RAM Configuration ----------------------------
  <h> RAM Configuration
    <o0> RAM Base Address    <0x0-0xFFFFFFFF:8>
    <o1> RAM Size (in Bytes) <0x0-0xFFFFFFFF:8>
  </h>
 -----------------------------------------------------------------------------*/
__RAM_BASE = HPSYS_RAM0_BASE;
__RAM_SIZE = HCPU_RAM_DATA_SIZE;

/* The main image copies retained code after leaving the bootloader. */
__epd_retm_ram1_start__ = HPSYS_RAM1_BASE + 0xfa00;
__epd_retm_ram1_limit__ = HPSYS_RAM1_BASE + HPSYS_RAM1_SIZE;

/*--------------------- Stack / Heap Configuration ----------------------------
  <h> Stack / Heap Configuration
    <o0> Stack Size (in Bytes) <0x0-0xFFFFFFFF:8>
    <o1> Heap Size (in Bytes) <0x0-0xFFFFFFFF:8>
  </h>
  -----------------------------------------------------------------------------*/
__STACK_SIZE = 0x00002000;
__HEAP_SIZE  = 0x00000C00;

__ROM_EX_BASE = HCPU_RO_DATA_START_ADDR;
__ROM_EX_SIZE = HCPU_RO_DATA_SIZE;

__PSRAM_BASE = PSRAM_DATA_START_ADDR;
__PSRAM_SIZE = PSRAM_DATA_SIZE;

__ROM2_BASE = BUILTIN_RESOURCE_START_ADDR;
__ROM2_SIZE = BUILTIN_RESOURCE_SIZE;


/*
 *-------------------- <<< end of configuration section >>> -------------------
 */
MEMORY
{
    ROM (rx) : ORIGIN = __ROM_BASE, LENGTH = __ROM_SIZE
    RAM (rw) : ORIGIN = __RAM_BASE, LENGTH = __epd_retm_ram1_start__ - __RAM_BASE
    RETM_RAM1 (rx) : ORIGIN = __epd_retm_ram1_start__, LENGTH = __epd_retm_ram1_limit__ - __epd_retm_ram1_start__
    ROM_EX(rw):ORIGIN = __ROM_EX_BASE, LENGTH = __ROM_EX_SIZE
    PSRAM(rw): ORIGIN = __PSRAM_BASE, LENGTH = __PSRAM_SIZE
    ROM2 (rx): ORIGIN = __ROM2_BASE, LENGTH = __ROM2_SIZE
}

/* Linker script to place sections and symbol values. Should be used together
 * with other linker script that defines memory regions FLASH and RAM.
 * It references following symbols, which must be defined in code:
 *   Reset_Handler : Entry of reset handler
 *
 * It defines following symbols, which code can use without definition:
 *   __exidx_start
 *   __exidx_end
 *   __copy_table_start__
 *   __copy_table_end__
 *   __zero_table_start__
 *   __zero_table_end__
 *   __etext
 *   __data_start__
 *   __preinit_array_start
 *   __preinit_array_end
 *   __init_array_start
 *   __init_array_end
 *   __fini_array_start
 *   __fini_array_end
 *   __data_end__
 *   __bss_start__
 *   __bss_end__
 *   __end__
 *   end
 *   __HeapLimit
 *   __StackLimit
 *   __StackTop
 *   __stack
 */
ENTRY(Reset_Handler)

SECTIONS
{
#ifndef FLASH_TABLE_ONLY
  .vectors :
  {
    _stext = ABSOLUTE(.);
    KEEP(*(.vectors));
    /* workaround to avoid load address of .retm_data doesn't skip .vectors region */
    . = . + 4;
  } > ROM

  .stack :
  {
    . = ALIGN(8);
    __StackLimit = .;
    . = . + __STACK_SIZE;
    . = ALIGN(8);
    __StackTop = .;
  } > RAM
  PROVIDE(__stack = __StackTop);

  .heap :
  {
    . = ALIGN(8);
    . = . + __HEAP_SIZE;
    . = ALIGN(8);
    __HeapLimit = .;
  } > RAM

  .retm_data __epd_retm_ram1_start__ :
  {
    . = ALIGN(4);
    __rw_retm_data_start__ = .;
    * (.*l1_ret_text_*)
    * (.*l1_ret_rodata_*)

    *drv_spi_flash.o     (.text* .rodata*)
    *flash_table.o       (.text* .rodata*)
    *bf0_hal_mpi.o       (.text* .rodata*)
    *bf0_hal_mpi_ex.o    (.text* .rodata*)
    *bf0_hal_mpi_psram.o (.text* .rodata*)
    *flash.o             (.text* .rodata*)
    *drv_psram.o         (.text* .rodata*)

    *context_gcc.o      (.text* .rodata*)
    *drv_common.o       (.text.HAL_GetTick)
    *bf0_hal_rcc.o      (.text* .rodata*)

    *bf0_pm.o           (.text.sifli_light_handler)
    *bf0_pm.o           (.text.sifli_deep_handler)
    *bf0_pm.o           (.text.sifli_standby_handler)
    *bf0_pm.o           (.text.SystemInitFromStandby)
    *.o                 (.text.SystemPowerOnModeGet)

    *bsp_init.o         (.text* .rodata*)
    *bsp_lcd_tp.o       (.text* .rodata*)
    *bsp_pinmux.o       (.text* .rodata*)
    *bsp_power.o        (.text* .rodata*)
    *bf0_hal_gpio.o     (.text* .rodata*)

    *bf0_hal_hpaon.o    (.text* .rodata*)
    *bf0_hal.o          (.text.HAL_Init)
    *.o                 (.text.HAL_Delay_us)
    *.o                 (.text.HAL_Delay_us_)
    *.o                 (.text.HAL_Delay_us2_)
    *.o                 (.text.HAL_MspInit)
    *.o                 (.text.HAL_Delay)
    *bf0_hal_pinmux.o   (.text* .rodata*)
    *bf0_pin_const.o    (.text* .rodata*)
    *drv_common.o       (.text.rt_hw_us_delay)
    *.o                 (.text.rt_memset)
    *rt_memclr*.o       (.text*)
    *memset*.o          (.text*)

    *.o (.retm_data_*)

    . = ALIGN(4);
    __rw_retm_data_end__ = .;

  } > RETM_RAM1 AT > ROM

  /* Crash capture & secret-redacted ulog ring buffer (16 KB, survives soft reset). */
  .epd_crash_noinit (NOLOAD) :
  {
    . = ALIGN(8);
    __epd_crash_noinit_start__ = .;
    KEEP(*(.epd_crash_noinit*))
    . = ALIGN(8);
    __epd_crash_noinit_end__ = .;
  } > RETM_RAM1
#endif /* !FLASH_TABLE_ONLY */


  .rom2 :
  {
    KEEP(*(.font_data))
    /* Use the font slot's trailing space for built-in font kerning data. */
    *lv_font_montserrat_36.o(.rodata.kern_class_values)
    ASSERT(. <= __ROM2_BASE + 0x005e0000, "System font resource exceeds fixed slot");
    . = 0x005e0000;
    KEEP(*(.rodata.epub_ttf_zlib_data_size))
    KEEP(*(.SECTION_TTF_HEADER.*))
    KEEP(*(.SECTION_TTF.*))
    KEEP(*(.EPD_IMG_EZIP_HEADER*))
    KEEP(*(.EPD_IMG_EZIP*))
    KEEP(*(.EPD_SOUND))
    /* GBK lookup tables are immutable resources, shared by FatFs and TXT. */
    *(.rodata.oem2uni936)
    *(.rodata.uni2oem936)
    /* Wi-Fi firmware is immutable payload uploaded to the module, not HCPU code. */
    *aic_fw_port.o (.rodata.fmacfw_*)
    *epd_calendar.o (.rodata.calendar_chinese_table)
    *ui_wifi_icons.o (.text* .rodata*)
    /* Both pixel preparation paths execute from the mapped resource region. */
    *epd_e0470a03.o (.text.epd_display_prepare_chunk .text.epd_display_prepare_landscape
                   .text.epd_gray_prepare_rgb565_native*)

  } > ROM2


  .text :
  {
#ifdef FLASH_TABLE_ONLY
    KEEP(*ftab.o(.text* .rodata*))
#else
    *(.text*)
    *(.rodata*)
    KEEP(*(.EPD_WEB))

    KEEP(*(.init))
    KEEP(*(.fini))

    /* .ctors */
    /*
    *crtbegin.o(.ctors)
    *crtbegin?.o(.ctors)
    *(EXCLUDE_FILE(*crtend?.o *crtend.o) .ctors)
    *(SORT(.ctors.*))
    *(.ctors)
    */

    /* .dtors */
    /*
    *crtbegin.o(.dtors)
    *crtbegin?.o(.dtors)
    *(EXCLUDE_FILE(*crtend?.o *crtend.o) .dtors)
    *(SORT(.dtors.*))
    *(.dtors)
    */

    /* section information for finsh shell */
    . = ALIGN(4);
    __fsymtab_start = .;
    KEEP(*(FSymTab))
    __fsymtab_end = .;

    . = ALIGN(4);
    __vsymtab_start = .;
    KEEP(*(VSymTab))
    __vsymtab_end = .;

    . = ALIGN(4);
    LcdDriverDescTab_start = .;
    KEEP(*(LcdDriverDescTab))
    LcdDriverDescTab_end = .;

    . = ALIGN(4);
    __rt_utest_tc_tab_start = .;
    KEEP(*(UtestTcTab))
    __rt_utest_tc_tab_end = .;

    /* section information for initial. */
    . = ALIGN(4);
    __rt_init_start = .;
    KEEP(*(SORT(.rti_fn*)))
    __rt_init_end = .;

    . = ALIGN(4);
    BuiltinAppTab_start = .;
    KEEP(*(BuiltinAppTab))
    BuiltinAppTab_end = .;

    . = ALIGN(4);
    BuiltinApp1Tab_start = .;
    KEEP(*(.BuiltinApp1Tab))
    BuiltinApp1Tab_end = .;
    . = ALIGN(4);
    BuiltinApp2Tab_start = .;
    KEEP(*(.BuiltinApp2Tab))
    BuiltinApp2Tab_end = .;

    . = ALIGN(4);
    __app_subpage_db_start__ = .;
    KEEP(*(.app_subpage_db))
    __app_subpage_db_end__ = .;

    . = ALIGN(4);
    __app_font_start__ = .;
    KEEP(*(.app_font))
    __app_font_end__ = .;

    . = ALIGN(4);
    __SerialTranExport_start__ = .;
    KEEP(*(SerialTranExport))
    __SerialTranExport_end__ = .;

    . = ALIGN(4);
    __sifli_reg_start__ = .;
    KEEP(*(SORT(.sifli_reg*)))
    __sifli_reg_end__ = .;

    . = ALIGN(4);
    __bt_sifli_reg_start__ = .;
    KEEP(*(SORT(.bt_sifli_reg*)))
    __bt_sifli_reg_end__ = .;

    /* section information for modules */
    . = ALIGN(4);
    __rtmsymtab_start = .;
    KEEP(*(RTMSymTab))
    __rtmsymtab_end = .;

    . = ALIGN(4);
    __usbh_class_info_start__ = .;
    KEEP(*(.usbh_class_info))
    __usbh_class_info_end__ = .;

    KEEP(*(.eh_frame*))
    _etext = ABSOLUTE(.);
#endif
  } > ROM

#ifdef ZBT
#include "zbt_rom.lds"
#endif

#ifndef FLASH_TABLE_ONLY
  .rom_ex :
  {

    . = ALIGN(4);
    __rw_rom_ex_start__ = .;
    __ER_IROM1_EX$$RO_start__ = .;
    __ER_IROM1_EX$$RO_load_start__ = LOADADDR(.rom_ex);

    *(.l1_non_ret_text_*)
    *(.l1_non_ret_rodata_*)

    . = ALIGN(4);
    __rw_rom_ex_end__ = .;
    __ER_IROM1_EX$$RO_end__ = .;
    __ER_IROM1_EX$$RO_load_end__ = LOADADDR(.rom_ex) + SIZEOF(.rom_ex);

  } > ROM_EX AT > ROM

  /*
   * SG veneers:
   * All SG veneers are placed in the special output section .gnu.sgstubs. Its start address
   * must be set, either with the command line option `--section-start` or in a linker script,
   * to indicate where to place these veneers in memory.
   */
/*
  .gnu.sgstubs :
  {
    . = ALIGN(32);
  } > ROM
*/
  .ARM.extab :
  {
    *(.ARM.extab* .gnu.linkonce.armextab.*)
  } > ROM

  __exidx_start = .;
  .ARM.exidx :
  {
    *(.ARM.exidx* .gnu.linkonce.armexidx.*)
  } > ROM
  __exidx_end = .;

  .copy.table :
  {
    . = ALIGN(4);
    __copy_table_start__ = .;
    LONG (LOADADDR(.data))
    LONG (ADDR(.data))
    LONG (SIZEOF(.data))

    LONG (LOADADDR(.retm_data))
    LONG (ADDR(.retm_data))
    LONG (SIZEOF(.retm_data))

    LONG (LOADADDR(.rom_ex))
    LONG (ADDR(.rom_ex))
    LONG (SIZEOF(.rom_ex))

    __copy_table_end__ = .;
  } > ROM


  .zero.table :
  {
    . = ALIGN(4);
    __zero_table_start__ = .;
    /* Add each additional bss section here */

    LONG (__bss_start__)
    LONG (__bss_end__ - __bss_start__)

    LONG (ADDR(.retm_bss))
    LONG (SIZEOF(.retm_bss))

    __zero_table_end__ = .;
  } > ROM

#ifdef BSP_USING_PSRAM
  /* Select large retained payloads before the generic SRAM BSS selectors. */
  .RW_PSRAM1 :
  {
    . = ALIGN(4);
    __rw_psram1_start__ = .;
    *(.*l2_ret_data_*)
    *(.*l2_ret_bss_*)
    *(.*l2_cache_ret_data_*)
    *(.*l2_cache_ret_bss_*)
#ifdef RT_USING_LWIP
    /* lwIP initializes this CPU-owned packet pool in memp_init_pool(). */
    . = ALIGN(32);
    *memp.o (.bss.memp_memory_PBUF_POOL_base)
    /* Software protocol objects; memp_init_pool() owns their initialization. */
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_TCP_SEG_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_PBUF_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_ARP_QUEUE_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_TCP_PCB_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_NETCONN_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_TCP_PCB_LISTEN_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_IGMP_GROUP_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_TCPIP_MSG_API_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_TCPIP_MSG_INPKT_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_SYS_TIMEOUT_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_NETDB_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_UDP_PCB_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_RAW_PCB_base)
    . = ALIGN(4);
    *memp.o (.bss.memp_memory_NETBUF_base)
#endif
#ifdef BSP_USING_SDIO
    /* DMA bounce buffers are filled before use; the SDK maintains their cache. */
    . = ALIGN(32);
    *drv_sdio.o (.bss.retm_bss_cache_buf_pool)
#endif
#ifdef PKG_CHERRYUSB_DEVICE_MSC
    /* Zeroed by usbd_msc_init_intf(); keep the 16 KB MSC transfer buffer in PSRAM. */
    . = ALIGN(32);
    *usbd_msc.o (.bss.g_usbd_msc)
#endif
    . = ALIGN(4);
    __rw_psram1_end__ = .;
  } > PSRAM
#endif

  .retm_bss :
  {
    . = ALIGN(4);
    __rw_retm_bss_start__ = .;
    __RW_IRAM_RET$$ZI_start__ = .;
    * (.bss.retm_bss_*)

    . = ALIGN(4);
    __RW_IRAM_RET$$ZI_end__ = .;
  } > RAM

  .RW_IRAM0 :
  {
    *(non_ret)
    *(.*l1_non_ret_data_*)
    *(.*l1_non_ret_bss_*)
#ifndef BSP_USING_PSRAM
    *(.nand_cache)
    *(.*l2_non_ret_data_*)
    *(.*l2_non_ret_bss_*)
    *(.*l2_cache_non_ret_data_*)
    *(.*l2_cache_non_ret_bss_*)
#endif /* BSP_USING_PSRAM */
  } > RAM

  /**
   * Location counter can end up 2byte aligned with narrow Thumb code but
   * __etext is assumed by startup code to be the LMA of a section in RAM
   * which must be 4byte aligned
   */
  __etext = ALIGN (4);

  .data :
  {
    _sdata = ABSOLUTE(.);
    __data_start__ = .;
    __RW_IRAM1_start__ = .;
    *(vtable)
    *(.data)
    *(.data.*)
    *(.l1_ret_data_*)

    . = ALIGN(4);
    /* preinit data */
    PROVIDE_HIDDEN (__preinit_array_start = .);
    KEEP(*(.preinit_array))
    PROVIDE_HIDDEN (__preinit_array_end = .);

    . = ALIGN(4);
    /* init data */
    _sinit = ABSOLUTE(.);
    PROVIDE(__ctors_start__ = .);
    PROVIDE_HIDDEN (__init_array_start = .);
    /* old GCC version uses .ctors */
    KEEP(*(SORT(.ctors.*)))
    KEEP(*(.ctors))
    /* new GCC version uses .init_array */
    KEEP(*(SORT(.init_array.*)))
    KEEP(*(.init_array))
    _einit = ABSOLUTE(.);
    PROVIDE_HIDDEN (__init_array_end = .);
    PROVIDE(__ctors_end__ = .);


    . = ALIGN(4);
    /* finit data */
    PROVIDE(__dtors_start__ = .);
    PROVIDE_HIDDEN (__fini_array_start = .);

    KEEP(*(SORT(.dtors.*)))
    KEEP(*(.dtors))

    KEEP(*(SORT(.fini_array.*)))
    KEEP(*(.fini_array))
    PROVIDE_HIDDEN (__fini_array_end = .);
    PROVIDE(__dtors_end__ = .);

#ifdef ZBT
#include "zbt_data.lds"
#endif

    KEEP(*(.jcr*))
    . = ALIGN(4);
    /* All data end */
    __data_end__ = .;
    __RW_IRAM1_end__ = .;
    _edata = ABSOLUTE(.);
  } > RAM AT > ROM

  /*
   * Secondary data section, optional
   *
   * Remember to add each additional data section
   * to the .copy.table above to asure proper
   * initialization during startup.
   */

  __etext2 = ALIGN (4);

#ifdef BSP_USING_PSRAM
  .RW_PSRAM_NON_RET :
  {
    /* aligned to cache line size */
    . = ALIGN(32);
    __RW_PSRAM_NON_RET_start__ = .;
    *(.nand_cache)
    *(.*l2_non_ret_data_*)
    *(.*l2_non_ret_bss_*)
    *(.*l2_cache_non_ret_data_*)
    *(.*l2_cache_non_ret_bss_*)
    . = ALIGN(4);
    __RW_PSRAM_NON_RET_end__ = .;

  } > PSRAM
#endif /* BSP_USING_PSRAM */

  .bss :
  {
    _sbss = ABSOLUTE(.);
    . = ALIGN(4);
    __bss_start__ = .;
    *(.bss)
    *(.bss.*)
    *(COMMON)
    *(.l1_ret_bss_*)
    . = ALIGN(4);
    __bss_end__ = .;
    _ebss = ABSOLUTE(.);
  } > RAM AT > RAM

  /* The zero table stops at __bss_end__; the RT-Thread heap skips code & crash noinit. */
  __bss_end = ALIGN(__epd_crash_noinit_end__, 8);
  __end__ = __bss_end;
  PROVIDE(end = __bss_end);
  __epd_heap_start__ = __bss_end;
  __epd_heap_end__ = HCPU_RAM_DATA_START_ADDR + HCPU_RAM_DATA_SIZE;

  ASSERT(ADDR(.retm_data) == __epd_retm_ram1_start__ &&
         __rw_retm_data_start__ == ADDR(.retm_data) &&
         __rw_retm_data_end__ == ADDR(.retm_data) + SIZEOF(.retm_data),
         "retained code symbols must cover the complete output section")
  ASSERT(SIZEOF(.retm_data) > 0 && (SIZEOF(.retm_data) % 4) == 0 &&
         SIZEOF(.retm_data) + SIZEOF(.epd_crash_noinit) <= LENGTH(RETM_RAM1),
         "retained code + crash noinit exceeds RAM1 window or copy alignment")
  ASSERT(SIZEOF(.epd_crash_noinit) <= 16384,
         "epd_crash_noinit exceeds 16 KB budget")
  ASSERT(__epd_retm_ram1_start__ >= HPSYS_RAM1_BASE &&
         __epd_retm_ram1_limit__ <= HPSYS_RAM1_BASE + HPSYS_RAM1_SIZE,
         "retained code leaves physical RAM1")
  ASSERT(__bss_end__ <= __epd_retm_ram1_start__,
         "static SRAM or zero table overlaps retained code")
  ASSERT(__epd_heap_start__ >= __epd_crash_noinit_end__ &&
         __epd_heap_start__ < __epd_heap_end__,
         "heap overlaps retained code/crash noinit or is empty")

  /*
   * Secondary bss section, optional
   *
   * Remember to add each additional bss section
   * to the .zero.table above to asure proper
   * initialization during startup.
   */
/*
  .bss2 :
  {
    . = ALIGN(4);
    __bss2_start__ = .;
    *(.bss2)
    *(.bss2.*)
    . = ALIGN(4);
    __bss2_end__ = .;
  } > RAM2 AT > RAM2
*/

  /* Check if data + heap + stack exceeds RAM limit */
  /* ASSERT(__StackLimit >= __HeapLimit, "region RAM overflowed with stack") */



#endif

}
