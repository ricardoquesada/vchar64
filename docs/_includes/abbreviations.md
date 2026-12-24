*[VIC-II]: Video Interface Chip II (MOS 6567/6569), the graphics chip inside the Commodore 64 and Commodore 128.
*[ECM]: Extended Color Mode ($D011 bit 6), limiting the charset to 64 glyphs while allowing 4 independent background colors per cell.
*[MCM]: Multicolor Mode ($D016 bit 4), trading horizontal resolution (4x8 double-wide pixels) for up to 4 colors per character cell.
*[CTM]: CharPad project file format (v4–v9 / CharPad Pro).
*[PRG]: Commodore binary program format with a 2-byte little-endian load address header.
*[PETSCII]: PET Standard Code of Information Interchange, Commodore's 8-bit character encoding.
*[VPL]: VICE Palette file (`.vpl`) defining custom RGB values for all 16 VIC-II colors.
*[VSF]: VICE Snapshot File (`.vsf`) capturing 64 KiB RAM, Color RAM, CIA2 bank, and VIC-II registers.
*[RLE]: Run-Length Encoding, a compact lossless compression scheme suited to 6502 decompression loops.
*[ANTIC]: Alphanumeric Television Interface Controller, the Atari 8-bit display-list video processor.
*[GTIA]: Graphic Television Interface Adapter, the Atari 8-bit 128-color video chip.
*[TED]: Text Editing Device (MOS 7360), the 121-color graphics and sound chip in the Commodore 16 and Plus/4.
*[VDC]: MOS 8563 Video Display Controller powering the Commodore 128 80-column RGBI display.
*[CRT]: Cathode-Ray Tube display with PAL horizontal chroma bleed and raster scanlines.
*[CLI]: Command-Line Interface (`vchar64-cli`) for headless Makefiles and CI pipelines.
*[VmxHi]: Video Matrix (Screen RAM) high nybble (bits 7..4): foreground (bit 1) in Bitmap Hi-Res or pixel pair 01 in Bitmap Multicolor.
*[VmxLo]: Video Matrix (Screen RAM) low nybble (bits 3..0): background (bit 0) in Bitmap Hi-Res or pixel pair 10 in Bitmap Multicolor.
*[CmxLo]: Color Matrix ($D800 Color RAM) low nybble (bits 3..0): pixel pair 11 color in Bitmap Multicolor (or per-cell foreground in Text modes).
*[FourCC]: Four-Character Code — a 4-byte ASCII chunk identifier (such as `MNAM`, `ENTY`, or `ANIM`) paired with a 32-bit byte length for forward-compatible binary parsing.
