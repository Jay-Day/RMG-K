#define HAVE_LRINT  1
#define HAVE_LRINTF 1

// The caller has denormals flushed to zero where that can be set.
#ifdef __SSE_MATH__
#define DISABLE_UNDENORMAL
#endif
