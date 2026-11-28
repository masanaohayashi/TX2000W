// license:BSD-3-Clause
// 機械によって違うもの。いまは浮動小数点の非正規化数の扱いだけ

#pragma once

#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__)
#define TX2000W_MXCSR 1
#include <xmmintrin.h>
#endif

namespace smu2000 {

// 置いたスレッドで、消えたあとまで非正規化数を 0 として扱う（x86 の MXCSR の FTZ と DAZ）。消えるときに元の値へ戻す。
// 残響の尾が非正規化数になると float の演算が遅くなるのを避ける。設定はスレッドごとなので、音を作るたびにそのスレッドで置く。
// ARM では何もしない（出る音を変えないため）
class denormals_off
{
#ifdef TX2000W_MXCSR
	static constexpr unsigned FLUSH_TO_ZERO = 1u << 15, DENORMALS_ARE_ZERO = 1u << 6;
	unsigned m_before = _mm_getcsr();
public:
	denormals_off() noexcept { _mm_setcsr(m_before | FLUSH_TO_ZERO | DENORMALS_ARE_ZERO); }
	~denormals_off() { _mm_setcsr(m_before); }
#else
public:
	denormals_off() noexcept = default;
#endif
	denormals_off(const denormals_off &) = delete;
	denormals_off &operator=(const denormals_off &) = delete;
};

} // namespace smu2000
