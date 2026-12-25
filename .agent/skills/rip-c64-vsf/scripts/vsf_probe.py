#!/usr/bin/env python3
"""Inspect, disassemble, and render live screens from a C64 VICE .vsf snapshot.

Supports VICE 2.x (MAINCPU at 0x25, VIC-II v1.1) and VICE 3.x (MAINCPU at 0x3A,
VIC-II v1.3+ / 123 KB raster snapshots), including EasyFlash (CARTEF) snapshots.

Usage:
  vsf_probe.py <snapshot.vsf> [--render /tmp/live.png] [--disasm START END]
"""

import argparse
import os
import struct
import sys

PALETTE_C64 = [
    (0, 0, 0),
    (255, 255, 255),
    (136, 0, 0),
    (170, 255, 238),
    (204, 68, 204),
    (0, 204, 85),
    (0, 0, 170),
    (238, 238, 119),
    (221, 136, 85),
    (102, 68, 0),
    (255, 119, 119),
    (51, 51, 51),
    (119, 119, 119),
    (170, 255, 102),
    (0, 136, 255),
    (187, 187, 187),
]

OPS_6502 = {
    0x00: ("BRK", 1, "imp"), 0x01: ("ORA", 2, "inx"), 0x05: ("ORA", 2, "zp"),
    0x06: ("ASL", 2, "zp"),  0x08: ("PHP", 1, "imp"), 0x09: ("ORA", 2, "imm"),
    0x0A: ("ASL", 1, "acc"), 0x0D: ("ORA", 3, "abs"), 0x0E: ("ASL", 3, "abs"),
    0x10: ("BPL", 2, "rel"), 0x11: ("ORA", 2, "iny"), 0x15: ("ORA", 2, "zpx"),
    0x16: ("ASL", 2, "zpx"), 0x18: ("CLC", 1, "imp"), 0x19: ("ORA", 3, "aby"),
    0x1D: ("ORA", 3, "abx"), 0x1E: ("ASL", 3, "abx"), 0x20: ("JSR", 3, "abs"),
    0x21: ("AND", 2, "inx"), 0x24: ("BIT", 2, "zp"),  0x25: ("AND", 2, "zp"),
    0x26: ("ROL", 2, "zp"),  0x28: ("PLP", 1, "imp"), 0x29: ("AND", 2, "imm"),
    0x2A: ("ROL", 1, "acc"), 0x2C: ("BIT", 3, "abs"), 0x2D: ("AND", 3, "abs"),
    0x2E: ("ROL", 3, "abs"), 0x30: ("BMI", 2, "rel"), 0x31: ("AND", 2, "iny"),
    0x35: ("AND", 2, "zpx"), 0x36: ("ROL", 2, "zpx"), 0x38: ("SEC", 1, "imp"),
    0x39: ("AND", 3, "aby"), 0x3D: ("AND", 3, "abx"), 0x3E: ("ROL", 3, "abx"),
    0x40: ("RTI", 1, "imp"), 0x41: ("EOR", 2, "inx"), 0x45: ("EOR", 2, "zp"),
    0x46: ("LSR", 2, "zp"),  0x48: ("PHA", 1, "imp"), 0x49: ("EOR", 2, "imm"),
    0x4A: ("LSR", 1, "acc"), 0x4C: ("JMP", 3, "abs"), 0x4D: ("EOR", 3, "abs"),
    0x4E: ("LSR", 3, "abs"), 0x50: ("BVC", 2, "rel"), 0x51: ("EOR", 2, "iny"),
    0x55: ("EOR", 2, "zpx"), 0x56: ("LSR", 2, "zpx"), 0x58: ("CLI", 1, "imp"),
    0x59: ("EOR", 3, "aby"), 0x5D: ("EOR", 3, "abx"), 0x5E: ("LSR", 3, "abx"),
    0x60: ("RTS", 1, "imp"), 0x61: ("ADC", 2, "inx"), 0x65: ("ADC", 2, "zp"),
    0x66: ("ROR", 2, "zp"),  0x68: ("PLA", 1, "imp"), 0x69: ("ADC", 2, "imm"),
    0x6A: ("ROR", 1, "acc"), 0x6C: ("JMP", 3, "ind"), 0x6D: ("ADC", 3, "abs"),
    0x6E: ("ROR", 3, "abs"), 0x70: ("BVS", 2, "rel"), 0x71: ("ADC", 2, "iny"),
    0x75: ("ADC", 2, "zpx"), 0x76: ("ROR", 2, "zpx"), 0x78: ("SEI", 1, "imp"),
    0x79: ("ADC", 3, "aby"), 0x7D: ("ADC", 3, "abx"), 0x7E: ("ROR", 3, "abx"),
    0x81: ("STA", 2, "inx"), 0x84: ("STY", 2, "zp"),  0x85: ("STA", 2, "zp"),
    0x86: ("STX", 2, "zp"),  0x88: ("DEY", 1, "imp"), 0x8A: ("TXA", 1, "imp"),
    0x8C: ("STY", 3, "abs"), 0x8D: ("STA", 3, "abs"), 0x8E: ("STX", 3, "abs"),
    0x90: ("BCC", 2, "rel"), 0x91: ("STA", 2, "iny"), 0x94: ("STY", 2, "zpx"),
    0x95: ("STA", 2, "zpx"), 0x96: ("STX", 2, "zpy"), 0x98: ("TYA", 1, "imp"),
    0x99: ("STA", 3, "aby"), 0x9A: ("TXS", 1, "imp"), 0x9D: ("STA", 3, "abx"),
    0xA0: ("LDY", 2, "imm"), 0xA1: ("LDA", 2, "inx"), 0xA2: ("LDX", 2, "imm"),
    0xA4: ("LDY", 2, "zp"),  0xA5: ("LDA", 2, "zp"),  0xA6: ("LDX", 2, "zp"),
    0xA8: ("TAY", 1, "imp"), 0xA9: ("LDA", 2, "imm"), 0xAA: ("TAX", 1, "imp"),
    0xAC: ("LDY", 3, "abs"), 0xAD: ("LDA", 3, "abs"), 0xAE: ("LDX", 3, "abs"),
    0xB0: ("BCS", 2, "rel"), 0xB1: ("LDA", 2, "iny"), 0xB4: ("LDY", 2, "zpx"),
    0xB5: ("LDA", 2, "zpx"), 0xB6: ("LDX", 2, "zpy"), 0xB8: ("CLV", 1, "imp"),
    0xB9: ("LDA", 3, "aby"), 0xBA: ("TSX", 1, "imp"), 0xBC: ("LDY", 3, "abx"),
    0xBD: ("LDA", 3, "abx"), 0xBE: ("LDX", 3, "aby"), 0xC0: ("CPY", 2, "imm"),
    0xC1: ("CMP", 2, "inx"), 0xC4: ("CPY", 2, "zp"),  0xC5: ("CMP", 2, "zp"),
    0xC6: ("DEC", 2, "zp"),  0xC8: ("INY", 1, "imp"), 0xC9: ("CMP", 2, "imm"),
    0xCA: ("DEX", 1, "imp"), 0xCC: ("CPY", 3, "abs"), 0xCD: ("CMP", 3, "abs"),
    0xCE: ("DEC", 3, "abs"), 0xD0: ("BNE", 2, "rel"), 0xD1: ("CMP", 2, "iny"),
    0xD5: ("CMP", 2, "zpx"), 0xD6: ("DEC", 2, "zpx"), 0xD8: ("CLD", 1, "imp"),
    0xD9: ("CMP", 3, "aby"), 0xDD: ("CMP", 3, "abx"), 0xDE: ("DEC", 3, "abx"),
    0xE0: ("CPX", 2, "imm"), 0xE1: ("SBC", 2, "inx"), 0xE4: ("CPX", 2, "zp"),
    0xE5: ("SBC", 2, "zp"),  0xE6: ("INC", 2, "zp"),  0xE8: ("INX", 1, "imp"),
    0xE9: ("SBC", 2, "imm"), 0xEA: ("NOP", 1, "imp"), 0xEC: ("CPX", 3, "abs"),
    0xED: ("SBC", 3, "abs"), 0xEE: ("INC", 3, "abs"), 0xF0: ("BEQ", 2, "rel"),
    0xF1: ("SBC", 2, "iny"), 0xF5: ("SBC", 2, "zpx"), 0xF6: ("INC", 2, "zpx"),
    0xF8: ("SED", 1, "imp"), 0xF9: ("SBC", 3, "aby"), 0xFD: ("SBC", 3, "abx"),
    0xFE: ("INC", 3, "abx"),
}


def parse_vsf(path):
    """Parse VICE .vsf modules and return (modules_list, ram, vic_tuple, cia2)."""
    with open(path, "rb") as f:
        data = f.read()

    pos = data.find(b"MAINCPU")
    if pos == -1:
        raise ValueError("MAINCPU module not found; is this a valid VICE .vsf?")

    modules = []
    ram = None
    vic_tuple = None
    cia2 = None

    while pos < len(data) - 22:
        name = data[pos : pos + 16].split(b"\x00")[0].decode("ascii", errors="ignore")
        maj, min_ = data[pos + 16], data[pos + 17]
        size = struct.unpack("<I", data[pos + 18 : pos + 22])[0]
        if size < 22 or pos + size > len(data):
            break
        payload = data[pos + 22 : pos + size]
        modules.append((name, maj, min_, size))
        if name == "C64MEM" and len(payload) >= 4 + 65536:
            ram = payload[4 : 4 + 65536]
        elif name == "VIC-II":
            vic_tuple = (maj, min_, payload)
        elif name == "CIA2":
            cia2 = payload
        pos += size

    if ram is None:
        raise ValueError("C64MEM 64 KB RAM module not found in snapshot")
    return modules, ram, vic_tuple, cia2


def extract_vic_state(vic_tuple, cia2):
    """Extract (vic_bank, regs_dict, cram_bytes) across VICE VIC-II v1.1..v1.x."""
    vic_bank = (3 - (cia2[0] & 3)) * 0x4000 if cia2 else 0x0000
    if vic_tuple is None:
        return vic_bank, {}, bytes([1] * 1024)

    maj, min_, vic = vic_tuple
    # Modern VICE 3.8+ (large ~123 KB snapshot with VIC regs at offset 1 and Color RAM at 761):
    # vs. VICE 2.x/3.6 (Color RAM near start at +43, regs at +1119/+1120):
    if len(vic) > 50000 and vic[1 + 0x11] != vic[1 + 0x16] and vic[761] <= 0x0F and all(b <= 0x0F for b in vic[761 : 761 + 1000]):
        reg_base = 1
        cram = vic[761 : 761 + 1024]
    else:
        # Older VIC-II v1.1/v1.3: Color RAM at offset 43 (1024B), registers at 1119
        cram = vic[43 : 43 + 1024] if len(vic) >= 1067 else bytes([1] * 1024)
        reg_base = 1119 if len(vic) >= 1167 else 1

    regs = {r: vic[reg_base + r] for r in range(0x2F) if reg_base + r < len(vic)}
    return vic_bank, regs, cram


def disasm(ram, start, end):
    """Print 6502 disassembly for [start, end)."""
    pc = start
    while pc < end:
        op = ram[pc]
        if op not in OPS_6502:
            print(f"${pc:04X}: {op:02X}        .byte ${op:02X}")
            pc += 1
            continue
        mn, ln, mode = OPS_6502[op]
        b = ram[pc : pc + ln]
        hx = " ".join(f"{x:02X}" for x in b)
        if mode == "imp":
            arg = ""
        elif mode == "acc":
            arg = "A"
        elif mode == "imm":
            arg = f"#${b[1]:02X}"
        elif mode == "zp":
            arg = f"${b[1]:02X}"
        elif mode == "zpx":
            arg = f"${b[1]:02X},X"
        elif mode == "zpy":
            arg = f"${b[1]:02X},Y"
        elif mode == "inx":
            arg = f"(${b[1]:02X},X)"
        elif mode == "iny":
            arg = f"(${b[1]:02X}),Y"
        elif mode == "abs":
            arg = f"${b[1] | (b[2] << 8):04X}"
        elif mode == "abx":
            arg = f"${b[1] | (b[2] << 8):04X},X"
        elif mode == "aby":
            arg = f"${b[1] | (b[2] << 8):04X},Y"
        elif mode == "ind":
            arg = f"(${b[1] | (b[2] << 8):04X})"
        elif mode == "rel":
            off = b[1] if b[1] < 128 else b[1] - 256
            arg = f"${(pc + 2 + off) & 0xFFFF:04X}"
        else:
            arg = ""
        print(f"${pc:04X}: {hx:<9s} {mn} {arg}")
        pc += ln


def render_live(ram, vic_bank, regs, cram, out_path):
    """Render live 320x200 screen + active 256-char charset side by side."""
    try:
        from PIL import Image
    except ImportError:
        print("Pillow not installed; skipping PNG render.", file=sys.stderr)
        return

    d011 = regs.get(0x11, 0x1B)
    d016 = regs.get(0x16, 0x08)
    d018 = regs.get(0x18, 0x14)
    d021 = regs.get(0x21, 0) & 0x0F
    d022 = regs.get(0x22, 0) & 0x0F
    d023 = regs.get(0x23, 0) & 0x0F
    d024 = regs.get(0x24, 0) & 0x0F

    bmm = (d011 >> 5) & 1
    ecm = (d011 >> 6) & 1
    mcm = (d016 >> 4) & 1
    scr_addr = vic_bank + ((d018 >> 4) & 0x0F) * 0x400
    chr_addr = vic_bank + ((d018 >> 1) & 0x07) * 0x800
    bmp_addr = vic_bank + ((d018 >> 3) & 0x01) * 0x2000

    scr_img = Image.new("RGB", (320, 200), PALETTE_C64[d021])
    px = scr_img.load()
    ecm_bgs = (d021, d022, d023, d024)

    for row in range(25):
        for col in range(40):
            idx = row * 40 + col
            sv = ram[scr_addr + idx]
            co = cram[idx] & 0x0F
            if bmm and mcm:
                base = bmp_addr + idx * 8
                pal4 = (PALETTE_C64[d021], PALETTE_C64[(sv >> 4) & 15], PALETTE_C64[sv & 15], PALETTE_C64[co])
                for r in range(8):
                    b = ram[base + r]
                    for c in range(4):
                        rgb = pal4[(b >> (6 - 2 * c)) & 3]
                        px[col * 8 + 2 * c, row * 8 + r] = rgb
                        px[col * 8 + 2 * c + 1, row * 8 + r] = rgb
            elif bmm:
                base = bmp_addr + idx * 8
                fg, bg = PALETTE_C64[(sv >> 4) & 15], PALETTE_C64[sv & 15]
                for r in range(8):
                    b = ram[base + r]
                    for c in range(8):
                        px[col * 8 + c, row * 8 + r] = fg if (b & (0x80 >> c)) else bg
            elif ecm:
                base = chr_addr + (sv & 0x3F) * 8
                bg = PALETTE_C64[ecm_bgs[(sv >> 6) & 3]]
                fg = PALETTE_C64[co]
                for r in range(8):
                    b = ram[base + r]
                    for c in range(8):
                        px[col * 8 + c, row * 8 + r] = fg if (b & (0x80 >> c)) else bg
            elif mcm and (co & 8):
                base = chr_addr + sv * 8
                pal4 = (PALETTE_C64[d021], PALETTE_C64[d022], PALETTE_C64[d023], PALETTE_C64[co & 7])
                for r in range(8):
                    b = ram[base + r]
                    for c in range(4):
                        rgb = pal4[(b >> (6 - 2 * c)) & 3]
                        px[col * 8 + 2 * c, row * 8 + r] = rgb
                        px[col * 8 + 2 * c + 1, row * 8 + r] = rgb
            else:
                base = chr_addr + sv * 8
                fg = PALETTE_C64[co & 7] if mcm else PALETTE_C64[co]
                bg = PALETTE_C64[d021]
                for r in range(8):
                    b = ram[base + r]
                    for c in range(8):
                        px[col * 8 + c, row * 8 + r] = fg if (b & (0x80 >> c)) else bg

    cs_img = Image.new("RGB", (128, 128), PALETTE_C64[d021])
    cpx = cs_img.load()
    pal4 = (PALETTE_C64[d021], PALETTE_C64[d022], PALETTE_C64[d023], PALETTE_C64[1])
    for ch in range(256):
        gx, gy = (ch % 16) * 8, (ch // 16) * 8
        for r in range(8):
            b = ram[chr_addr + ch * 8 + r]
            if mcm and not ecm:
                for c in range(4):
                    rgb = pal4[(b >> (6 - 2 * c)) & 3]
                    cpx[gx + 2 * c, gy + r] = rgb
                    cpx[gx + 2 * c + 1, gy + r] = rgb
            else:
                for c in range(8):
                    cpx[gx + c, gy + r] = PALETTE_C64[1] if (b & (0x80 >> c)) else PALETTE_C64[d021]

    comp = Image.new("RGB", (320 + 260, 256), (40, 0, 0))
    comp.paste(scr_img, (0, 28))
    comp.paste(cs_img.resize((256, 256), Image.NEAREST), (324, 0))
    comp.save(out_path)
    print(f"Saved live screen + charset preview to {out_path}")


def main():
    parser = argparse.ArgumentParser(description="Probe a C64 VICE .vsf snapshot")
    parser.add_argument("vsf", help="Path to .vsf snapshot")
    parser.add_argument("--render", help="Render live screen + charset PNG to path")
    parser.add_argument("--disasm", nargs=2, metavar=("START", "END"), help="Hex range to disassemble (e.g. 1030 1140)")
    args = parser.parse_args()

    modules, ram, vic_tuple, cia2 = parse_vsf(args.vsf)
    if args.disasm:
        s = int(args.disasm[0].lstrip("$"), 16)
        e = int(args.disasm[1].lstrip("$"), 16)
        disasm(ram, s, e)
        return

    print(f"Snapshot: {os.path.basename(args.vsf)} ({len(modules)} modules)")
    cart_mods = [m for m in modules if "CART" in m[0] or "REU" in m[0]]
    if cart_mods:
        print("Cartridge/Expansion modules:", [(m[0], m[3]) for m in cart_mods])

    vic_bank, regs, cram = extract_vic_state(vic_tuple, cia2)
    d011, d016, d018 = regs.get(0x11, 0), regs.get(0x16, 0), regs.get(0x18, 0)
    scr_addr = vic_bank + ((d018 >> 4) & 0x0F) * 0x400
    chr_addr = vic_bank + ((d018 >> 1) & 0x07) * 0x800
    bmp_addr = vic_bank + ((d018 >> 3) & 0x01) * 0x2000
    print(
        f"VIC Bank=${vic_bank:04X} | D011=${d011:02X} (BMM={(d011>>5)&1}, ECM={(d011>>6)&1}) | "
        f"D016=${d016:02X} (MCM={(d016>>4)&1}) | D018=${d018:02X} -> Screen=${scr_addr:04X}, Charset=${chr_addr:04X}, Bitmap=${bmp_addr:04X}"
    )
    print(
        f"Colors: D020=${regs.get(0x20,0)&15:X} D021=${regs.get(0x21,0)&15:X} "
        f"D022=${regs.get(0x22,0)&15:X} D023=${regs.get(0x23,0)&15:X} D024=${regs.get(0x24,0)&15:X}"
    )

    print("\nHardware register & loader references:")
    for label, target, ops in [
        ("JSR $FFD5 (KERNAL LOAD)", 0xFFD5, (0x20,)),
        ("STA $DD00 (VIC bank)   ", 0xDD00, (0x8D, 0x8E, 0x8C)),
        ("STA $D011 (mode/scroll)", 0xD011, (0x8D, 0x8E, 0x8C)),
        ("STA $D016 (MCM/scroll) ", 0xD016, (0x8D, 0x8E, 0x8C)),
        ("STA $D018 (scr/chr ptr)", 0xD018, (0x8D, 0x8E, 0x8C)),
        ("STA $D021 (BG0)        ", 0xD021, (0x8D, 0x8E, 0x8C)),
        ("STA $D022 (MC1/BG1)    ", 0xD022, (0x8D, 0x8E, 0x8C)),
        ("STA $D023 (MC2/BG2)    ", 0xD023, (0x8D, 0x8E, 0x8C)),
        ("STA $D024 (BG3/ECM)    ", 0xD024, (0x8D, 0x8E, 0x8C)),
    ]:
        hits = [
            f"${a - 1:04X}"
            for a in range(0x0400, 0xFFFE)
            if (ram[a] | (ram[a + 1] << 8)) == target and ram[a - 1] in ops
        ]
        if hits:
            print(f"  {label}: {hits[:16]}{' ...' if len(hits) > 16 else ''}")

    print("\n64 KB RAM occupancy (2 KB blocks):")
    for base in range(0x0000, 0x10000, 0x0800):
        chunk = ram[base : base + 0x0800]
        nz = sum(1 for b in chunk if b != 0)
        if nz > 16:
            uniq = len(set(chunk))
            jsr_rts = sum(1 for b in chunk if b in (0x20, 0x60))
            print(f"  ${base:04X}-${base+0x07FF:04X}: nz={nz:4d}/2048  uniq={uniq:3d}  jsr/rts={jsr_rts:3d}")

    if args.render:
        render_live(ram, vic_bank, regs, cram, args.render)


if __name__ == "__main__":
    main()
