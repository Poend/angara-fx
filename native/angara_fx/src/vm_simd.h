#pragma once
#include "vm_ops.generated.h"
#if defined(_MSC_VER) || defined(__SSE2__)
#include <emmintrin.h>
#define NBVM_HAS_SSE2 1
#else
#define NBVM_HAS_SSE2 0
#endif

namespace nbvm {
#if NBVM_HAS_SSE2

inline __m128 load_ps(const KernelRead &r, int lane) {
    return r.broadcast ? _mm_set1_ps(*reinterpret_cast<const float *>(r.data))
                       : _mm_loadu_ps(reinterpret_cast<const float *>(r.data + lane));
}

inline __m128i load_si(const KernelRead &r, int lane) {
    return r.broadcast ? _mm_set1_epi32(static_cast<int>(*r.data))
                       : _mm_loadu_si128(reinterpret_cast<const __m128i *>(r.data + lane));
}

inline void store_ps(uint32_t *dst, int lane, __m128 v) {
    _mm_storeu_ps(reinterpret_cast<float *>(dst + lane), v);
}

inline void store_si(uint32_t *dst, int lane, __m128i v) {
    _mm_storeu_si128(reinterpret_cast<__m128i *>(dst + lane), v);
}

inline __m128i sse_select(__m128i mask, __m128i a, __m128i b) {
    return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b));
}

inline __m128 sse_select_ps(__m128 mask, __m128 a, __m128 b) {
    return _mm_castsi128_ps(sse_select(_mm_castps_si128(mask), _mm_castps_si128(a), _mm_castps_si128(b)));
}

inline __m128 sse_mad(__m128 a, __m128 b, __m128 c) {
    return _mm_add_ps(_mm_mul_ps(a, b), c);
}

inline __m128 sse_safe_div(__m128 a, __m128 b) {
    const __m128 abs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
    const __m128 eps = _mm_set1_ps(1e-8f);
    __m128 mask = _mm_cmpgt_ps(_mm_and_ps(b, abs_mask), eps);
    return _mm_and_ps(mask, _mm_div_ps(a, b));
}

#define NBVM_SIMD_LOOP(BODY)                                                                                  \
    for (int lane = 0; lane < lanes; lane += 4) {                                                             \
        BODY                                                                                                  \
    }

// Basic float ops
inline void simd_add(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_add_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_sub(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_sub_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_div(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, sse_safe_div(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_mad(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane)));)
}
inline void simd_lerp(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128 one = _mm_set1_ps(1.0f);
    NBVM_SIMD_LOOP(
        __m128 a = load_ps(in[0], lane);
        __m128 b = load_ps(in[1], lane);
        __m128 c = load_ps(in[2], lane);
        store_ps(out[0], lane, sse_mad(b, c, _mm_mul_ps(a, _mm_sub_ps(one, c))));
    )
}
inline void simd_sqrt(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128 eps = _mm_set1_ps(1e-8f);
    NBVM_SIMD_LOOP(
        __m128 a = load_ps(in[0], lane);
        __m128 mask = _mm_cmpgt_ps(a, eps);
        store_ps(out[0], lane, _mm_and_ps(mask, _mm_sqrt_ps(a)));
    )
}
inline void simd_neg(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128i sign = _mm_set1_epi32(int(0x80000000u));
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_xor_si128(load_si(in[0], lane), sign));)
}
inline void simd_abs(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128i mask = _mm_set1_epi32(0x7fffffff);
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_and_si128(load_si(in[0], lane), mask));)
}
inline void simd_min(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_min_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_max(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_max_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_clamp(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_min_ps(_mm_max_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}

// Float comparisons & select
inline void simd_cmplt(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmplt_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_cmple(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmple_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_cmpgt(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmpgt_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_cmpge(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmpge_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_cmpeq(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmpeq_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_cmpneq(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cmpneq_ps(load_ps(in[0], lane), load_ps(in[1], lane)));)
}
inline void simd_select(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, sse_select(load_si(in[0], lane), load_si(in[1], lane), load_si(in[2], lane)));)
}

// Integer, bitwise, logic, conversion
inline void simd_addi(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_add_epi32(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_subi(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_sub_epi32(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_cmplti(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_cmplt_epi32(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_cmpgti(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_cmpgt_epi32(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_cmpeqi(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_cmpeq_epi32(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_bit_and(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_and_si128(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_bit_or(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_or_si128(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_bit_xor(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_xor_si128(load_si(in[0], lane), load_si(in[1], lane)));)
}
inline void simd_bit_not(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128i all = _mm_set1_epi32(-1);
    NBVM_SIMD_LOOP(store_si(out[0], lane, _mm_xor_si128(load_si(in[0], lane), all));)
}
inline void simd_i2f(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(store_ps(out[0], lane, _mm_cvtepi32_ps(load_si(in[0], lane)));)
}

// Fused opcodes (hot in Niagara VectorVM!)
inline void simd_cmplt_select(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 m = _mm_cmplt_ps(load_ps(in[0], lane), load_ps(in[1], lane));
        store_ps(out[0], lane, sse_select_ps(m, load_ps(in[2], lane), load_ps(in[3], lane)));
    )
}
inline void simd_cmple_select(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 m = _mm_cmple_ps(load_ps(in[0], lane), load_ps(in[1], lane));
        store_ps(out[0], lane, sse_select_ps(m, load_ps(in[2], lane), load_ps(in[3], lane)));
    )
}
inline void simd_cmpeq_select(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 m = _mm_cmpeq_ps(load_ps(in[0], lane), load_ps(in[1], lane));
        store_ps(out[0], lane, sse_select_ps(m, load_ps(in[2], lane), load_ps(in[3], lane)));
    )
}
inline void simd_mad_add(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_add_ps(sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane)), load_ps(in[3], lane)));
    )
}
inline void simd_mad_sub0(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_sub_ps(sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane)), load_ps(in[3], lane)));
    )
}
inline void simd_mad_sub1(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_sub_ps(load_ps(in[3], lane), sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane))));
    )
}
inline void simd_mad_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_mul_ps(sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane)), load_ps(in[3], lane)));
    )
}
inline void simd_mad_sqrt(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_sqrt_ps(sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane))));
    )
}
inline void simd_mad_mad0(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 m = sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane));
        store_ps(out[0], lane, sse_mad(load_ps(in[3], lane), load_ps(in[4], lane), m));
    )
}
inline void simd_mad_mad1(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 m = sse_mad(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane));
        store_ps(out[0], lane, sse_mad(m, load_ps(in[3], lane), load_ps(in[4], lane)));
    )
}
inline void simd_mul_mad0(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, sse_mad(_mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane), load_ps(in[3], lane)));
    )
}
inline void simd_mul_mad1(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, sse_mad(load_ps(in[2], lane), load_ps(in[3], lane), _mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane))));
    )
}
inline void simd_mul_add(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_add_ps(_mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_mul_sub0(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_sub_ps(_mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_mul_sub1(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_sub_ps(load_ps(in[2], lane), _mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane))));
    )
}
inline void simd_mul_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_mul_ps(_mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_mul_max(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_max_ps(_mm_mul_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_add_mad1(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, sse_mad(load_ps(in[2], lane), load_ps(in[3], lane), _mm_add_ps(load_ps(in[0], lane), load_ps(in[1], lane))));
    )
}
inline void simd_add_add(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_add_ps(_mm_add_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_sub_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_mul_ps(_mm_sub_ps(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_sub_neg(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    const __m128i sign = _mm_set1_epi32(int(0x80000000u));
    NBVM_SIMD_LOOP(
        __m128 d = _mm_sub_ps(load_ps(in[0], lane), load_ps(in[1], lane));
        store_si(out[0], lane, _mm_xor_si128(_mm_castps_si128(d), sign));
    )
}
inline void simd_div_mad0(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, sse_mad(sse_safe_div(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane), load_ps(in[3], lane)));
    )
}
inline void simd_div_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        store_ps(out[0], lane, _mm_mul_ps(sse_safe_div(load_ps(in[0], lane), load_ps(in[1], lane)), load_ps(in[2], lane)));
    )
}
inline void simd_select_mul(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 s = sse_select_ps(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane));
        store_ps(out[0], lane, _mm_mul_ps(s, load_ps(in[3], lane)));
    )
}
inline void simd_select_add(const std::array<KernelRead, 5> &in, const std::array<uint32_t *, 2> &out, int lanes) {
    NBVM_SIMD_LOOP(
        __m128 s = sse_select_ps(load_ps(in[0], lane), load_ps(in[1], lane), load_ps(in[2], lane));
        store_ps(out[0], lane, _mm_add_ps(s, load_ps(in[3], lane)));
    )
}

#undef NBVM_SIMD_LOOP

inline ScalarKernel simd_kernel_for(Op op) {
    switch (op) {
        case Op::add: return &simd_add;
        case Op::sub: return &simd_sub;
        case Op::mul: return &simd_mul;
        case Op::div: return &simd_div;
        case Op::mad: return &simd_mad;
        case Op::lerp: return &simd_lerp;
        case Op::sqrt: return &simd_sqrt;
        case Op::neg: return &simd_neg;
        case Op::abs: return &simd_abs;
        case Op::min: return &simd_min;
        case Op::max: return &simd_max;
        case Op::clamp: return &simd_clamp;
        case Op::cmplt: return &simd_cmplt;
        case Op::cmple: return &simd_cmple;
        case Op::cmpgt: return &simd_cmpgt;
        case Op::cmpge: return &simd_cmpge;
        case Op::cmpeq: return &simd_cmpeq;
        case Op::cmpneq: return &simd_cmpneq;
        case Op::select: return &simd_select;
        case Op::addi: return &simd_addi;
        case Op::subi: return &simd_subi;
        case Op::cmplti: return &simd_cmplti;
        case Op::cmpgti: return &simd_cmpgti;
        case Op::cmpeqi: return &simd_cmpeqi;
        case Op::bit_and: return &simd_bit_and;
        case Op::bit_or: return &simd_bit_or;
        case Op::bit_xor: return &simd_bit_xor;
        case Op::bit_not: return &simd_bit_not;
        case Op::i2f: return &simd_i2f;
        case Op::cmplt_select: return &simd_cmplt_select;
        case Op::cmple_select: return &simd_cmple_select;
        case Op::cmpeq_select: return &simd_cmpeq_select;
        case Op::mad_add: return &simd_mad_add;
        case Op::mad_sub0: return &simd_mad_sub0;
        case Op::mad_sub1: return &simd_mad_sub1;
        case Op::mad_mul: return &simd_mad_mul;
        case Op::mad_sqrt: return &simd_mad_sqrt;
        case Op::mad_mad0: return &simd_mad_mad0;
        case Op::mad_mad1: return &simd_mad_mad1;
        case Op::mul_mad0: return &simd_mul_mad0;
        case Op::mul_mad1: return &simd_mul_mad1;
        case Op::mul_add: return &simd_mul_add;
        case Op::mul_sub0: return &simd_mul_sub0;
        case Op::mul_sub1: return &simd_mul_sub1;
        case Op::mul_mul: return &simd_mul_mul;
        case Op::mul_max: return &simd_mul_max;
        case Op::add_mad1: return &simd_add_mad1;
        case Op::add_add: return &simd_add_add;
        case Op::sub_mul: return &simd_sub_mul;
        case Op::sub_neg: return &simd_sub_neg;
        case Op::div_mad0: return &simd_div_mad0;
        case Op::div_mul: return &simd_div_mul;
        case Op::select_mul: return &simd_select_mul;
        case Op::select_add: return &simd_select_add;
        default: return nullptr;
    }
}
#else
inline ScalarKernel simd_kernel_for(Op) { return nullptr; }
#endif
} // namespace nbvm
