#define kBUSCLK 1000
static inline unsigned long long GetTimerSystemTime(void) {
  static unsigned long long ticks;
  return ticks += 100;
}
