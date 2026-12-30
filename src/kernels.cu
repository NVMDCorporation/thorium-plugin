// CUDA wrapper around the shared kernels. Compiled to PTX at build time.
#include "shared.h"
#define GLOBAL
#define PARAMS const Params*
#define PASS const Pass*
#define FN __device__ static inline
#define F4 make_float4
#define SQRT sqrtf
#define EXP expf
#define LOG2 log2f
#define LOG10 log10f
#define EXP2 exp2f
#define EXP10 exp10f
#define POW powf
#define SIN sinf
#define COS cosf
#define FABS fabsf
#define FLOOR floorf
#define FMIN fminf
#define FMAX fmaxf
__device__ static inline float4 operator+(float4 a, float4 b) { return make_float4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); }
__device__ static inline float4 operator*(float4 a, float s) { return make_float4(a.x * s, a.y * s, a.z * s, a.w * s); }
#define ENTRY(n) extern "C" __global__ void k_##n(const float4* a, const float4* b, const float4* c, const float4* d, \
    float4* o, const Params P, const Pass q) { \
    int x = blockIdx.x * blockDim.x + threadIdx.x, y = blockIdx.y * blockDim.y + threadIdx.y; \
    if (x < q.w && y < q.h) px_##n(a, b, c, d, o, &P, &q, x, y); }
#include "kernels.cl"
