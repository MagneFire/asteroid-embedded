/* Weak defaults for the barriers that host_mmio.h hands to the test. */
__attribute__((weak)) void dsb(void)
{
}

__attribute__((weak)) void dmb(void)
{
}
