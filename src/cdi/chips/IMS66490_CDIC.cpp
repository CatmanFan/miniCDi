#include "cdi/common.hpp"

#define AUDIOCONTROLLER_CLEAR		AudioController.buffer = 0; \
									/*AudioController.sector_interval = 0;*/ \
									AudioController.running = false; \
									AudioController.poll_end = false;

#define AUDIOCONTROLLER_SETBUF(X)	if (AudioController.buffer == 0) { AudioController.buffer = X; }

CDIC::CDIC(SCC68070* _68070, uint8_t* memory, CDiDisc *disc) : _68070(_68070), memory(memory), XBUF(0), AudioController({0}), disc(disc), CdicController({0})
{
}

bool CDIC::disc_check_filter()
{
	if (disc->Sector[CDiDisc::H_MODE] == 2 && CdicController.is_mode2)
	{
		// Use order from MAME

		// Skip if FILE register mask does not match subheader file byte
		if ((disc->Sector[CDiDisc::SH_FILE2] << 8) != FILE)
			return false;

		// Autoread if EOF, EOR or Trigger bits set
		if (disc->Sector[CDiDisc::SH_SUBMODE2] & 0b10010001)
		{
			if (disc->Sector[CDiDisc::SH_SUBMODE2] & 0b10000000)
			{
				MiniCDI::Log("[CDIC] EOF (MODE2)");
				CdicController.reading = false;
			}

			return true;
		}

		// Ignore message or empty sector (Green Book II.4.9.1, MAME)
		if (!(disc->Sector[CDiDisc::SH_SUBMODE2] & 0b00001110))
			return false;

		// Skip if CHAN register mask does not match subheader channel byte
		if (!(CHAN & (1<<disc->Sector[CDiDisc::SH_CHAN2])))
			return false;
	}

	return true;
}

void CDIC::disc_process_sector()
{
	if (!CdicController.reading)
		return;

	if (disc_check_filter()) // This skips if MODE2 is not satisfied
	{
		DBUF &= ~0x0004; // Reset audio (per MAME)
		DBUF ^= 0x0001; // Update buffer index (per MAME). This has to be done BEFORE targetAddr is defined otherwise disc will not init.

		uint32_t targetAddr = 0x300000 + ((DBUF & 0x01)*0xA00);
		MiniCDI::Log("[CDIC] Read %02X:%02X:%02X to $%08X", disc->Sector[CDiDisc::H_MIN], disc->Sector[CDiDisc::H_SEC], disc->Sector[CDiDisc::H_FRAME], targetAddr);

		// Fetch mainchannel data from frame, followed by subchannel data.
		// These bytes should be separated if the sector is passed as audio
		memcpy(memory + targetAddr, &disc->Sector[CDiDisc::H_MIN], 8);

		// At this point the CDIC should switch to the ADPCM buffer if the fetched sector is of audio type.
		// Submode filter (Form=1, Data=0, Audio=1, Video=0) is defined in Figure IV.3 of the Green Book
		if (CdicController.is_mode2
		&& disc->Sector[CDiDisc::H_MODE] == 2
		&& (disc->Sector[CDiDisc::SH_SUBMODE2] & 0b00101110) == 0b00100100
		&& (ACHAN & (1 << disc->Sector[CDiDisc::SH_CHAN2])))
		{
			DBUF |= 0x0004; // Set audio bit in DBUF to declare reception into ADPCM buffer
			targetAddr += 0x2800; // Jump to ADPCM buffer address

			// ADPCM buffer is automatically decoded and played when AUDCTL is set to enable playback.
			AUDIOCONTROLLER_SETBUF((DBUF & 0x01) ? 2 : 1);
		}

		memcpy(memory + targetAddr + 8, &disc->Sector[CDiDisc::SH_FILE2], 2332);

		/*targetAddr += 2332;
		// switch (mode) default:
		memory[targetAddr++] = 0x41; // Control
		memory[targetAddr++] = 0x01; // Track
		memory[targetAddr++] = 0x01; // Index
		memory[targetAddr++] = disc->Sector[CDiDisc::H_MIN];
		memory[targetAddr++] = disc->Sector[CDiDisc::H_SEC];
		memory[targetAddr++] = disc->Sector[CDiDisc::H_FRAME];
		memory[targetAddr++] = 0x00;
		memory[targetAddr++] = disc->Sector[CDiDisc::H_MIN];
		memory[targetAddr++] = disc->Sector[CDiDisc::H_SEC];
		memory[targetAddr++] = disc->Sector[CDiDisc::H_FRAME];
		memory[targetAddr++] = 0xFF; // CRC
		memory[targetAddr++] = 0xFF; // CRC*/

		DBUF |= 0x4000; // send DATA to CPU
		XBUF |= 0x8000; // sector filled for processing (causes IRQ)
		_68070->interrupt(SCC68070::IPL_IN4N, true);
	}

	// Stop reading if seeking sector
	if (!CdicController.reading || CdicController.seek) {
		disc->close_file();
		CdicController = {0};
	} else {
		disc->lba++;
		disc->read_sector();
	}
}

void CDIC::update_soundmap_unit()
{
	if (AudioController.sector_interval > 0)
		AudioController.sector_interval--;

	if (AudioController.running && AudioController.buffer != 0 && AudioController.sector_interval == 0)
	{
		const uint8_t coding = memory[(AudioController.buffer == 2 ? 0x303200 : 0x302800) + 11];
		if (coding == 0xFF)
		{
			printf("[CDIC:DSP] Encountered $FF coding, reset\n");
			AUDIOCONTROLLER_CLEAR

			AUDCTL &= ~0x0800; // reset Playback Start bit (cdiemu does not unset this bit?)
			AUDCTL |= 0x0001; // set Playback End bit

			// Trigger ABUF interrupt bit regardless (cdiemu behaviour)
			ABUF |= 0x8000;
			if (AUDCTL & 0x2000) _68070->interrupt(SCC68070::IPL_IN4N, true);
		}
		else
		{
			// Select sector interval for ADPCM (per Slamy documentation).
			// CDDA has sample data on every sector so can be ignored.
			AudioController.sector_interval = 2;
			if (coding & 0b000100) { AudioController.sector_interval <<= 1; } // XA 18.9 kHz
			if (!(coding & 0b010000)) { AudioController.sector_interval <<= 1; } // XA 4bps
			if (!(coding & 0b000001)) { AudioController.sector_interval <<= 1; } // XA Mono

			if (ADPCM.decode_sector(&memory[AudioController.buffer == 2 ? 0x303200 : 0x302800]))
				ADPCM.play();

			// finished playback of single ADPCM buffer. This automatically triggers an IRQ.
			// If for any reason this interrupt fails to pass, it will break Hotel Mario with its "dirty disc" error.
			ABUF |= 0x8000;
			if (AUDCTL & 0x2000)
			{
				printf("[CDIC:DSP] Audio sector playback finished (IRQ). Sector interval: %d\n", AudioController.sector_interval);
				_68070->interrupt(SCC68070::IPL_IN4N, true);
			}
		}

		if (AudioController.poll_end) {
			AUDIOCONTROLLER_CLEAR
		} else {
			AudioController.buffer = 0;
		}
	}
}

uint16_t CDIC::read16(uint32_t addr)
{
	switch (addr)
	{
		default:
			return (memory[addr] << 8) | memory[addr+1];

		case 0x303C00: case 0x303C01:
			printf("[CDIC] CMD => %04X\n", CMD);
			return CMD;

		case 0x303C06: case 0x303C07:
			printf("[CDIC] FILE => %04X\n", FILE);
			return FILE;

		case 0x303C0C: case 0x303C0D:
			printf("[CDIC] ACHAN => %04X\n", ACHAN);
			return ACHAN;

		case 0x303C80: case 0x303C81:
			printf("[CDIC] DSEL => %04X\n", DSEL);
			return DSEL;

		case 0x303FF4: case 0x303FF5:
		{
			printf("[CDIC] ABUF => %04X\n", ABUF);
			const uint16_t value = ABUF;
			if (ABUF & 0x8000) {
				ABUF &= ~0x8000;
				_68070->interrupt(SCC68070::IPL_IN4N, false);
			}
			return value;
		}

		case 0x303FF6: case 0x303FF7:
		{
			printf("[CDIC] XBUF => %04X\n", XBUF);
			const uint16_t value = XBUF;
			if (XBUF & 0x8000) {
				XBUF &= ~0x8000;
				_68070->interrupt(SCC68070::IPL_IN4N, false);
			}
			return value;
		}

		case 0x303FF8: case 0x303FF9:
			printf("[CDIC] DMACTL => %04X\n", DMACTL);
			return DMACTL;

		case 0x303FFA: case 0x303FFB:
		{
			printf("[CDIC] AUDCTL => %04X\n", AUDCTL);
			const uint16_t value = AUDCTL;
			AUDCTL &= ~1;
			return value;
		}

		case 0x303FFC: case 0x303FFD:
			printf("[CDIC] IVEC => %04X\n", IVEC);
			return IVEC;

		case 0x303FFE: case 0x303FFF:
			printf("[CDIC] DBUF => %04X\n", DBUF);
			return DBUF;
	}
}

void CDIC::write16(uint32_t addr, uint16_t value)
{
	switch (addr)
	{
		default:
			memory[addr] = value >> 8 & 0xFF;
			memory[addr+1] = value & 0xFF;
			break;

		case 0x303C00: case 0x303C01:
			printf("[CDIC] CMD <= %04X\n", value);
			CMD = value;
			break;

		case 0x303C06: case 0x303C07:
			printf("[CDIC] FILE $%04X\n", value);
			FILE = value;
			break;

		case 0x303C0C: case 0x303C0D:
			printf("[CDIC] ACHAN $%04X\n", value);
			ACHAN = value;
			break;

		case 0x303C80: case 0x303C81:
			printf("[CDIC] DSEL <= %04X\n", value);
			DSEL = value;
			break;

		case 0x303FF4: case 0x303FF5:
			printf("[CDIC] ABUF <= %04X\n", value);
			ABUF = value;
			break;

		case 0x303FF6: case 0x303FF7:
			printf("[CDIC] XBUF <= %04X\n", value);
			XBUF = value;
			break;

		case 0x303FF8: case 0x303FF9:
			printf("[CDIC] DMACTL $%04X = DMA @%04X\n", value, value & 0x3FFF);
			DMACTL = value;
			if (value & 0x8000)
			{
				_68070->DMA1.memory_transfer(0x300000 + (value & 0x3FFF));

				if ((value & 0x3F00) == 0x2800 || (value & 0x3F00) == 0x3200)
				{
					AUDIOCONTROLLER_SETBUF((value & 0x3F00) == 0x3200 ? 2 : 1);
				}
			}
			break;

		case 0x303FFA: case 0x303FFB:
			printf("[CDIC] AUDCTL $%04X\n", value);
			AUDCTL = value;
			if (value & 0x0800)
			{
				AudioController.sector_interval = 0;
				AudioController.buffer = 1;
				AudioController.running = true;

				printf("[CDIC:DSP] Starting playback from %s\n", (value & 0x2000) ? "CPU" : "disc");
			}
			else
			{
				if (ACHAN != 0)
				{
					printf("[CDIC:DSP] Aborting playback\n");
					AUDIOCONTROLLER_CLEAR
				}
				else
				{
					printf("[CDIC:DSP] Polling end of playback\n");
					AudioController.poll_end = true;
				}
			}
			break;

		case 0x303FFC: case 0x303FFD:
			printf("[CDIC] IVEC <= %04X\n", value);
			IVEC = value;
			_68070->Ipl.vectors[SCC68070::IPL_IN4N] = value & 0x00FF;
			break;

		case 0x303FFE: case 0x303FFF:
			printf("[CDIC] DBUF <= %04X\n", value);
			DBUF = value;
			if (value & 0x8000)
			{
				switch (CMD)
				{
					case 0x23: // Known as "Reset Mode 1" in MAME
					case 0x24: // Known as "Reset Mode 2" in MAME
						switch (CMD) {
							case 0x23: printf("[CDIC] End disc rotation (0x%02X)\n", CMD); break;
							case 0x24: printf("[CDIC] End disc reading? (0x%02X)\n", CMD); break;
						}

						// Set disc status to inactive
						CdicController.reading = false;
						CdicController.seek = false;
						CdicController.delayed_sectors = 3;
						CdicController.is_mode2 = CMD == 0x24;
						break;

					case 0x27:
						printf("[CDIC] Fetch Table of Contents (0x%02X)\n", CMD);
						assert(0 && "[CDIC] Command 0x27 is currently unimplemented.");
						break;

					case 0x28:
						printf("[CDIC] Start CDDA playback (0x%02X)\n", CMD);
						assert(0 && "[CDIC] Command 0x28 is currently unimplemented.");
						break;

					case 0x2B:
						printf("[CDIC] Stop CDDA playback? (0x%02X)\n", CMD);
						CdicController.reading = false; // Replicate MAME behaviour
						break;

					case 0x29:
					case 0x2A:
					case 0x2C:
						switch (CMD)
						{
							case 0x29:
								printf("[CDIC] MODE1 %08X\n", TIME);
								CdicController.is_mode2 = false;
								CdicController.seek = false;
								break;
							case 0x2A:
								printf("[CDIC] MODE2 %08X\n", TIME);
								CdicController.is_mode2 = true;
								CdicController.seek = false;
								break;
							case 0x2C:
								printf("[CDIC] MODE1 Seek? %08X\n", TIME);
								CdicController.is_mode2 = false;
								CdicController.seek = true;
								break;
						}

						// Set disc status to active. This will cause it to start reading each sector at 75Hz.
						CdicController.reading = true;
						disc->open_file(TIME >> 24, TIME >> 16, TIME >> 8);
						break;

					case 0x2E:
						printf("[CDIC] ABORT\n"); // actually updates parameters?
						if (ACHAN != 0 && (AUDCTL & 0x0800) == 0) {
							AUDIOCONTROLLER_CLEAR
						}
						break;
				}

				// Acknowledge the command
				DBUF &= ~0x8000;
			}

			if (!(value & 0x4000))
			{
				// Reset only the disc read status
				CdicController = {0};
			}
			break;
	}
}

uint32_t CDIC::read32(uint32_t addr)
{
	switch (addr)
	{
		default:
			return (read16(addr) << 16) | read16(addr+2);

			case 0x303C02:
				printf("[CDIC] TIME => %08X\n", TIME);
				return TIME;

			case 0x303C08:
				printf("[CDIC] CHAN => %08X\n", CHAN);
				return CHAN;
	}
}

void CDIC::write32(uint32_t addr, uint32_t value)
{
	switch (addr)
	{
		default:
			write16(addr, value >> 16 & 0xFFFF);
			write16(addr+2, value & 0xFFFF);
			break;

		case 0x303C02:
			printf("[CDIC] TIME <= %08X\n", value);
			TIME = value;
			break;

		case 0x303C08:
			printf("[CDIC] CHAN $%08X\n", value);
			CHAN = value;
			break;
	}
}