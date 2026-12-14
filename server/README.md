# How to Compile and Run the C64 TCP/IP Server

![VChar64 client and server](https://lh3.googleusercontent.com/-cZJk3bEjVTE/VoxwitEGf4I/AAAAAAABc3I/HeFkTAKQra8/s640-Ic42/IMG_3489.JPG)

The C64 TCP/IP server runs on real Commodore 64 or Commodore 128 hardware (or Ethernet-enabled VICE). It receives live charset, tile, color, and screen updates from VChar64 over your local network.

## Install Third-Party Tools

1. Download and install [cc65][1] (6502 C compiler).
2. Download [Contiki OS][2] (TCP/IP stack and network drivers).
3. Download and install [c1541][3] from VICE to create `.d64` and `.d71` disk images.
4. Define these environment variables:
   - `CONTIKI`: Path to the Contiki OS root directory.
   - `CC65_HOME`: Path to the `cc65` root directory.
   - `C1541`: Full file path to the `c1541` binary.

Example:

```bash
export CONTIKI=~/src/contiki
export CC65_HOME=~/src/cc65
export C1541=~/bin/VICE/tools/c1541
```

### macOS Note

The `make` binary bundled with Xcode does not parse Contiki makefiles correctly. Install GNU Make with [Homebrew][7] and run `gmake` instead of `make`:

```bash
brew install make
```

## Compile the Server

After you install the third-party tools and set the environment variables, run one of these commands:

- `make c64`: Builds a `.d64` disk image for Commodore 64.
- `make c128`: Builds a `.d71` disk image for Commodore 128.

## Run the Server

### Hardware Requirements

Attach one supported Ethernet cartridge to your Commodore 64 or 128:

- [RR-Net][4] or [compatible][5] Ethernet card
- [TFE][10] Ethernet card
- [ETH64][9] Ethernet card

### Emulator Requirements (Optional)

- Build VICE with `--enable-ethernet` or download a [nightly build][6] with Ethernet enabled.
- Windows: Install [WinPCAP][8].
- macOS and Linux: Run `x64` or `x128` as `root`.

See this [VICE Ethernet tutorial][11] for detailed network instructions.

Example:

```bash
sudo x64 vchar64d-c64.d64
```

**Important**: Do not run VChar64 and Ethernet-bridged VICE on the same computer. VICE reads incoming frames with PCAP and might not see packets sent from the same host. For local emulator previews on one computer, use **`Preview -> Connect VICE Binary Monitor...`** (`x64sc -binarymonitor`) instead.

### Disk Image Contents (`.d64` / `.d71`)

- `vchar64-server`: The live preview server binary.
- `ethconfig`: Configures the Ethernet driver (not needed for RR-Net).
- `ipconfig`: DHCP client that obtains an IP address (run once).
- `contiki.cfg`: Stores your IP address and Ethernet driver selection.
- `cs8900a.eth`: TFE and RR-Net Ethernet driver.
- `lan91c96.eth`: ETH64 Ethernet driver.

### Start the Server on the C64

1. Configure your Ethernet card with `ethconfig` (skip this step on RR-Net):

```basic
LOAD"ETHCONFIG",8,1
RUN
```

2. Obtain an IP address with `ipconfig`:

```basic
LOAD"IPCONFIG",8,1
RUN
```

3. Start the server:

```basic
LOAD"VCHAR64-SERVER",8,1
RUN
```

You do not need to run steps 1 and 2 again after `contiki.cfg` stores your network settings.

[1]: https://github.com/cc65/cc65
[2]: https://github.com/contiki-os/contiki
[3]: http://vice-emu.sourceforge.net/
[4]: http://wiki.icomp.de/wiki/RR-Net
[5]: http://www.go4retro.com/products/64nic/
[6]: http://vice.pokefinder.org/
[7]: http://brew.sh/
[8]: http://www.winpcap.org/
[9]: http://www.ide64.org/eth64.html
[10]: http://dunkels.com/adam/tfe/
[11]: https://www.commodoreserver.com/BlogEntryView.asp?EID=CDB68A9028654CCEA758D37C6DB3E05B
