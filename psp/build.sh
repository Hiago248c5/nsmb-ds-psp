#!/bin/sh
export PSPDEV=/opt/pspdev PATH=/opt/pspdev/bin:/usr/bin:/bin
mkdir -p build/psp
exec make -f psp/Makefile -j2 "$@"
