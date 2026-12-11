"""Generate an input for run-asm-test.py --test-dir DIRECTORY."""

import argparse
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    args.directory.mkdir(parents=True, exist_ok=True)

    # Every array fits below 64 KiB. Hoisting all of them to the entry
    # block used to probe over 16 MiB even on the path skipping the calls.
    declaration = "    { int a[16383]; putarray(0, a); }\n"
    source = ("int enabled;\nint main() {\n  if (enabled) {\n"
              + declaration * 257 + "  }\n  return 42;\n}\n")
    (args.directory / "aggregate_frame.sy").write_text(source)
    (args.directory / "aggregate_frame.out").write_text("42\n")


if __name__ == "__main__":
    main()
