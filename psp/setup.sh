#!/bin/sh
# Run once as root on Ubuntu/Debian (WSL works), from the project folder: sudo sh psp/setup.sh
set -e
apt-get update -qq
apt-get install -y -qq --no-install-recommends make python3 curl ca-certificates libmpc3 libmpfr6 libgmp10
# the Debian build runs on any 64-bit processor; the Ubuntu one needs AVX2
f=toolchain/dl/pspdev-debian-latest.tar.gz
if ! /opt/pspdev/bin/psp-gcc --version >/dev/null 2>&1; then
    mkdir -p toolchain/dl
    [ -f $f ] || { curl -fL -o $f.part https://github.com/pspdev/pspdev/releases/download/latest/pspdev-debian-latest.tar.gz; mv $f.part $f; }
    tar xzf $f -C /opt
fi
/opt/pspdev/bin/psp-gcc --version | head -1
