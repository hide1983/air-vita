/* Keeps an 8 KB gap between the end of the code and the data segment.
 *
 * vita-elf-create appends its module tables (SCE data, a few KB) after the
 * text segment, but VitaSDK's armelf.x starts the data segment at the next
 * 64 KB boundary. When the code happens to end just short of a boundary,
 * there's no room, and it fails with "Cannot allocate N bytes for SCE data
 * at end of segment 0; segment 1 overlaps". This pads the code so it always
 * ends 8 KB before a boundary, at a cost of up to 64 KB of eboot.
 *
 * From juanjsebgarcia/vita-moonlight (commit d85ac2b, GPL-3.0). */
SECTIONS
{
  /* Inside a section, "." is the offset from the section's start, so the
   * padding is worked out from the absolute address */
  .sce_gap : { BYTE(0) . += ALIGN(ABSOLUTE(.) + 0x2000, 0x10000) - 0x2000 - ABSOLUTE(.); }
}
INSERT AFTER .eh_frame;
