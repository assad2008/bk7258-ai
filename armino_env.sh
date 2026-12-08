#!/bin/bash
# Armino Bash environment for YeeBKChipAI
export ARMINO_BASH_PATH='E:\MyProjects\YeeBKChipAI\Armino-Bash'
source "$(cygpath -u "$ARMINO_BASH_PATH")/export.sh"
# Non-interactive build: skip armino's automatic winpty re-exec (no console/TTY available)
export WINPTY=1
# Toolchain directory used by middleware/soc/*/toolchain-*.cmake
export TOOLCHAIN_DIR='E:/MyProjects/YeeBKChipAI/Armino-Bash/Tools/gcc-arm-none-eabi-10.3-2021.10/bin'
