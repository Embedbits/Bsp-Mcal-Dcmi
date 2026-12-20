/**
 * \author Mr.Nobody
 * \file Test_Dcmi.c
 * \ingroup Dcmi
 * \brief Unit tests of the Dcmi module (STM32H7 and STM32H7R / STM32H7S).
 *
 * Dcmi.c and Dcmi_Reg.c are compiled unchanged with the real CMSIS registers emulated by
 * RegMem (plain host memory); Rcc, Nvic, Gpio and Dma are mocked by CMock (an empty Dma_Port.h
 * on STM32H7R / STM32H7S). On the lines without a DCMI peripheral (STM32H7R / STM32H7S) every
 * public function checks the CMSIS definition DCMI and only returns DCMI_REQUEST_ERROR - the
 * tests of this file compile and run on every line, every DCMI-specific assertion is guarded by
 * `#if defined(DCMI)`.
 *
 * \note  Emulated registers are plain RAM: DCMI_RIS / DCMI_SR (hardware set, read only) and the
 *        write-only DCMI_ICR (set-to-clear) are not modeled with their real hardware behaviour,
 *        a test that needs a raw interrupt flag presets DCMI->RISR directly. DCMI_CR.ENABLE /
 *        DCMI_CR.CAPTURE read-back loops (Dcmi_Reg_Set_Enable / Dcmi_Reg_Get_CaptureState)
 *        succeed immediately because the write already lands in the same plain memory cell.
 *
 * \note  DcmiPriv_Get_Instance() is used by several tests to put the single instance into an
 *        initialized state without calling Dcmi_Init (which would need a longer, strictly
 *        ordered chain of Rcc / Nvic / Gpio mock expectations for a result these tests do not
 *        need to re-check) - see its own Doxygen comment in Dcmi.c for why it exists.
 */

/* ============================= INCLUDES =================================== */
#include "unity.h"                          /* Unity testing framework        */
#include "RegMem.h"                         /* Register memory emulation      */
#include "Dcmi_Port.h"                      /* Module under test (public)     */
#include "Dcmi.h"                           /* Module under test (private)    */
#include "Dcmi_Reg.h"                       /* Register access (private)      */
#include "MockRcc_Port.h"                   /* RCC module mock                */
#include "MockNvic_Port.h"                  /* NVIC module mock                */
#include "MockGpio_Port.h"                  /* GPIO module mock                */
#include "MockDma_Port.h"                   /* DMA module mock                 */
#include "Stm32.h"                          /* DCMI registers definition      */
/* ============================= TYPEDEFS =================================== */

/* ======================= FORWARD DECLARATIONS ============================= */

#if defined(DCMI)
static dcmi_Config_t      UtDcmi_Get_MinimalConfig   ( void );
static void               UtDcmi_Force_Initialized   ( dcmi_CaptureState_t captureState,
                                                       dcmi_FunctionState_t cropActive );
static dma_RequestState_t UtDcmi_DmaInitStub         ( dma_ConfigStruct_t * const dmaConfig, int callCnt );
static void               UtDcmi_Expect_CaptureStart ( void );
#endif /* DCMI */

/* ========================== SYMBOLIC CONSTANTS ============================= */

/** NVIC priority used by the tests */
#define UT_DCMI_IRQ_PRIO                     ( 5u )

/** Frame buffer size used by the capture start tests (a multiple of 4) */
#define UT_DCMI_BUFFER_SIZE_BYTE             ( 64u )

/** Buffer size that is not a multiple of 4 (word alignment check) */
#define UT_DCMI_BUFFER_SIZE_UNALIGNED        ( 3u )

/** Crop window line count used by the tests (QVGA height) */
#define UT_DCMI_WINDOW_LINE_CNT               ( 240u )

/** Crop window pixel count used by the tests (QVGA width) */
#define UT_DCMI_WINDOW_PIXEL_CNT               ( 320u )

/** Crop window first line used by one test (non-zero start) */
#define UT_DCMI_WINDOW_FIRST_LINE               ( 10u )

/** Crop window first pixel used by one test (non-zero start) */
#define UT_DCMI_WINDOW_FIRST_PIXEL               ( 4u )

/** Embedded synchronization frame start delimiter code used by one test */
#define UT_DCMI_SYNC_FRAME_START_CODE             ( 0xA5u )

/** Embedded synchronization frame end delimiter code used by one test */
#define UT_DCMI_SYNC_FRAME_END_CODE                 ( 0x5Au )

/** Embedded synchronization line start delimiter code used by one test */
#define UT_DCMI_SYNC_LINE_START_CODE                 ( 0x11u )

/** Embedded synchronization line end delimiter code used by one test */
#define UT_DCMI_SYNC_LINE_END_CODE                     ( 0x22u )

/** Embedded synchronization unmask byte (every bit compared) used by one test */
#define UT_DCMI_SYNC_UNMASK_ALL                          ( 0xFFu )

/** Bytes of one 32-bit word of the frame (one DMA data item) */
#define UT_DCMI_DMA_WORD_BYTE                              ( 4u )

/** Frame size (bytes) that is not a multiple of UT_DCMI_DMA_WORD_BYTE */
#define UT_DCMI_DMA_SIZE_NOT_WORD_ALIGNED                     ( 5u )

/** Largest data count of one DMA stream transfer (DMA_SxNDTR.NDT, 16 bit) */
#define UT_DCMI_DMA_WORD_CNT_MAX                                ( 65535u )

/** Margin (bytes) added to the largest frame to cross the accepted frame size range */
#define UT_DCMI_DMA_FRAME_SIZE_MAX_STEP                             ( 4u )

/** Sentinel value written before a DcmiPriv_ComputeDmaWordCnt call, to prove it really wrote wordCnt */
#define UT_DCMI_DMA_WORD_CNT_SENTINEL                                 ( 1u )

/** Dma_Init calls of two captures (the stream is configured at every capture) */
#define UT_DCMI_DMA_INIT_CNT_TWO_CAPTURES                             ( 2u )

/** Value of the output parameters of the peripheral check test, proves that they stay unchanged */
#define UT_DCMI_UNTOUCHED_VALUE                                       ( 77u )

/** DCMI_CR.FCRC field shift and mask (RM0433; the CMSIS headers of STM32H7 define only FCRC_0 / FCRC_1) */
#define UT_DCMI_CR_FCRC_SHIFT                                         ( 8u )
#define UT_DCMI_CR_FCRC_MASK                                          ( DCMI_CR_FCRC_0 | DCMI_CR_FCRC_1 )

#if defined(RCC_AHB2ENR_DCMI_PSSIEN)
/** RCC enable, interrupt line and DMAMUX1 request of the DCMI (shared with the PSSI on this line) */
#define UT_DCMI_RCC_PERIPH                                            ( RCC_PERIPH_DCMI_PSSI )
#define UT_DCMI_NVIC_IRQ                                              ( NVIC_PERIPH_IRQ_DCMI_PSSI )
#define UT_DCMI_DMA_REQUEST                                           ( DMA_REQ_DCMI_PSSI )
#elif defined(DCMI)
/** RCC enable, interrupt line and DMAMUX1 request of the DCMI */
#define UT_DCMI_RCC_PERIPH                                            ( RCC_PERIPH_DCMI )
#define UT_DCMI_NVIC_IRQ                                              ( NVIC_PERIPH_IRQ_DCMI )
#define UT_DCMI_DMA_REQUEST                                           ( DMA_REQ_DCMI )
#endif /* RCC_AHB2ENR_DCMI_PSSIEN */

/* ========================== LOCAL VARIABLES =============================== */

#if defined(DCMI)
/** Stream configuration passed to Dma_Init (recorded by UtDcmi_DmaInitStub) */
static dma_ConfigStruct_t utDcmi_DmaConfig;

/** Number of Dma_Init calls (recorded by UtDcmi_DmaInitStub) */
static uint32_t utDcmi_DmaInitCnt = 0u;
#endif /* DCMI */

/* ============================ TEST FIXTURE ================================ */

void setUp( void )
{
    TEST_ASSERT_EQUAL( REGMEM_REQUEST_OK, RegMem_Reset() );
}


void tearDown( void )
{
    /* No mock to verify beyond the ordered expectations of each test */
}

/* ========================== MODULE VERSION ================================ */

/**
 * \brief   Dcmi_Get_ModuleVersion() returns the version of the module.
 *
 * \par Expected results
 * - Version is 1.0.0.
 */
void Ut_Dcmi_Get_ModuleVersion_Call_ReturnsVersion( void )
{
    dcmi_ModuleVersion_t version = Dcmi_Get_ModuleVersion();

    TEST_ASSERT_EQUAL_UINT8( 1u, version.Major );
    TEST_ASSERT_EQUAL_UINT8( 0u, version.Minor );
    TEST_ASSERT_EQUAL_UINT8( 0u, version.Patch );
}

/* ========================= DEFAULT CONFIGURATION =========================== */

/**
 * \brief   Dcmi_Get_DefaultConfig() rejects a null pointer.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_DefaultConfig_NullPtr_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_DefaultConfig( DCMI_NULL_PTR ) );
}


/**
 * \brief   Dcmi_Get_DefaultConfig() fills a safe configuration (8-bit bus, hardware sync,
 *          snapshot, no pin, no callback).
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DataWidth is 8-bit, SyncMode is hardware, CaptureMode is snapshot.
 * - Every pin and every callback is the "unused" / null item.
 */
void Ut_Dcmi_Get_DefaultConfig_Call_FillsSafeDefaults( void )
{
    dcmi_Config_t config;

#if defined(DCMI)
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_DefaultConfig( &config ) );
    TEST_ASSERT_EQUAL( DCMI_DATA_WIDTH_8, config.DataWidth );
    TEST_ASSERT_EQUAL( DCMI_SYNC_HARDWARE, config.SyncMode );
    TEST_ASSERT_EQUAL( DCMI_CAPTURE_SNAPSHOT, config.CaptureMode );
    TEST_ASSERT_EQUAL( DCMI_PIXCLK_PIN_UNUSED, config.PixClkPin );
    TEST_ASSERT_EQUAL( DCMI_HSYNC_PIN_UNUSED, config.HsyncPin );
    TEST_ASSERT_EQUAL( DCMI_VSYNC_PIN_UNUSED, config.VsyncPin );
    TEST_ASSERT_EQUAL( DCMI_DATA_PIN_UNUSED, config.DataPin[0] );
    TEST_ASSERT_EQUAL( DCMI_DATA_PIN_UNUSED, config.DataPin[DCMI_DATA_PIN_CNT - 1u] );
    TEST_ASSERT_NULL( (void *)config.FrameCallback );
    TEST_ASSERT_NULL( (void *)config.ErrorCallback );
#else
    /* No DCMI peripheral on this line: the peripheral check always rejects it */
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_DefaultConfig( &config ) );
#endif /* DCMI */
}

/* ============================= INITIALIZATION ================================ */

/**
 * \brief   Dcmi_Init() rejects a null configuration pointer (no register and no other module is
 *          touched, so this test needs no mock expectation).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Init_NullConfig_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Init( DCMI_NULL_PTR ) );
}


/**
 * \brief   Dcmi_Init() rejects a configuration with no pixel clock pin configured.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Init_PixClkPinUnused_ReturnsError( void )
{
    dcmi_Config_t config;

#if defined(DCMI)
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_DefaultConfig( &config ) );
#else
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_DefaultConfig( &config ) );
#endif /* DCMI */

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Init( &config ) );
}


/**
 * \brief   Dcmi_Init() with a minimal configuration (embedded synchronization, so no HSYNC /
 *          VSYNC pin, and no data pin) enables the peripheral and configures DCMI_CR.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CR.ENABLE is set, DCMI_CR.ESS (embedded sync) is set, DCMI_CR.EDM / CM match the
 *   configuration.
 */
void Ut_Dcmi_Init_Minimal_EnablesPeripheral( void )
{
#if defined(DCMI)
    dcmi_Config_t config = UtDcmi_Get_MinimalConfig();

    Rcc_Set_PeriphActive_ExpectAndReturn( UT_DCMI_RCC_PERIPH, RCC_REQUEST_OK );
    Nvic_Set_PeriphIrq_Handler_ExpectAnyArgsAndReturn( NVIC_REQUEST_OK );
    Nvic_Set_PeriphIrq_Prio_ExpectAndReturn( UT_DCMI_NVIC_IRQ, UT_DCMI_IRQ_PRIO, NVIC_REQUEST_OK );
    Gpio_Init_ExpectAnyArgsAndReturn( GPIO_REQUEST_OK );
    Nvic_Set_PeriphIrq_Active_ExpectAndReturn( UT_DCMI_NVIC_IRQ, NVIC_REQUEST_OK );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Init( &config ) );

    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_ENABLE, DCMI->CR & DCMI_CR_ENABLE );
    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_ESS, DCMI->CR & DCMI_CR_ESS );
    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_CM, DCMI->CR & DCMI_CR_CM );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Init() rejects a second call while an instance is already armed/running is out
 *          of scope here (single instance, no concurrent Init path); this test only checks that
 *          Dcmi_Deinit() on an instance that was never initialized is rejected.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Deinit_NotInitialized_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Deinit() );
}


/**
 * \brief   Dcmi_Deinit() on an instance forced into the initialized state (no DMA stream was
 *          ever created) disables the peripheral and releases Rcc / Nvic.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CR.ENABLE is cleared.
 */
void Ut_Dcmi_Deinit_Initialized_DisablesPeripheral( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    Dcmi_Set_RegBit( DCMI_REG_CR, DCMI_CR_ENABLE );

    Nvic_Set_PeriphIrq_Inactive_ExpectAndReturn( UT_DCMI_NVIC_IRQ, NVIC_REQUEST_OK );
    Rcc_Set_PeriphInactive_ExpectAndReturn( UT_DCMI_RCC_PERIPH, RCC_REQUEST_OK );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Deinit() );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_ENABLE );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Task() never fails (no polled work exists, see the file header deviation note).
 */
void Ut_Dcmi_Task_Call_DoesNotCrash( void )
{
    Dcmi_Task();
}

/* ============================== CAPTURE START ================================ */

/**
 * \brief   Dcmi_Set_CaptureStart() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureStart_NotInitialized_ReturnsError( void )
{
    dcmi_Pixel_t buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
}


/**
 * \brief   Dcmi_Set_CaptureStart() rejects a buffer size that is not a multiple of 4 (the frame
 *          buffer is a raster of 32-bit words, see DCMI_WORD_SIZE_BYTE).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureStart_BufferNotWordAligned_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_Pixel_t buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_UNALIGNED ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStart() rejects the request while a capture is already armed/running.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureStart_AlreadyCapturing_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_Pixel_t buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];

    UtDcmi_Force_Initialized( DCMI_STATE_CAPTURING, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStart() configures the DMA stream of the frame, starts it and arms
 *          DCMI_CR.CAPTURE when the Dma configuration succeeds.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - Dma_Init gets the stream of the configuration (DMA_PERIPH_1 / DMA_STREAM_0 of the zero
 *   initialized instance), the DMAMUX1 request of the DCMI, DCMI_DR to the frame buffer, 32-bit
 *   transfers, the data count of the buffer in words, the normal mode (DCMI_BUFFER_LINEAR) and
 *   both callbacks; the transfer error / complete interrupts, the interrupt line and the
 *   transfer are enabled on the same stream.
 * - DCMI_CR.CAPTURE is set, the capture state becomes DCMI_STATE_WAITING_FRAME.
 */
void Ut_Dcmi_Set_CaptureStart_DmaConfigOk_ArmsCapture( void )
{
#if defined(DCMI)
    dcmi_Pixel_t         buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];
    dcmi_CaptureState_t   captureState = DCMI_STATE_ERROR;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    UtDcmi_Expect_CaptureStart();

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
    TEST_ASSERT_EQUAL_UINT32( 1u, utDcmi_DmaInitCnt );
    TEST_ASSERT_EQUAL( DMA_PERIPH_1, utDcmi_DmaConfig.DmaPeriphId );
    TEST_ASSERT_EQUAL( DMA_STREAM_0, utDcmi_DmaConfig.DmaChannel );
    TEST_ASSERT_EQUAL( DMA_DIR_PERIPH_TO_MEMORY, utDcmi_DmaConfig.Direction );
    TEST_ASSERT_EQUAL( UT_DCMI_DMA_REQUEST, utDcmi_DmaConfig.PeripheralReqId );
    TEST_ASSERT_EQUAL_HEX32( (dma_PeriphAddr_t)Dcmi_Reg_Get_DataRegAddr(), utDcmi_DmaConfig.PeriphAddress );
    TEST_ASSERT_EQUAL( DMA_PERIPH_ADDR_STATIC, utDcmi_DmaConfig.PeriphAddrIncrement );
    TEST_ASSERT_EQUAL_HEX32( (dma_MemoryAddr_t)buffer, utDcmi_DmaConfig.MemoryAddress );
    TEST_ASSERT_EQUAL( DMA_MEMORY_ADDR_INCREMENT, utDcmi_DmaConfig.MemoryAddrIncrement );
    TEST_ASSERT_EQUAL( DMA_TRANSFER_SIZE_32BIT, utDcmi_DmaConfig.PeriphTransferSize );
    TEST_ASSERT_EQUAL( DMA_TRANSFER_SIZE_32BIT, utDcmi_DmaConfig.MemoryTransferSize );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_BUFFER_SIZE_BYTE / UT_DCMI_DMA_WORD_BYTE, utDcmi_DmaConfig.DataCount );
    TEST_ASSERT_EQUAL( DMA_TRANSFER_MODE_NORMAL, utDcmi_DmaConfig.TransferMode );
    TEST_ASSERT_NOT_NULL( (void *)utDcmi_DmaConfig.TransferCompleteCallback );
    TEST_ASSERT_NOT_NULL( (void *)utDcmi_DmaConfig.TransferErrorCallback );
    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_CAPTURE, DCMI->CR & DCMI_CR_CAPTURE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_CaptureState( &captureState ) );
    TEST_ASSERT_EQUAL( DCMI_STATE_WAITING_FRAME, captureState );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStart() does not arm DCMI_CR.CAPTURE when the DMA stream could not
 *          be configured.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 * - DCMI_CR.CAPTURE stays cleared.
 */
void Ut_Dcmi_Set_CaptureStart_DmaConfigFails_LeavesCaptureCleared( void )
{
#if defined(DCMI)
    dcmi_Pixel_t buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    Dma_Get_DefaultConfig_ExpectAnyArgsAndReturn( DMA_REQUEST_OK );
    Dma_Init_ExpectAnyArgsAndReturn( DMA_REQUEST_ERROR );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_CAPTURE );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStart() rejects a frame buffer above one stream transfer (65535 words)
 *          without touching the DMA stream.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned without a Dma call, DCMI_CR.CAPTURE stays cleared.
 */
void Ut_Dcmi_Set_CaptureStart_FrameAboveStreamMax_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_Pixel_t buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR,
                       Dcmi_Set_CaptureStart( buffer,
                                              ( UT_DCMI_DMA_WORD_CNT_MAX * UT_DCMI_DMA_WORD_BYTE ) +
                                              UT_DCMI_DMA_FRAME_SIZE_MAX_STEP ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_CAPTURE );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStop() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureStop_NotInitialized_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStop() );
}


/**
 * \brief   Dcmi_Set_CaptureStop() rejects the request on an idle instance (nothing armed).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureStop_Idle_ReturnsError( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStop() );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureStop() on a running capture clears DCMI_CR.CAPTURE.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CR.CAPTURE is cleared.
 */
void Ut_Dcmi_Set_CaptureStop_Capturing_ClearsCaptureBit( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_CAPTURING, DCMI_FUNCTION_INACTIVE );
    Dcmi_Set_RegBit( DCMI_REG_CR, DCMI_CR_CAPTURE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStop() );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_CAPTURE );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CaptureAbort() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CaptureAbort_NotInitialized_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureAbort() );
}


/**
 * \brief   Dcmi_Set_CaptureAbort() on an initialized instance (no DMA stream was ever configured)
 *          clears DCMI_CR.CAPTURE and leaves DCMI_STATE_IDLE without touching the Dma module.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - The capture state is DCMI_STATE_IDLE.
 */
void Ut_Dcmi_Set_CaptureAbort_NoDmaChannel_LeavesIdle( void )
{
#if defined(DCMI)
    dcmi_CaptureState_t captureState = DCMI_STATE_ERROR;

    UtDcmi_Force_Initialized( DCMI_STATE_CAPTURING, DCMI_FUNCTION_INACTIVE );
    Dcmi_Set_RegBit( DCMI_REG_CR, DCMI_CR_CAPTURE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureAbort() );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_CAPTURE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_CaptureState( &captureState ) );
    TEST_ASSERT_EQUAL( DCMI_STATE_IDLE, captureState );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}

/* ============================ STATE ACCESSORS ================================ */

/**
 * \brief   Dcmi_Get_CaptureState() rejects a null output pointer.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_CaptureState_NullPtr_ReturnsError( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
#endif /* DCMI */

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_CaptureState( DCMI_NULL_PTR ) );
}


/**
 * \brief   Dcmi_Get_FrameCount() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_FrameCount_NotInitialized_ReturnsError( void )
{
    uint32_t frameCount = 0u;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_FrameCount( &frameCount ) );
}

/* ========================= CROP WINDOW / SELECTION ============================ */

/**
 * \brief   Dcmi_Set_CropWindow() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_CropWindow_NotInitialized_ReturnsError( void )
{
    dcmi_Window_t window = { .FirstLine = 0u, .FirstPixel = 0u,
                              .LineCnt = UT_DCMI_WINDOW_LINE_CNT, .PixelCnt = UT_DCMI_WINDOW_PIXEL_CNT };

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CropWindow( &window ) );
}


/**
 * \brief   Dcmi_Set_CropWindow() with a valid window writes DCMI_CWSTRTR / DCMI_CWSIZER, sets
 *          DCMI_CR.CROP and marks the crop feature active.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CWSIZER.CAPCNT is (PixelCnt - 1), DCMI_CR.CROP is set.
 */
void Ut_Dcmi_Set_CropWindow_ValidWindow_WritesRegisters( void )
{
#if defined(DCMI)
    dcmi_Window_t window = { .FirstLine  = UT_DCMI_WINDOW_FIRST_LINE, .FirstPixel = UT_DCMI_WINDOW_FIRST_PIXEL,
                              .LineCnt    = UT_DCMI_WINDOW_LINE_CNT,   .PixelCnt   = UT_DCMI_WINDOW_PIXEL_CNT };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CropWindow( &window ) );
    TEST_ASSERT_EQUAL_HEX32( ( window.PixelCnt - 1u ), DCMI->CWSIZER & DCMI_CWSIZE_CAPCNT );
    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_CROP, DCMI->CR & DCMI_CR_CROP );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_CropWindow() with a zero line/pixel count disables the crop feature again.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CR.CROP is cleared.
 */
void Ut_Dcmi_Set_CropWindow_ZeroWindow_DisablesCrop( void )
{
#if defined(DCMI)
    dcmi_Window_t zeroWindow = { .FirstLine = 0u, .FirstPixel = 0u, .LineCnt = 0u, .PixelCnt = 0u };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_ACTIVE );
    Dcmi_Set_RegBit( DCMI_REG_CR, DCMI_CR_CROP );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CropWindow( &zeroWindow ) );
    TEST_ASSERT_EQUAL_HEX32( 0u, DCMI->CR & DCMI_CR_CROP );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_Selection() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_Selection_NotInitialized_ReturnsError( void )
{
    dcmi_Selection_t selection =
    {
        .FrameRateDiv     = DCMI_FRAME_RATE_HALF,
        .ByteSelectMode   = DCMI_BYTE_SELECT_ALL,
        .ByteSelectStart  = DCMI_FUNCTION_INACTIVE,
        .LineSelectMode   = DCMI_FUNCTION_INACTIVE,
        .LineSelectStart  = DCMI_FUNCTION_INACTIVE,
    };

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_Selection( &selection ) );
}


/**
 * \brief   Dcmi_Set_Selection() with a valid selection writes the FCRC / LSM bits of DCMI_CR.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_CR.FCRC is DCMI_FRAME_RATE_HALF, DCMI_CR.LSM is set.
 */
void Ut_Dcmi_Set_Selection_ValidSelection_WritesRegister( void )
{
#if defined(DCMI)
    dcmi_Selection_t selection =
    {
        .FrameRateDiv     = DCMI_FRAME_RATE_HALF,
        .ByteSelectMode   = DCMI_BYTE_SELECT_ALL,
        .ByteSelectStart  = DCMI_FUNCTION_INACTIVE,
        .LineSelectMode   = DCMI_FUNCTION_ACTIVE,
        .LineSelectStart  = DCMI_FUNCTION_INACTIVE,
    };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_Selection( &selection ) );
    TEST_ASSERT_EQUAL_HEX32( ( (uint32_t)DCMI_FRAME_RATE_HALF << UT_DCMI_CR_FCRC_SHIFT ),
                             DCMI->CR & UT_DCMI_CR_FCRC_MASK );
    TEST_ASSERT_EQUAL_HEX32( DCMI_CR_LSM, DCMI->CR & DCMI_CR_LSM );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}

/* ============================== FRAME SIZE ==================================== */

/**
 * \brief   Dcmi_Get_FrameSize() returns an error when the crop window is not active (the module
 *          has no notion of the sensor resolution, see the function's Doxygen comment).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_FrameSize_CropInactive_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_Size_t frameSize = 0u;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_FrameSize( &frameSize ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Get_FrameSize() with an active crop window and RGB565 format returns
 *          PixelCnt * LineCnt * 2.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - frameSize is 320 * 240 * 2.
 */
void Ut_Dcmi_Get_FrameSize_CropActiveRgb565_ReturnsPixelTimesLineTimesTwo( void )
{
#if defined(DCMI)
    dcmi_Size_t           frameSize = 0u;
    dcmi_InstanceData_t * instance  = DCMI_NULL_PTR;
    dcmi_Window_t          window    = { .FirstLine = 0u, .FirstPixel = 0u,
                                           .LineCnt = UT_DCMI_WINDOW_LINE_CNT, .PixelCnt = UT_DCMI_WINDOW_PIXEL_CNT };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_ACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.Format = DCMI_FORMAT_RGB565;
    instance->Window         = window;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_FrameSize( &frameSize ) );
    TEST_ASSERT_EQUAL_UINT32( ( UT_DCMI_WINDOW_PIXEL_CNT * UT_DCMI_WINDOW_LINE_CNT * DCMI_BYTES_PER_PIXEL_16BIT ),
                              frameSize );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Get_FrameSize() returns an error for the JPEG format (variable size).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_FrameSize_JpegFormat_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_Size_t           frameSize = 0u;
    dcmi_InstanceData_t * instance  = DCMI_NULL_PTR;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_ACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.Format = DCMI_FORMAT_JPEG;
    instance->Window.LineCnt  = 1u;
    instance->Window.PixelCnt = 1u;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_FrameSize( &frameSize ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}

/* ====================== EMBEDDED SYNCHRONIZATION CODES ========================= */

/**
 * \brief   Dcmi_Set_EmbeddedSyncCodes() rejects the request when the configuration does not use
 *          embedded synchronization (RM0481: valid only for the 8-bit bus with DCMI_CR.ESS set).
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_EmbeddedSyncCodes_HardwareSyncMode_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_SyncCodes_t syncCodes = { 0 };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_EmbeddedSyncCodes( &syncCodes ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Set_EmbeddedSyncCodes() with the embedded mode selected writes DCMI_ESCR / ESUR.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 * - DCMI_ESCR.FSC matches FrameStartCode.
 */
void Ut_Dcmi_Set_EmbeddedSyncCodes_EmbeddedSyncMode_WritesRegisters( void )
{
#if defined(DCMI)
    dcmi_InstanceData_t * instance = DCMI_NULL_PTR;
    dcmi_SyncCodes_t       syncCodes =
    {
        .FrameStartCode = UT_DCMI_SYNC_FRAME_START_CODE, .FrameEndCode = UT_DCMI_SYNC_FRAME_END_CODE,
        .LineStartCode = UT_DCMI_SYNC_LINE_START_CODE, .LineEndCode = UT_DCMI_SYNC_LINE_END_CODE,
        .FrameStartUnmask = UT_DCMI_SYNC_UNMASK_ALL, .FrameEndUnmask = UT_DCMI_SYNC_UNMASK_ALL,
        .LineStartUnmask = UT_DCMI_SYNC_UNMASK_ALL, .LineEndUnmask = UT_DCMI_SYNC_UNMASK_ALL,
    };

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.SyncMode  = DCMI_SYNC_EMBEDDED;
    instance->Config.DataWidth = DCMI_DATA_WIDTH_8;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_EmbeddedSyncCodes( &syncCodes ) );
    TEST_ASSERT_EQUAL_HEX32( UT_DCMI_SYNC_FRAME_START_CODE, DCMI->ESCR & DCMI_ESCR_FSC );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}

/* ============================== INTERRUPT PRIORITY ============================= */

/**
 * \brief   Dcmi_Set_IrqPriority() rejects the request on an instance that was never initialized.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Set_IrqPriority_NotInitialized_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_IrqPriority( UT_DCMI_IRQ_PRIO ) );
}


/**
 * \brief   Dcmi_Set_IrqPriority() on an initialized instance forwards the priority to Nvic.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK is returned.
 */
void Ut_Dcmi_Set_IrqPriority_Initialized_ForwardsToNvic( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );

    Nvic_Set_PeriphIrq_Prio_ExpectAndReturn( UT_DCMI_NVIC_IRQ, UT_DCMI_IRQ_PRIO, NVIC_REQUEST_OK );

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_IrqPriority( UT_DCMI_IRQ_PRIO ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Get_IrqPriority() rejects a null output pointer.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_Get_IrqPriority_NullPtr_ReturnsError( void )
{
#if defined(DCMI)
    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
#endif /* DCMI */

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_IrqPriority( DCMI_NULL_PTR ) );
}

/* ===================================== PINS ===================================== */

/**
 * \brief   Dcmi_InitPixClkGpio() rejects the "unused" pin item.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_InitPixClkGpio_Unused_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_InitPixClkGpio( DCMI_PIXCLK_PIN_UNUSED ) );
}


/**
 * \brief   Dcmi_InitSyncGpio() rejects the request when either pin is "unused".
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_InitSyncGpio_OneUnused_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR,
                       Dcmi_InitSyncGpio( DCMI_HSYNC_PIN_UNUSED, DCMI_VSYNC_PIN_UNUSED ) );
}


/**
 * \brief   Dcmi_InitDataGpio() rejects the "unused" pin item.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_InitDataGpio_Unused_ReturnsError( void )
{
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_InitDataGpio( DCMI_DATA_PIN_UNUSED ) );
}

/* ======================== DMA DATA COUNT (PURE LOGIC) =========================== */

/**
 * \brief   DcmiPriv_ComputeDmaWordCnt() rejects a null output pointer.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned.
 */
void Ut_Dcmi_ComputeDmaWordCnt_NullPtr_ReturnsError( void )
{
#if defined(DCMI)
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, DcmiPriv_ComputeDmaWordCnt( UT_DCMI_DMA_WORD_BYTE, DCMI_NULL_PTR ) );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   DcmiPriv_ComputeDmaWordCnt() rejects a zero size and a size that is not a multiple of 4.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned for both, the output stays unchanged.
 */
void Ut_Dcmi_ComputeDmaWordCnt_InvalidSize_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_WordCnt_t wordCnt = UT_DCMI_DMA_WORD_CNT_SENTINEL;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, DcmiPriv_ComputeDmaWordCnt( 0u, &wordCnt ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, DcmiPriv_ComputeDmaWordCnt( UT_DCMI_DMA_SIZE_NOT_WORD_ALIGNED, &wordCnt ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_DMA_WORD_CNT_SENTINEL, wordCnt );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   DcmiPriv_ComputeDmaWordCnt() accepts the largest frame of one stream transfer
 *          (65535 words, DMA_SxNDTR.NDT) and returns its data count.
 *
 * \par Expected results
 * - DCMI_REQUEST_OK, the data count is the frame size in words (one word and 65535 words).
 */
void Ut_Dcmi_ComputeDmaWordCnt_UpToStreamMax_ReturnsWordCount( void )
{
#if defined(DCMI)
    dcmi_WordCnt_t wordCnt = 0u;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_ComputeDmaWordCnt( UT_DCMI_DMA_WORD_BYTE, &wordCnt ) );
    TEST_ASSERT_EQUAL_UINT32( 1u, wordCnt );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK,
                       DcmiPriv_ComputeDmaWordCnt( UT_DCMI_DMA_WORD_CNT_MAX * UT_DCMI_DMA_WORD_BYTE, &wordCnt ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_DMA_WORD_CNT_MAX, wordCnt );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   DcmiPriv_ComputeDmaWordCnt() rejects a frame one word above the stream maximum.
 *
 * \par Expected results
 * - DCMI_REQUEST_ERROR is returned, the output stays unchanged.
 */
void Ut_Dcmi_ComputeDmaWordCnt_AboveStreamMax_ReturnsError( void )
{
#if defined(DCMI)
    dcmi_WordCnt_t wordCnt = UT_DCMI_DMA_WORD_CNT_SENTINEL;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR,
                       DcmiPriv_ComputeDmaWordCnt( ( UT_DCMI_DMA_WORD_CNT_MAX * UT_DCMI_DMA_WORD_BYTE ) +
                                                   UT_DCMI_DMA_FRAME_SIZE_MAX_STEP,
                                                   &wordCnt ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_DMA_WORD_CNT_SENTINEL, wordCnt );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/* ===================== LINES WITHOUT THE DCMI PERIPHERAL ====================== */

/**
 * \brief   Peripheral check of every public function on a line without the DCMI peripheral
 *          (STM32H503, STM32H543, STM32H553).
 *
 * \par Expected results
 * - Every function returns DCMI_REQUEST_ERROR and leaves its output parameter unchanged.
 * - Dcmi_Task does nothing, Dcmi_Get_ModuleVersion still returns the version of the module.
 */
void Ut_Dcmi_NoPeripheral_AllFunctions_ReturnError( void )
{
#if !defined(DCMI)
    dcmi_Config_t          config       = { DCMI_DATA_WIDTH_8 };
    dcmi_Pixel_t           buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];
    dcmi_CaptureState_t    captureState = DCMI_STATE_ERROR;
    dcmi_FrameCnt_t        frameCount   = UT_DCMI_UNTOUCHED_VALUE;
    dcmi_Size_t            frameSize    = UT_DCMI_UNTOUCHED_VALUE;
    dcmi_IrqPrio_t         irqPriority  = UT_DCMI_IRQ_PRIO;
    const dcmi_Window_t    window       = { 0u };
    const dcmi_Selection_t selection    = { DCMI_FRAME_RATE_ALL };
    const dcmi_SyncCodes_t syncCodes    = { 0u };
    dcmi_ModuleVersion_t   version      = Dcmi_Get_ModuleVersion();

    TEST_ASSERT_EQUAL_UINT8( 1u, version.Major );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_DefaultConfig( &config ) );
    TEST_ASSERT_EQUAL( DCMI_DATA_WIDTH_8, config.DataWidth );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Init( &config ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Deinit() );
    Dcmi_Task();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureStop() );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CaptureAbort() );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_CaptureState( &captureState ) );
    TEST_ASSERT_EQUAL( DCMI_STATE_ERROR, captureState );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_FrameCount( &frameCount ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_UNTOUCHED_VALUE, frameCount );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_CropWindow( &window ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_Selection( &selection ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_FrameSize( &frameSize ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_UNTOUCHED_VALUE, frameSize );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_EmbeddedSyncCodes( &syncCodes ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Set_IrqPriority( UT_DCMI_IRQ_PRIO ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_Get_IrqPriority( &irqPriority ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_IRQ_PRIO, irqPriority );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_InitPixClkGpio( DCMI_PIXCLK_PIN_UNUSED ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_InitSyncGpio( DCMI_HSYNC_PIN_UNUSED, DCMI_VSYNC_PIN_UNUSED ) );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_ERROR, Dcmi_InitDataGpio( DCMI_DATA_PIN_UNUSED ) );
#else
    TEST_IGNORE_MESSAGE( "MCU with DCMI" );
#endif /* DCMI */
}

/* ============================ BUFFER MODE ================================= */

/**
 * \brief   Dcmi_Set_CaptureStart() forwards DCMI_BUFFER_CIRCULAR as the circular stream mode.
 *
 * \par Expected results
 * - Dma_Init gets DMA_TRANSFER_MODE_CIRCULAR (the stream restarts the buffer at every frame);
 *   DCMI_BUFFER_LINEAR (normal mode) is checked by Ut_Dcmi_Set_CaptureStart_DmaConfigOk_ArmsCapture.
 */
void Ut_Dcmi_Set_CaptureStart_BufferCircular_StreamCircular( void )
{
#if defined(DCMI)
    dcmi_Pixel_t          buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];
    dcmi_InstanceData_t * instance = DCMI_NULL_PTR;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.BufferMode = DCMI_BUFFER_CIRCULAR;

    UtDcmi_Expect_CaptureStart();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
    TEST_ASSERT_EQUAL( DMA_TRANSFER_MODE_CIRCULAR, utDcmi_DmaConfig.TransferMode );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   Dcmi_Deinit() stops and releases the DMA stream configured by a capture; the next
 *          capture after a new initialization configures it again.
 *
 * \par Expected results
 * - Dcmi_Deinit() calls Dma_Set_TransferInactive() and Dma_Set_InterruptInactive() for the stream.
 * - The next Dcmi_Set_CaptureStart() calls Dma_Init() again (second call) with the new buffer mode.
 */
void Ut_Dcmi_Deinit_DmaStreamReleased_NextCaptureConfiguresAgain( void )
{
#if defined(DCMI)
    dcmi_Pixel_t          buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];
    dcmi_InstanceData_t * instance = DCMI_NULL_PTR;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    UtDcmi_Expect_CaptureStart();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );

    Dma_Set_TransferInactive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
    Dma_Set_InterruptInactive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
    Nvic_Set_PeriphIrq_Inactive_ExpectAndReturn( UT_DCMI_NVIC_IRQ, NVIC_REQUEST_OK );
    Rcc_Set_PeriphInactive_ExpectAndReturn( UT_DCMI_RCC_PERIPH, RCC_REQUEST_OK );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Deinit() );

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.BufferMode = DCMI_BUFFER_CIRCULAR;
    UtDcmi_Expect_CaptureStart();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );
    TEST_ASSERT_EQUAL_UINT32( UT_DCMI_DMA_INIT_CNT_TWO_CAPTURES, utDcmi_DmaInitCnt );
    TEST_ASSERT_EQUAL( DMA_TRANSFER_MODE_CIRCULAR, utDcmi_DmaConfig.TransferMode );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/**
 * \brief   The transfer complete callback of the DMA stream ends a snapshot capture and reports
 *          the frame; the transfer error callback reports DCMI_ERROR_DMA.
 *
 * \par Expected results
 * - After the transfer complete callback: the frame count is 1, the state is DCMI_STATE_IDLE.
 * - After the transfer error callback: the state is DCMI_STATE_ERROR.
 */
void Ut_Dcmi_DmaCallbacks_FrameAndError_UpdateState( void )
{
#if defined(DCMI)
    dcmi_Pixel_t        buffer[ UT_DCMI_BUFFER_SIZE_BYTE ];
    dcmi_CaptureState_t captureState = DCMI_STATE_CNT;
    dcmi_FrameCnt_t     frameCnt     = 0u;
    dcmi_InstanceData_t * instance   = DCMI_NULL_PTR;

    UtDcmi_Force_Initialized( DCMI_STATE_IDLE, DCMI_FUNCTION_INACTIVE );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );
    instance->Config.CaptureMode = DCMI_CAPTURE_SNAPSHOT;
    UtDcmi_Expect_CaptureStart();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Set_CaptureStart( buffer, UT_DCMI_BUFFER_SIZE_BYTE ) );

    utDcmi_DmaConfig.TransferCompleteCallback();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_FrameCount( &frameCnt ) );
    TEST_ASSERT_EQUAL_UINT32( 1u, frameCnt );
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_CaptureState( &captureState ) );
    TEST_ASSERT_EQUAL( DCMI_STATE_IDLE, captureState );

    utDcmi_DmaConfig.TransferErrorCallback();
    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, Dcmi_Get_CaptureState( &captureState ) );
    TEST_ASSERT_EQUAL( DCMI_STATE_ERROR, captureState );
#else
    TEST_IGNORE_MESSAGE( "No DCMI peripheral on this line" );
#endif /* DCMI */
}


/* =========================== LOCAL HELPER FUNCTIONS ============================ */

#if defined(DCMI)

/**
 * \brief Minimal valid configuration: embedded 8-bit synchronization (no HSYNC/VSYNC pin, no
 *        data pin needed by the parameter checks of Dcmi_Init), one pixel clock pin.
 */
static dcmi_Config_t UtDcmi_Get_MinimalConfig( void )
{
    dcmi_Config_t config;

    (void)Dcmi_Get_DefaultConfig( &config );
    config.SyncMode    = DCMI_SYNC_EMBEDDED;
    config.DataWidth   = DCMI_DATA_WIDTH_8;
    config.IrqPriority = UT_DCMI_IRQ_PRIO;
    config.PixClkPin   = DCMI_PIXCLK_PIN_PA6;

    return ( config );
}


/**
 * \brief Forces the single Dcmi instance into the initialized state through
 *        \ref DcmiPriv_Get_Instance, without calling Dcmi_Init (see the file header note).
 *
 * \param captureState [in] : Capture state to force.
 * \param cropActive   [in] : Crop feature state to force.
 */
static void UtDcmi_Force_Initialized( dcmi_CaptureState_t captureState, dcmi_FunctionState_t cropActive )
{
    dcmi_InstanceData_t * instance = DCMI_NULL_PTR;

    TEST_ASSERT_EQUAL( DCMI_REQUEST_OK, DcmiPriv_Get_Instance( &instance ) );

    instance->Initialized       = DCMI_FUNCTION_ACTIVE;
    instance->CaptureState      = captureState;
    instance->FrameCount        = 0u;
    instance->CropActive        = cropActive;
    instance->Window.FirstLine  = 0u;
    instance->Window.FirstPixel = 0u;
    instance->Window.LineCnt    = 0u;
    instance->Window.PixelCnt   = 0u;
    instance->Config.Format     = DCMI_FORMAT_RAW;
    instance->Config.DataWidth  = DCMI_DATA_WIDTH_8;
    instance->Config.SyncMode   = DCMI_SYNC_HARDWARE;
    instance->Config.IrqPriority = UT_DCMI_IRQ_PRIO;
    instance->Config.FrameCallback = DCMI_NULL_PTR;
    instance->Config.ErrorCallback = DCMI_NULL_PTR;
}


/**
 * \brief Dma_Init stub: records the stream configuration and counts the calls.
 */
static dma_RequestState_t UtDcmi_DmaInitStub( dma_ConfigStruct_t * const dmaConfig, int callCnt )
{
    (void)callCnt;
    utDcmi_DmaConfig = *dmaConfig;
    utDcmi_DmaInitCnt++;

    return ( DMA_REQUEST_OK );
}


/**
 * \brief Expectations of a Dcmi_Set_CaptureStart() that configures and starts the DMA stream
 *        (DMA_PERIPH_1 / DMA_STREAM_0 of the zero initialized instance; Dma_Init recorded by
 *        UtDcmi_DmaInitStub).
 */
static void UtDcmi_Expect_CaptureStart( void )
{
    Dma_Get_DefaultConfig_ExpectAnyArgsAndReturn( DMA_REQUEST_OK );
    Dma_Init_StubWithCallback( UtDcmi_DmaInitStub );
    Dma_Set_TransferErrorIrqActive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
    Dma_Set_TransferCompleteIrqActive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
    Dma_Set_InterruptActive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
    Dma_Set_TransferActive_ExpectAndReturn( DMA_PERIPH_1, DMA_STREAM_0, DMA_REQUEST_OK );
}

#endif /* DCMI */
