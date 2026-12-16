#!/usr/bin/env python3
"""Launch the modular, contract-compatible NSC Builder 3 application."""

from __future__ import annotations

import sys

sys.dont_write_bytecode = True

from nsc_builder.cli import main


if __name__ == "__main__":
    raise SystemExit(main())
