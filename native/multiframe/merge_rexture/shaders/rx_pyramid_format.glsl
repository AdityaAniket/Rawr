// Storage format of the alignment pyramid. The production merge keeps it in fp16 (RX_HALF): half the memory traffic, and phones
// filter it in hardware at full rate, which fp32 is not. The verification build stays fp32, as its reference.
#ifdef RX_HALF
#define RX_PYR r16f
#else
#define RX_PYR r32f
#endif
