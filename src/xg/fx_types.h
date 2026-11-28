// license:BSD-3-Clause
// リバーブ・コーラス・バリエーション（インサーションも）の種類の品書き。プログラム ROM の名前と種別の表から作る

#pragma once

#include "compat/types.h"
#include "xg/voice_rom_layout.h"

#include <atomic>

namespace xg {

struct fx_type { const char *name; u8 msb, lsb; };

namespace fx_detail {

struct menus {
	std::vector<std::array<char, 11>> names;          // fx_type::name が指す先。作ったあとは大きさを変えない
	std::vector<fx_type> lists[3];                     // リバーブ、コーラス、バリエーション（インサーションも）
};

// 1 度置いたらプロセスの終わりまで消さない（読んでいる側の参照を切らないため）
inline std::atomic<const menus *> &installed()
{
	static std::atomic<const menus *> held{ nullptr };
	return held;
}

inline const menus &current()
{
	static const menus empty;
	const menus *m = installed().load(std::memory_order_acquire);
	return m ? *m : empty;
}

} // namespace fx_detail

// ROM から品書きを作る。形が合わなければ false。2 つのプラグインが同時に呼んでも、置くのは先に作ったほうだけ
inline bool set_fx_type_rom(const std::vector<u8> &rom)
{
	using namespace rom_position;
	if (fx_detail::installed().load(std::memory_order_acquire))
		return true;
	const int count[3] = { FX_REVERB_TYPES, FX_CHORUS_TYPES, FX_VARIATION_TYPES };
	const u32 codes[3] = { FX_REVERB_CODES, FX_CHORUS_CODES, FX_VARIATION_CODES };
	const size_t total = size_t(count[0] + count[1] + count[2]);
	constexpr size_t NAME = 10;
	if (rom.size() < FX_TYPE_NAMES + NAME * total)
		return false;
	const u8 *names = rom.data() + FX_TYPE_NAMES;
	// 3 つとも同じ名前（効果なし）で始まり、リバーブの頭の種別は 00 00、バリエーションの最後は 40 xx
	const bool same_start = !std::memcmp(names, names + NAME * size_t(count[0]), NAME) &&
	                        !std::memcmp(names, names + NAME * size_t(count[0] + count[1]), NAME);
	if (!same_start || rom[codes[0]] != 0 || rom[codes[0] + 1] != 0 || rom[codes[2] + 2 * u32(count[2] - 1)] != 0x40)
		return false;

	auto *made = new fx_detail::menus;
	made->names.resize(total);
	size_t at = 0;
	for (int list = 0; list < 3; list++) {
		for (int i = 0; i < count[list]; i++, at++) {
			char *text = made->names[at].data();
			std::memcpy(text, names + NAME * at, NAME);
			size_t end = NAME;
			while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\0'))
				end--;
			text[end] = '\0';
			const u8 *code = rom.data() + codes[list] + 2 * u32(i);
			made->lists[list].push_back({ text, code[0], code[1] });
		}
	}
	const fx_detail::menus *expected = nullptr;
	if (!fx_detail::installed().compare_exchange_strong(expected, made, std::memory_order_acq_rel))
		delete made;
	return true;
}

inline const std::vector<fx_type> &rev_types() { return fx_detail::current().lists[0]; }
inline const std::vector<fx_type> &cho_types() { return fx_detail::current().lists[1]; }
inline const std::vector<fx_type> &ins_types() { return fx_detail::current().lists[2]; }

// 種別の値（MSB × 128 + LSB）の名前。バリエーション、リバーブ、コーラスの順に探し、どれにも無ければ「TYPE 49-01」の形
inline std::string fx_name(int value)
{
	const int msb = value >> 7, lsb = value & 0x7f;
	for (int list : { 2, 0, 1 })
		for (const fx_type &t : fx_detail::current().lists[list])
			if (t.msb == msb && t.lsb == lsb)
				return t.name;
	char text[16];
	std::snprintf(text, sizeof text, "TYPE %02X-%02X", msb, lsb);
	return text;
}

} // namespace xg
