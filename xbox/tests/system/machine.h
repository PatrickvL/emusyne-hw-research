// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 OR GPL-2.0-or-later
// Questions the system sections left open: how much RAM the console has, the GPU's AGP command before the probe
// starts the GPU, what port 61h's bits do over time, the tray state beside a read of the DVD drive, what a disk read's
// IO_STATUS_BLOCK.Information follows, and the video encoder's registers in each video mode. Uses system.h's helpers.
// None of these sections has been run on a console yet; reference/ has nothing for them.
//
// Nothing here writes to EEPROM, flash, a disk, the fan or the SMC, and PCI configuration is only read. The writes:
// one page allocated above 64 MB and freed again (sy_early), port 43h's read-back command for PIT channel 2's status
// (sy_port61, console build only) and the video modes sy_modes sets (each mode the AV pack lists, then the probe's own
// again, as main.c's video_set does).
//
// sy_early: main.c runs it first, before inherit, the video mode set and the GPU start, so these are the values the
//   program was started with. "agp B:D.F 4" then configuration words 40h-4Ch of 1:0.0 (the GPU; 4Ch its AGP command),
//   0:30.0 (the AGP bridge) and, in the console build, 0:0.0 (the host bridge). "ram 0:0.0 84h V" (console build
//   only), "ram 0:30.0 20h M 24h P" (the bridge's memory and prefetchable windows), "ram pfb 100200h C0 100204h C1
//   10020Ch S" (the GPU's memory configuration and size registers), "ram pages total T available A" (MmQueryStatistics,
//   decimal, 4 KB pages), "ram hardware flags F gpu G mcp M" (XboxHardwareInfo), "ram above 64 MB P" (the physical
//   address of a page the kernel gave from 04000000h-07FFFFFFh, or "none"). Then the encoder as the program found it:
//   "encoder launch ..." as sy_modes writes it.
// sy_port61: "pit2 status S" (PIT channel 2's status byte by the read-back command, count not latched); "b2b reads
//   512 ticks T changes N" then " t,VV" at each change of port 61h (t in TSC ticks from the start, 64 at most), the
//   reads back to back with interrupts off; then for spacings of 1 to 240 us, "every D us: changes C bit4 B4 bit5 B5
//   or O and A values ..." (64 reads D us apart, interrupts off: C changes of the byte, B4 and B5 changes of bits 4
//   and 5, the bytes ORed and ANDed, then the 64 bytes). A PC's refresh toggle (bit 4) changes every 15 us. The
//   PROBE_EMULATOR build leaves port 61h out, as sy_pm does.
// sy_tray: "smc" then SMC reads as sy_smbus writes them: 03h (tray) three times, 04h (AV pack), 0Fh, 1Bh; "cdrom open
//   S read R bytes B ticks T" (2048 bytes at offset 0 of \Device\CdRom0 through the kernel, 15 s at most; R pending:
//   the request had not ended and its buffer is left alone); "smc after" 03h twice more. Screen line: SMC 03h and
//   whether the drive read a disc (STATUS_SUCCESS), said it had none (C0000013h) or something else.
// sy_hdd_info: 512- to 4096-byte reads of \Device\Harddisk0\partition0 at sectors around 2000h (4 MB, where sy_hdd
//   reads; nothing is written), in an order that is not sector order: "SECTOR SIZE pre P status S bytes B extra E",
//   P the value IO_STATUS_BLOCK.Information held before the call, B its value after, E = B - SIZE (decimal). sy_hdd's
//   512-byte reads at sectors 2000h-2005h, in order, gave +0 to +5; its larger reads, all at sectors with sector & 7 =
//   6, gave +6. This sets apart sector & 7, a count of reads, and a value carried over from before the call.
// sy_modes (last, after the sound sections): "modes N" then "WxH@R" for each mode XVideoListModes gives at 32 bits
//   for this AV pack and refresh. Then for each, "encoder mode ..." after XVideoSetMode and 100 ms, and the GPU's
//   video registers as sy_vblank's lines (system.h's sy_video_registers); "skipped WxH: no memory" when a frame
//   would not fit. Last "encoder probe ..." once the probe's own mode is set again.
// "encoder TAG mode WxHxBPP@R settings E at AA errors N" (XVideoGetMode, XVideoGetEncoderSettings, the encoder's
//   SMBus address: 8Ah Conexant, D4h Focus, E0h Xcalibur) then its 256 registers, 32 a line (EE a failed read), as
//   sy_smbus writes them; "encoder TAG ... absent" when none answers.

// ---------------------------------------------------------------- the encoder's registers in the current mode
static uint8_t mach_encoder_address(void)
{
    static const uint8_t encoders[] = {0x8a, 0xd4, 0xe0};
    for (int e = 0; e < 3; e++) {
        ULONG value;
        if (NT_SUCCESS(HalReadSMBusValue(encoders[e], 0, FALSE, &value))) return encoders[e];
    }
    return 0;
}
static void mach_encoder_dump(const char *tag)
{
    const VIDEO_MODE mode = XVideoGetMode();
    const uint8_t address = mach_encoder_address();
    data("encoder %s mode %dx%dx%d@%d settings %08X", tag, mode.width, mode.height, mode.bpp, mode.refresh,
         (unsigned)XVideoGetEncoderSettings());
    if (!address) { data(" absent\r\n"); return; }
    static uint8_t bytes[256];
    unsigned errors = 0;
    for (int k = 0; k < 256; k++) {
        ULONG value = 0xff;
        if (errors > 16) value = 0xee;
        else if (!NT_SUCCESS(HalReadSMBusValue(address, (UCHAR)k, FALSE, &value))) { errors++; value = 0xee; }
        bytes[k] = (uint8_t)value;
    }
    data(" at %02X errors %u\r\n", address, errors);
    for (int k = 0; k < 256; k++) data("%02X%s", bytes[k], k % 32 == 31 ? "\r\n" : " ");
}

// ---------------------------------------------------------------- sy_early: RAM size and AGP at start-up
static void sy_early(void)
{
    if (!section_begin("sy_early")) return;
    static const uint8_t functions[][3] = {
        {1, 0, 0}, {0, 30, 0},
#ifndef PROBE_EMULATOR
        {0, 0, 0},
#endif
    };
    for (unsigned f = 0; f < sizeof functions / 3; f++) {
        uint32_t w[4];
        for (int k = 0; k < 4; k++) w[k] = sy_pci(functions[f][0], functions[f][1], functions[f][2], 0x40 + k * 4);
        char label[24];
        snprintf(label, sizeof label, "agp %d:%d.%d", functions[f][0], functions[f][1], functions[f][2]);
        data_words(label, w, 4);
    }
    const uint32_t agp_command = sy_pci(1, 0, 0, 0x4c);
#ifndef PROBE_EMULATOR
    const uint32_t top = sy_pci(0, 0, 0, 0x84);
    data("ram 0:0.0 84h %08X\r\n", (unsigned)top);
#endif
    data("ram 0:30.0 20h %08X 24h %08X\r\n", (unsigned)sy_pci(0, 30, 0, 0x20), (unsigned)sy_pci(0, 30, 0, 0x24));
    const uint32_t size = sy_g(0x10020c);
    data("ram pfb 100200h %08X 100204h %08X 10020Ch %08X\r\n", (unsigned)sy_g(0x100200), (unsigned)sy_g(0x100204), (unsigned)size);
    MM_STATISTICS stats;
    memset(&stats, 0, sizeof stats);
    stats.Length = sizeof stats;
    const NTSTATUS queried = MmQueryStatistics(&stats);
    if (NT_SUCCESS(queried))
        data("ram pages total %u available %u\r\n", (unsigned)stats.TotalPhysicalPages, (unsigned)stats.AvailablePages);
    else data("ram pages not read %08X\r\n", (unsigned)queried);
    data("ram hardware flags %08X gpu %02X mcp %02X\r\n", (unsigned)XboxHardwareInfo.Flags, XboxHardwareInfo.GpuRevision,
         XboxHardwareInfo.McpRevision);
    // One page from above 64 MB, if the kernel has any there; freed at once.
    void *const above = MmAllocateContiguousMemoryEx(0x1000, 0x04000000, 0x07ffffff, 0, PAGE_READWRITE);
    if (above) {
        data("ram above 64 MB %08X\r\n", (unsigned)MmGetPhysicalAddress(above));
        MmFreeContiguousMemory(above);
    } else data("ram above 64 MB none\r\n");
    mach_encoder_dump("launch");
    out("sy_early: AGP command %08X, pfb size %08X", (unsigned)agp_command, (unsigned)size);
    out("sy_early: %u pages, a page above 64 MB: %s", NT_SUCCESS(queried) ? (unsigned)stats.TotalPhysicalPages : 0u,
        above ? "yes" : "no");
    section_end("sy_early");
}
