# Generated Cmake Pico project file

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Initialise pico_sdk from installed location
# (note this can come from environment, CMake cache etc)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.0)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.0)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD pico2 CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(RP2350 C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# Final board "Audio Interface BIG": RP2354A (internal 2 MB flash), clocked
# from Si5351 CLK0 (12.288 MHz on XIN). The SDK clock init is skipped because
# XIN has no clock until the firmware has programmed the Si5351 (clocks.c).
add_executable(RP2350 RP2350.c clocks.c si5351.c tdm.c dac.c adc.c aes.c dsp.c eq.c fx.c)
# EQ: separate VMUL + VADD (1 cycle each on the M33 FPU) beat a fused VFMA (3 cycles)
set_source_files_properties(eq.c fx.c PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
pico_generate_pio_header(RP2350 ${CMAKE_CURRENT_LIST_DIR}/tdm.pio)
pico_generate_pio_header(RP2350 ${CMAKE_CURRENT_LIST_DIR}/dac.pio)
pico_generate_pio_header(RP2350 ${CMAKE_CURRENT_LIST_DIR}/adc.pio)
pico_generate_pio_header(RP2350 ${CMAKE_CURRENT_LIST_DIR}/aes.pio)

target_compile_definitions(RP2350 PRIVATE
        XOSC_HZ=12288000
        SYS_CLK_HZ=294912000
        PLL_SYS_VCO_FREQ_HZ=1474560000
        PLL_SYS_POSTDIV1=5
        PLL_SYS_POSTDIV2=2
        PLL_USB_VCO_FREQ_HZ=1474560000
        PLL_USB_POSTDIV1=6
        PLL_USB_POSTDIV2=5
        PICO_XOSC_STARTUP_DELAY_MULTIPLIER=64
        PICO_FLASH_SIZE_BYTES=2097152
        PICO_DEFAULT_UART=0
        PICO_DEFAULT_UART_TX_PIN=28
        PICO_DEFAULT_UART_RX_PIN=29
        PICO_DEFAULT_UART_BAUD_RATE=115200)

pico_set_program_name(RP2350 "AudioIF-RP")
pico_set_program_version(RP2350 "0.1")

pico_enable_stdio_uart(RP2350 1)
pico_enable_stdio_usb(RP2350 0)

target_link_libraries(RP2350
        pico_stdlib
        pico_multicore
        hardware_pio
        hardware_clocks
        hardware_pll
        hardware_xosc
        hardware_i2c
        hardware_dma
        hardware_irq)

target_include_directories(RP2350 PRIVATE ${CMAKE_CURRENT_LIST_DIR})

pico_add_extra_outputs(RP2350)
