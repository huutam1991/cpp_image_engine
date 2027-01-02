#!/usr/bin/env python3
# Test-only command. Distinct style image makes any accidental background
# that was overwritten immediately detectable.
import shutil
import sys
args = sys.argv[1:]
shutil.copyfile(args[args.index("-style")+1], args[args.index("-output")+1])
