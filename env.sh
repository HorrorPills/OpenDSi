# OpenDSi build environment (no sudo; toolchain lives in $HOME/wonderful)
export WONDERFUL_TOOLCHAIN="$HOME/wonderful"
export BLOCKSDS="$WONDERFUL_TOOLCHAIN/thirdparty/blocksds/core"
export BLOCKSDSEXT="$WONDERFUL_TOOLCHAIN/thirdparty/blocksds/external"
export PATH="$WONDERFUL_TOOLCHAIN/bin:$WONDERFUL_TOOLCHAIN/toolchain/gcc-arm-none-eabi/bin:$PATH"
export MELONDS="$HOME/Toolchains/melonDS/melonDS.app/Contents/MacOS/melonDS"
