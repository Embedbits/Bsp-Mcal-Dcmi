#======================== Unit tests configuration ============================#
# Unit tests of Dcmi module. Registered in module CMakeLists.txt by
# UnitTesting_AddPath() and created by UnitTesting_Generate() in "UnitTest"
# build (see EmBi_Platform/CMake/UnitTesting/README.md).

get_filename_component(DCMI_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(MCAL_DIR "${DCMI_DIR}/.." ABSOLUTE)

# The DMA streams do not exist on STM32H7R / STM32H7S (no DCMI there either) - an empty Dma_Port.h is mocked there
if(MCU_FAMILY_ID STREQUAL "STM32H7RSxx")
    set(UT_DMA_MOCK_HEADER ${MCAL_DIR}/Dma/Tests/UnitTests/Stub/Dma_Port.h)
else()
    set(UT_DMA_MOCK_HEADER ${MCAL_DIR}/Dma/Dma_Port.h)
endif()

UnitTesting_Add_Test(
    NAME            Dcmi
    TEST_SOURCE     Test_Dcmi.c
    UUT_SOURCES     ${DCMI_DIR}/Dcmi.c
                    ${DCMI_DIR}/Dcmi_Reg.c
    MOCK_HEADERS    ${MCAL_DIR}/Rcc/Rcc_Port.h
                    ${MCAL_DIR}/Nvic/Nvic_Port.h
                    ${MCAL_DIR}/Gpio/Gpio_Port.h
                    ${UT_DMA_MOCK_HEADER}
    INCLUDE_DIRS    ${DCMI_DIR}
                    ${MCAL_DIR}/Rcc
                    ${MCAL_DIR}/Nvic
                    ${MCAL_DIR}/Gpio
                    ${MCAL_DIR}/Dma
                    ${MCAL_DIR}/Gpdma                       # DMA types of STM32H7R / STM32H7S
    LINK_LIBS       ut_RegMem                           # Registers in host memory
                    ut_CmsisHost                        # CMSIS core intrinsics on host
    FORCE_INCLUDES  ${UNIT_TESTING_CMSIS_HOST_HEADER}   # Replaces cmsis_gcc.h
    HOST_LIBS       Ral_Lib                             # ST LL compiled for host
    COVERAGE_EXCLUDE ".*/Ral/.*"
)
