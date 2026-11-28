// license:BSD-3-Clause
// 幅の決まった整数の短い名前。音源のヘッダーはどれもここから入るので、よく使う標準ヘッダーもここで読む

#pragma once

#include <cstdint>
#include <type_traits>

// 符号付きを決めてから、同じ幅の符号なし
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using u8 = std::make_unsigned_t<s8>;
using u16 = std::make_unsigned_t<s16>;
using u32 = std::make_unsigned_t<s32>;
using u64 = std::make_unsigned_t<s64>;
static_assert(sizeof(u8) == 1 && sizeof(u16) == 2 && sizeof(u32) == 4 && sizeof(u64) == 8);

#include <cstddef>
#include <vector>
#include <array>
#include <string>
#include <memory>
#include <functional>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdio>
