#!/usr/bin/python3
"""Generates a v3 VChar64 project file from raw charset and map binaries.

Example:
  vchar64proj_gen.py -c charset.bin -m map.bin -w 40 -h 25 myproj.vchar64proj
"""

import argparse
from collections.abc import Sequence
import pathlib
import struct
import sys

_MAGIC_HEADER = b'VChar'
_PROJECT_VERSION = 3
_DEFAULT_COLORS = (9, 0, 15, 13)
_VIC_MODE_MULTICOLOR = 1
_MAX_CHAR_COUNT = 256
_CHAR_BYTES = 8
_DEFAULT_TILE_WIDTH = 1
_DEFAULT_TILE_HEIGHT = 1
_CHAR_INTERLEAVED = 1
_COLOR_MODE_GLOBAL = 0
_DEFAULT_CHARSET_ADDRESS = 0x4000
_DEFAULT_MAP_ADDRESS = 0x8000
_DEFAULT_ATTRIB_ADDRESS = 0x0000
_DEFAULT_EXPORT_FEATURES = 0
_EXPORT_FORMAT_RAW = 0
_RESERVED_HEADER_BYTES = 3
_COLOR_TABLE_BYTES = 256
_MIN_MAP_DIM = 1
_MAX_MAP_DIM = 4096


def generate_project(
    charset_path: pathlib.Path,
    map_path: pathlib.Path,
    map_width: int,
    map_height: int,
    output_path: pathlib.Path,
) -> None:
  """Writes a v3 VChar64 project file from raw charset and map binaries.

  Args:
    charset_path: Path to the raw charset binary file (non-empty multiple of 8
      bytes, up to 2,048 bytes).
    map_path: Path to the raw map binary file (exact size `map_width *
      map_height`).
    map_width: Map width in tiles (1..4096).
    map_height: Map height in tiles (1..4096).
    output_path: Destination `.vchar64proj` file path.

  Raises:
    ValueError: If dimensions or binary payload sizes are out of range.
  """
  if not _MIN_MAP_DIM <= map_width <= _MAX_MAP_DIM:
    raise ValueError(
        f'map_width must be in {_MIN_MAP_DIM}..{_MAX_MAP_DIM}, got {map_width}'
    )
  if not _MIN_MAP_DIM <= map_height <= _MAX_MAP_DIM:
    raise ValueError(
        f'map_height must be in {_MIN_MAP_DIM}..{_MAX_MAP_DIM}, got'
        f' {map_height}'
    )

  charset_bytes = charset_path.read_bytes()
  max_charset_bytes = _MAX_CHAR_COUNT * _CHAR_BYTES
  if (
      not charset_bytes
      or len(charset_bytes) % _CHAR_BYTES != 0
      or len(charset_bytes) > max_charset_bytes
  ):
    raise ValueError(
        f'charset size must be a non-empty multiple of {_CHAR_BYTES} up to'
        f' {max_charset_bytes} bytes, got {len(charset_bytes)}'
    )
  num_chars = len(charset_bytes) // _CHAR_BYTES

  map_bytes = map_path.read_bytes()
  expected_map_bytes = map_width * map_height
  if len(map_bytes) != expected_map_bytes:
    raise ValueError(
        f'map size must be {expected_map_bytes} bytes for'
        f' {map_width}x{map_height}, got {len(map_bytes)}'
    )

  header = struct.pack(
      '<5sB4BBHBBBBHHHHHBB',
      _MAGIC_HEADER,
      _PROJECT_VERSION,
      *_DEFAULT_COLORS,
      _VIC_MODE_MULTICOLOR,
      num_chars,
      _DEFAULT_TILE_WIDTH,
      _DEFAULT_TILE_HEIGHT,
      _CHAR_INTERLEAVED,
      _COLOR_MODE_GLOBAL,
      map_width,
      map_height,
      _DEFAULT_CHARSET_ADDRESS,
      _DEFAULT_MAP_ADDRESS,
      _DEFAULT_ATTRIB_ADDRESS,
      _DEFAULT_EXPORT_FEATURES,
      _EXPORT_FORMAT_RAW,
  )

  with output_path.open('wb') as output_file:
    output_file.write(header)
    output_file.write(bytes(_RESERVED_HEADER_BYTES))
    output_file.write(charset_bytes)
    output_file.write(bytes(_COLOR_TABLE_BYTES))
    output_file.write(map_bytes)


def _build_parser() -> argparse.ArgumentParser:
  """Constructs the command-line argument parser."""
  parser = argparse.ArgumentParser(
      add_help=False,
      description='Generate a VChar64 project from raw charset and map files.',
  )
  parser.add_argument(
      '--help',
      action='help',
      help='Show this help message and exit.',
  )
  parser.add_argument(
      '-c',
      '--charset',
      required=True,
      type=pathlib.Path,
      help='Input raw charset binary file.',
  )
  parser.add_argument(
      '-m',
      '--map',
      required=True,
      type=pathlib.Path,
      help='Input raw map binary file.',
  )
  parser.add_argument(
      '-w',
      '--map_width',
      '--map_w',
      dest='map_width',
      required=True,
      type=int,
      help='Map width in tiles.',
  )
  parser.add_argument(
      '-h',
      '--map_height',
      '--map_h',
      dest='map_height',
      required=True,
      type=int,
      help='Map height in tiles.',
  )
  parser.add_argument(
      'output',
      type=pathlib.Path,
      help='Destination .vchar64proj file path.',
  )
  return parser


def main(argv: Sequence[str] | None = None) -> int:
  """Parses CLI arguments and generates the VChar64 project file.

  Args:
    argv: Optional argument sequence; when None, reads from `sys.argv[1:]`.

  Returns:
    Process exit code (0 on success).
  """
  parsed_args = _build_parser().parse_args(argv)
  generate_project(
      charset_path=parsed_args.charset,
      map_path=parsed_args.map,
      map_width=parsed_args.map_width,
      map_height=parsed_args.map_height,
      output_path=parsed_args.output,
  )
  return 0


if __name__ == '__main__':
  sys.exit(main())
