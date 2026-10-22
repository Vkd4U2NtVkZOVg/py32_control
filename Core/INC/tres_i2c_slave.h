/**
  ******************************************************************************
  * @file    tres_i2c_slave.h
  * @brief   TRES host interface: I2C1 slave register file (layer 1).
  *
  * The I2C1 peripheral is already configured as slave (address 0xA0, PA2/PA3)
  * by Studio_I2C1_Init(); this module only enables its interrupts and serves
  * the transaction protocol in the I2C1 IRQ handler:
  *
  *   Write:  [regPtr] [data ...]      first byte after the address selects
  *                                    the register pointer, following bytes
  *                                    are data. Writing 3 bytes to REG_CMD
  *                                    (0x00) issues a host command:
  *                                    [0xA5][cmdId][param].
  *   Read:   [regPtr] (write) RS [data ...]
  *                                    register pointer auto-increments while
  *                                    the master keeps clocking.
  *
 * The word address is 16 bits (MSB then LSB on the wire, AT24C1024 style).
 * The low 256 bytes keep the original 8-bit map, so every address below is
 * the old one with 0x00 in front; the parameter table moved above the map so
 * its size is no longer bounded by the register space.
 *
 *   0x0000 CMD      W  command port (magic 0xA5 + TRES_CmdId_t + mode param)
 *   0x0010 STATUS   R  bit[3:0]=state 4=host_ready 5=cmd_busy 6=reserved 7=last_err
 *   0x0011 RETRIES  R  consecutive failure counter
 *   0x0012 PINS     R  control-pin snapshot
 *   0x0013 LASTERR  R  detail code of the last rejected command
 *   0x0014 VERSION  R  interface version (TRES_IF_VERSION)
 *   0x0015 COMPLETED R commands executed, modulo 256 (success or failure)
 *   0x0016 RX_OVERRUN R detected/discarded UART receive gaps, modulo 256
 *   0x0020 SDM845_TEMP RW 4-byte window, SDM845 temperature as int32
 *                    milli-degrees Celsius, written MSB first (big endian).
 *                    The value publishes atomically once ONE transaction has
 *                    delivered all 4 bytes from the window base; partial or
 *                    mid-window writes never publish (they cannot mix
 *                    staging leftovers with fresh bytes). Readers use
 *                    TRES_I2C_Slave_GetSdm845Temp*(). Expires after 5000 ms;
 *                    host should publish at least once per second.
 *   0x0024 UID      R  96-bit PY32 unique device ID, 12 bytes big-endian:
 *                    0x0024..0x0027 = UID[31:0], 0x0028..0x002B = UID[63:32],
 *                    0x002C..0x002F = UID[95:64]. Sourced from UID_BASE
 *                    (0x1FFF0E00) and cached at init; it is a factory
 *                    constant, so there is no commit/atomicity protocol and
 *                    writes are ignored like any other read-only register.
 *                    Note: with FLASH read-out protection enabled the UID
 *                    may read back as all 0x00 or all 0xFF on some parts.
 *   0x0030 BOOTSTATE R  SDM845 boot FSM state (Sdm845_State_t, sdm845_boot.h)
 *   0x0031 BOOTRETRY R  SDM845 boot retry counter (Sdm845_Boot_GetRetries)
 *   0x0032 TECFLAGS  R  TEC control alarms (TEC_ALARM_* bitmask, tec_control.h)
 *   0x0033 AHTSTAT   R  last AHT20 driver result code (0 OK, negative = error)
 *   0x0034 FANDUTY   R  last fan duty commanded by any writer, percent
 *   0x0035 TECDUTY   R  last TEC current command to the DAC, percent
 *   0x0036-0x0037 FANRPM R  live fan speed, uint16 big-endian (RPM), from
 *                        Fan_Get_LastRPM() (0 = off / not measured yet).
 *   0x0038-0x003B COLDTEMP R live cold-side temperature, int32 big-endian
 *                        milli-degC, last TEC control-cycle measure.
 *   0x003C-0x003F HOTTEMP  R live hot-side temperature, int32 big-endian
 *                        milli-degC, last TEC control-cycle measure.
 *   0x0040-0x0043 DEWPOINT R live dew-point temperature, int32 big-endian
 *                        milli-degC, from the AHT20 measurement task
 *                        (INT32_MIN until the first successful sample).
 *   0x00D8-0x00F7   RW  AES challenge/response (only when TRES_AES_ENABLE)
 *   0x0100..        RW  NVRAM parameter window: one 4-byte big-endian value
 *                     per slot. Slot n of NvParamTecId_t (nv_params.h) lives
 *                     at 0x0100 + 4*n. Values are 32-bit big-endian; a slot
 *                     commits when ONE transaction delivers its 4 bytes
 *                     from the slot base (multi-slot bursts are fine;
 *                     mid-slot starts never commit). Persist with the
 *                     SAVE_PARAMS command.
 *                     (0x0100 + 4*NVM_PARAM_COUNT = 42 slots today, so the
 *                     window ends at 0x01A7. The 16-bit space holds far more
 *                     than the 4 KB FLASH sector can persist.)
 ******************************************************************************
 */
#ifndef __TRES_I2C_SLAVE_H__
#define __TRES_I2C_SLAVE_H__

#ifdef __cplusplus
extern "C" {
#endif

/* Includes ------------------------------------------------------------------*/
#include <stdint.h>
#include "nv_params.h"   /* NVM_PARAM_COUNT for the NVRAM window size */

/* Exported constants --------------------------------------------------------*/
/* Addressing is a 16-bit word address, AT24C1024 style: the host sends MSB
 * then LSB before the first data byte, and the pointer auto-increments from
 * there, so burst reads and writes work exactly as they did with the old
 * 8-bit pointer.
 *
 * The low 256 bytes keep the original register map byte for byte - every
 * address below is the old one with 0x00 in front - so the status, sensor
 * and UID blocks did not move. The parameter table is what gained from the
 * wider address: it now lives in its own flat 0x0100..0xFFFF window instead
 * of being squeezed into the 148 bytes left between the sensor block and the
 * AES window. That window is 0xFF00 bytes = 16128 slots, so the real limits
 * are NVM_PARAM_COUNT and the FLASH sector, not the register space.
 *
 * Byte order on the wire: [slave addr+W][ADDR_MSB][ADDR_LSB][data...] */
#define TRES_REG_CMD        0x0000u
#define TRES_REG_STATUS     0x0010u
#define TRES_REG_RETRIES    0x0011u
#define TRES_REG_PINS       0x0012u
#define TRES_REG_LASTERR    0x0013u
#define TRES_REG_VERSION    0x0014u
#define TRES_REG_COMPLETED  0x0015u
#define TRES_REG_RX_OVERRUN 0x0016u

/* SDM845 temperature window: 4 bytes at 0x0020..0x0023, int32 milli-degree
 * Celsius, transferred MSB first (big endian). Publishes atomically when ONE
 * transaction has written all 4 bytes from 0x0020; partial or mid-window
 * writes are ignored. */
#define TRES_REG_SDM845_TEMP      0x0020u
#define TRES_REG_SDM845_TEMP_LEN  4u

/* PY32 unique device ID: 96 bits at 0x0024..0x002F, read-only, three 32-bit
 * words big-endian. Word0 (UID[31:0]) occupies 0x0024..0x0027, word1
 * (UID[63:32]) 0x0028..0x002B, word2 (UID[95:64]) 0x002C..0x002F. The three
 * words are copied into RAM at TRES_I2C_Slave_Init() and never change at run
 * time. */
#define TRES_REG_UID              0x0024u
#define TRES_REG_UID_LEN          12u

/* Machine-state block (0x0030..0x0035, all read-only, one byte each): the live
 * state/health of every state machine and actuator on the MCU, so the host
 * can diagnose the whole board from one 6-byte burst read at 0x0030. */
#define TRES_REG_BOOTSTATE  0x0030u   /**< Sdm845_State_t (sdm845_boot.h)       */
#define TRES_REG_BOOTRETRY  0x0031u   /**< SDM845 boot retry counter            */
#define TRES_REG_TECFLAGS   0x0032u   /**< TEC_ALARM_* bitmask (tec_control.h)  */
#define TRES_REG_AHTSTAT    0x0033u   /**< last AHT20 driver status (int8)      */
#define TRES_REG_FANDUTY    0x0034u   /**< last commanded fan duty, percent     */
#define TRES_REG_TECDUTY    0x0035u   /**< TEC current cmd to DAC, percent      */
#define TRES_REG_FANRPM     0x0036u   /**< live fan speed, uint16 BE (RPM)      */
#define TRES_REG_COLDTEMP   0x0038u   /**< cold-side temperature, int32 m°C BE  */
#define TRES_REG_HOTTEMP    0x003Cu   /**< hot-side temperature, int32 m°C BE   */
#define TRES_REG_DEWPOINT   0x0040u   /**< dew-point temperature, int32 m°C BE  */

/* Live sensor/temperature block (0x0036..0x0043, read-only):
 *   0x0036-0x0037 FANRPM   u16 BE   fan speed from Fan_Get_LastRPM()
 *   0x0038-0x003B COLDTEMP s32 BE   cold-side temperature (milli-degC)
 *   0x003C-0x003F HOTTEMP  s32 BE   hot-side temperature (milli-degC)
 *   0x0040-0x0043 DEWPOINT s32 BE   dew-point temperature from AHT20 task
 * Automatically derived from live firmware state each read; nothing to
 * write. DUTY returns the last commanded duty; temperature windows return
 * the most recent TEC control cycle measurement (0 before first cycle). */

/* NVRAM parameter window: slot n (NvParamTecId_t) at 0x0100 + 4*n, 4 bytes
 * big-endian. Reading any byte of a slot returns that byte; a slot commits
 * when ONE transaction writes its 4 bytes starting at the slot base (a
 * multi-slot burst commits every slot it covers; mid-slot starts never
 * commit).
 *
 * This window starts above the whole 8-bit map, so its size is limited by
 * NVM_PARAM_COUNT and by the 4 KB FLASH sector, not by the register space:
 * 0x0100 + 4*255 = 0x04FC, still far below the 0xFFFF ceiling. */
#define TRES_REG_NV_BASE    0x0100u
#define TRES_REG_NV_LEN     4u
#define TRES_REG_NV_END     ( TRES_REG_NV_BASE + (uint32_t)TRES_REG_NV_LEN * (uint32_t)NVM_PARAM_COUNT )

/* AES challenge-response authentication window (only when TRES_AES_ENABLE).
 *   0x00D8..0x00E7  CHALLENGE (W) 16 bytes big-endian; the response is
 *                                 computed live from the buffer on every
 *                                 read, so there is no commit step (a partial
 *                                 write only makes the response mismatch -
 *                                 auth fails safe).
 *   0x00E8..0x00F7  RESPONSE (R)  16 bytes big-endian: AES-128-ECB(device_key,
 *                                 challenge), recomputed live on every read.
 * Kept inside the low 256-byte map: the parameter table moved up to 0x0100,
 * so nothing has to share this space any more. The windows are only present
 * when the feature is compiled in; with TRES_AES_ENABLE=0 these addresses
 * read back 0 and writes are ignored, exactly like any reserved address. */
#define TRES_REG_CHAL_BASE   0x00D8u
#define TRES_REG_CHAL_LEN    16u
#define TRES_REG_RESP_BASE   0x00E8u
#define TRES_REG_RESP_LEN    16u

/* The register windows above are addressed byte-by-byte with no runtime
 * arbitration, so an overlap would silently alias two regions. NVM_PARAM_COUNT
 * grows by one per added NvParamTecId_t slot (no other edit needed), which
 * makes this easy to break by accident: fail the build instead. */
_Static_assert( TRES_REG_SDM845_TEMP + TRES_REG_SDM845_TEMP_LEN <= TRES_REG_UID,
                "UID window overlaps the SDM845 temperature window" );
_Static_assert( TRES_REG_UID + TRES_REG_UID_LEN <= TRES_REG_BOOTSTATE,
                "UID window collides with the machine-state block" );
_Static_assert( TRES_REG_DEWPOINT + 4u <= TRES_REG_CHAL_BASE,
                "live sensor block collides with the AES challenge window" );
_Static_assert( TRES_REG_CHAL_BASE + TRES_REG_CHAL_LEN <= TRES_REG_RESP_BASE,
                "AES challenge window collides with the response window" );
_Static_assert( TRES_REG_RESP_BASE + TRES_REG_RESP_LEN <= TRES_REG_NV_BASE,
                "AES response window collides with the NVRAM parameter window" );
_Static_assert( TRES_REG_NV_END <= 0x10000u,
                "NVRAM parameter window runs past the 16-bit word address space" );

/* Exported functions --------------------------------------------------------*/
/** Enable I2C1 slave interrupts (call after TRES_Cmd_Init). */
void TRES_I2C_Slave_Init(void);

/**
 * @brief Temperature the host last wrote to the SDM845_TEMP window.
 * @return int32 milli-degrees Celsius (big-endian value as received).
 */
int32_t TRES_I2C_Slave_GetSdm845TempMilliC(void);

/**
 * @brief Non-zero only while a complete host temperature sample is < 5000 ms old.
 *        Reads before the first complete write return 0 milli-Celsius.
 */
uint8_t TRES_I2C_Slave_GetSdm845TempValid(void);

#ifdef __cplusplus
}
#endif

#endif /* __TRES_I2C_SLAVE_H__ */
