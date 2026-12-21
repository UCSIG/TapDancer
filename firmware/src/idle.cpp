/// @file idle.cpp
///
/// Sleep the CPU whenever no task is ready to run.
#include <Arduino.h>

// FPSCR exception flags (IOC, DZC, OFC, UFC, IXC, IDC).
#define FPU_EXCEPTION_MASK 0x0000009F

/// FreeRTOS only enters tickless sleep for idle periods of 2+ ticks, so the
/// idle task would spin through every shorter delay(). Sleep until the next
/// event (the tick interrupt at the latest) instead.
extern "C" void vApplicationIdleHook(void) {
    // A pending FPU exception from float math would wake the CPU at once.
    __set_FPSCR(__get_FPSCR() & ~(FPU_EXCEPTION_MASK));
    (void)__get_FPSCR();
    NVIC_ClearPendingIRQ(FPU_IRQn);

    waitForEvent();
}
