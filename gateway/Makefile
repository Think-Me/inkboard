SDK_DEMO_PATH ?= .
# Ai-M6X SDK 路径：编译时用 make BL_SDK_BASE=/path/to/Ai-M6X-SDK 覆盖，或改成你的本机路径
BL_SDK_BASE ?= /path/to/aithinker_Ai-M6X_SDK

export BL_SDK_BASE

CHIP ?= bl616
BOARD ?= bl616dk
CROSS_COMPILE ?= riscv64-unknown-elf-

# add custom cmake definition
#cmake_definition+=-Dxxx=sss

include $(BL_SDK_BASE)/project.build
