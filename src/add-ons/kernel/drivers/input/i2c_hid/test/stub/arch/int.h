#include <SupportDefs.h>
enum interrupt_trigger_mode { B_EDGE_TRIGGERED = 1, B_LEVEL_TRIGGERED = 2, B_LOW_ACTIVE_POLARITY = 4, B_HIGH_ACTIVE_POLARITY = 8,
	B_FALLING_EDGE_POLARITY = 16, B_RISING_EDGE_POLARITY = 32 };
void arch_int_configure_io_interrupt(int32 irq, int trigger, int polarity);
void arch_int_enable_io_interrupt(int32 irq);
void arch_int_disable_io_interrupt(int32 irq);
