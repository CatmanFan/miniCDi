#include "cdi/m68k/m68kcpu.h"
#include "cdi/common.hpp"
#include <numeric>

#define RATE_ikat 15 /* 7.5 */

/// Do not change these
#define RATE_timer0 96
#define RATE_mcd212 960
#define RATE_sector 200000

static int sector_cycles = RATE_sector;
static int mcd212_cycles = RATE_mcd212;
static int timer0_cycles = RATE_timer0;
static int ikat_cycles = RATE_ikat;
// static int uart_cycles = 0;

void PhilipsCDI::run_frame(bool no_draw)
{
	#ifdef MINICDI_DEBUG_OS9
		MiniCDI::OS9::scan_modules(memory);
	#endif

	// Update microcontroller
	pd.send_packet();

	/**
	 ** Per CD-i 220 Service manual :
	 ** SYSCLK: 30 MHz (PAL), 30.2098 MHz (NTSC)
	 ** - MCD212 (SYSCLK/15625), timer (SYSCLK/96) and sector rate (SYSCLK/75) run separately relative to the global system clock speed.
	 **   What this means is that they run twice as fast as if they had used SYSCLK/2 as the base rate.
	 ** SYSCLK/2: 15 MHz (PAL), 15.1049 MHz (NTSC)
	 ** - This is the rate of the CPU (i.e. NOT the on-chip of the 68070).
	 **
	 ** The below scheduler, taking this into account, uses SYSCLK as the base rate and handles the core CPU individually through Musashi's m68k_execute.
	 **/

	// int cycles_per_frame = MiniCDI::Config.PAL ? 149760 : 125760;

	#define EVENT_BEGIN(cycles, rate)	cycles -= cycles_to_next_event; \
										while (cycles <= 0) \
										{

	#define EVENT_END(cycles, rate)			cycles += rate; \
										}

	vpu->frame_ready = false;
	do
	{
		int cycles_to_next_event = ikat ? std::min({timer0_cycles, sector_cycles, mcd212_cycles, ikat_cycles}) : std::min({timer0_cycles, sector_cycles, mcd212_cycles});
		m68k_execute(cycles_to_next_event);

		EVENT_BEGIN(timer0_cycles, RATE_timer0)
			if (cpu.T.T0 == 0xFFFF)
				cpu.T.T0_interrupt();
			else
				cpu.T.T0++;
		EVENT_END(timer0_cycles, RATE_timer0)

		// EVENT_BEGIN(uart_cycles, uart_rate)
			// cpu.uart_tx_tick();
		// EVENT_END(uart_cycles, uart_rate)

		EVENT_BEGIN(sector_cycles, RATE_sector)
			if (disc.is_open())
			{
				if (cdic) cdic->tick();
				if (dsp) dsp->tick();
				if (ciap) ciap->tick();
			}
		EVENT_END(sector_cycles, RATE_sector)

		EVENT_BEGIN(mcd212_cycles, RATE_mcd212)
			if (vpu != NULL)
			{
				vpu->skip_draw = no_draw;
				vpu->tick();
			}
		EVENT_END(mcd212_cycles, RATE_mcd212)

		if (ikat) {
			EVENT_BEGIN(ikat_cycles, RATE_ikat)
				ikat->update();
			EVENT_END(ikat_cycles, RATE_ikat)
		}
	} while (vpu && !vpu->frame_ready);
}

void PhilipsCDI::reset()
{
	MiniCDI::Log("[CDI] reset");
	MiniCDI::OS9::clear_modules();

	nvram_save();
	cpu.reset();
	ftd.reset();
	vpu->reset();

	// Microcontroller
	if (slave != NULL) slave->reset();
	if (ikat != NULL) ikat->reset();

	// CD-Audio
	if (cdic != NULL) cdic->reset();
	if (dsp != NULL) dsp->reset();
	if (ciap != NULL) ciap->reset();
}

void PhilipsCDI::reset_pd()
{
	pd = PointingDevice();
	if (slave != NULL) this->pd.IO.slave = slave;
	if (ikat != NULL) this->pd.IO.ikat = ikat;
}

#define CHECK_UNMAPPED_COND (address >= 0x080000 && address < 0x200000) /* in-between DRAM banks */ \
						 || (address >= 0x328000 && address < 0x400000) /* between NVRAM and ROM */ \
						 || (address >= 0x500000 && address < 0xD00000) /* between MCD212 and VMPEG */ \
						 || (address >= 0xD00000 && address < 0xF00000) /* VMPEG is not connected */

uint8_t PhilipsCDI::read8(int address)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return 0; }

	// 68070 (On-chip)
	if ((address & 0xC0000000) == 0x80000000)
		return cpu.read8(address);

	// Slave microcontroller bus
	else if (address >= 0x00310000 && address <= 0x003100FF)
		return slave ? slave->read8(address) : ikat ? ikat->read8(address) : 0;

	// CD+Audio microcontroller bus
	else if (address >= 0x00300000 && address <= 0x0030FFFF && dsp)
		return dsp->read8(address & 0x00FF3FFF);

	// The Video Processing unit
	else if (address >= 0x004FFF00 && address <= 0x004FFFFF && vpu)
		return vpu->read8(address);

	// RAM/ROM/everything else?
	return address < memsize ? memory[address] : 0;
}

uint16_t PhilipsCDI::read16(int address)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return 0; }

	// 68070 (On-chip)
	/*if ((address & 0xC0000000) == 0x80000000)
		return cpu.read16(address);

	// Slave microcontroller bus
	else if ((address & 0x00FFFF00) == 0x00310000)
		return slave ? slave->read16(address) : ikat ? ikat->read16(address) : 0;*/

	// CD+Audio microcontroller bus
	if (address >= 0x00300000 && address <= 0x0030FFFF && dsp)
		return cdic ? cdic->read16(address & 0x00FF3FFF) : ciap ? ciap->read16(address & 0x00FF3FFF) : 0;

	// The Video Processing unit
	else if (address >= 0x004FFF00 && address <= 0x004FFFFF && vpu)
		return vpu->read16(address);

	else return (read8(address) << 8) | read8(address+1);

	return 0;
}

uint32_t PhilipsCDI::read32(int address)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return 0; }

	// CD+Audio microcontroller bus
	if (address >= 0x00300000 && address <= 0x0030FFFF && cdic)
		return cdic->read32(address & 0x00FF3FFF);

	return (read16(address) << 16) | read16(address+2);
}

void PhilipsCDI::write8(int address, uint8_t value)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return; }

	// 68070 (On-chip)
	if ((address & 0xC0000000) == 0x80000000)
		cpu.write8(address, value);

	// Slave microcontroller bus
	else if ((address & 0x00FFFF00) == 0x00310000)
	{
		if (slave)
			slave->write8(address, value);
		if (ikat)
			ikat->write8(address, value);
	}

	// CD+Audio microcontroller bus
	else if ((address & 0x00FF0000) == 0x00300000 && dsp)
	{
		address &= 0x00FF3FFF;
		dsp->write8(address, value);
	}

	// Dead Timekeeper/NVRAM will not allow writing
	// else if ((address & 0x00FFFF00) != 0x00320000)
	else if (address < memsize)
		memory[address] = value;
}

void PhilipsCDI::write16(int address, uint16_t value)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return; }

	// CD+Audio microcontroller bus
	if ((address & 0x00FF0000) == 0x00300000)
	{
		address &= 0x00FF3FFF;
		if (cdic)
			cdic->write16(address, value);
		if (ciap)
			ciap->write16(address, value);
	}

	// The Video Processing unit
	else if ((address & 0x00FFFF00) == 0x004FFF00 && vpu)
		vpu->write16(address, value);

	else
	{
		write8(address, value >> 8 & 0xFF);
		write8(address+1, value & 0xFF);
	}
}

void PhilipsCDI::write32(int address, uint32_t value)
{
	if (CHECK_UNMAPPED_COND) { m68k_pulse_bus_error(); return; }

	// CD+Audio microcontroller bus
	if ((address & 0x00FF0000) == 0x00300000 && cdic)
	{
		address &= 0x00FF3FFF;
		cdic->write32(address, value);
	}

	else
	{
		write16(address, value >> 16 & 0xFFFF);
		write16(address+2, value & 0xFFFF);
	}
}

void PhilipsCDI::play_disc()
{
	if (slave)
		slave->send_play_button();
}

void PhilipsCDI::swap_disc(const std::string &path)
{
	// Clear CD+Audio controller attributes of current disc prior to ejecting
	if (cdic) cdic->reset();

	disc.eject();

	// Read new disc
	if (!disc.open(path)) return;
	if (slave) slave->send_disc_status(true);
	if (ikat) ikat->send_disc_status(true);
}