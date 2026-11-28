// license:BSD-3-Clause
// プログラム ROM の音色の表を引く: 音色の記録、キット、名前、絵、パネルの文字

#pragma once

#include "compat/types.h"
#include "xg/voice_rom_layout.h"

namespace xg {

using namespace rom_position;

class voice_rom
{
public:
	explicit voice_rom(std::shared_ptr<const std::vector<u8>> rom) : m_rom(std::move(rom))
	{
		// この版の ROM でなければ使わない（大きさ、最初の名前 3 つの FNV-1a、絵の表の頭）
		if (!m_rom || m_rom->size() != PROGRAM_ROM_SIZE)
			return;
		u32 hash = 0x811c9dc5u;
		for (u32 from : { VOICES + 2, KIT_NAMES, SFX_NAMES })
			for (u32 at = from; at < from + 8; at++)
				hash = (hash ^ byte(at)) * 0x01000193u;
		m_ok = hash == ROM_NAMES_HASH && be16(ICONS) == 0xfffc;
	}

	bool ok() const { return m_ok; }

	// パネルの文字（最初の NUL まで）。ROM が無ければ空
	std::string text(rom_text t) const
	{
		if (!m_ok)
			return {};
		const std::string s = chars(t.at, t.length);
		return s.substr(0, s.find('\0'));
	}
	// 品書きの語（後ろの空白を除く）
	std::string value(rom_text t) const { return trimmed(text(t)); }
	// 「=」までのラベル
	std::string label(rom_text t) const
	{
		std::string s = value(t);
		const size_t equal = s.find('=');
		if (equal != std::string::npos)
			s.resize(equal + 1);
		return s;
	}

	// XG のキットの番号（キットの記録の並び）。プログラムで決まり、無いキットは -1
	int kit_number(int msb, int prog) const
	{
		if (!m_ok || kit_name(msb, prog).empty())
			return -1;
		struct kit_program { u8 kit, prog; };
		static constexpr kit_program DRUMS[] = {   // バンク 127
			{ 0, 127 }, { 1, 1 }, { 2, 8 }, { 3, 16 }, { 4, 24 }, { 5, 25 }, { 6, 32 }, { 7, 40 }, { 8, 48 },
			{ 9, 2 }, { 10, 29 }, { 11, 26 }, { 12, 28 }, { 13, 27 }, { 14, 3 }, { 15, 9 }, { 16, 17 }, { 17, 33 },
			{ 18, 4 }, { 19, 5 }, { 20, 64 }, { 21, 65 }, { 22, 66 }, { 23, 6 }, { 24, 7 }, { 25, 30 }, { 26, 31 },
			{ 27, 41 }, { 34, 56 }, { 35, 57 }, { 36, 0 }, { 36, 126 },
		};
		static constexpr kit_program SFX[] = {      // バンク 126
			{ 28, 16 }, { 29, 17 }, { 30, 18 }, { 31, 32 }, { 32, 33 }, { 33, 34 }, { 47, 0 }, { 48, 1 },
		};
		const auto find = [prog](const auto &list) {
			for (const kit_program &k : list)
				if (k.prog == prog)
					return int(k.kit);
			return -1;
		};
		return msb == 127 ? find(DRUMS) : find(SFX);
	}

	// TG300B モードのキット。この順でパネルが送る。表に無いプログラムは先頭（Standard）
	struct tg_kit { int kit, prog; };
	static constexpr tg_kit TG300B_KITS[] = {
		{ 37, 0 }, { 38, 8 }, { 39, 16 }, { 40, 24 }, { 41, 25 }, { 42, 32 }, { 43, 40 }, { 44, 48 }, { 46, 56 }, { 45, 127 },
	};
	static int tg300b_kit_index(int prog)
	{
		for (size_t i = 0; i < std::size(TG300B_KITS); i++)
			if (TG300B_KITS[i].prog == prog)
				return int(i);
		return 0;
	}
	static int tg300b_kit_number(int prog) { return TG300B_KITS[tg300b_kit_index(prog)].kit; }
	std::string tg300b_kit_name(int prog) const { return value(NAMES_TG300B_KIT[tg300b_kit_index(prog)]); }

	// XG のモードで、そのバンクの LSB に音色の組があるか（見ない組なら true）
	bool lsb_ok(int mode, int set, int msb, int lsb) const
	{
		if (!m_ok || mode != 1 || (lsb & 0x7f) == 0)
			return true;
		const u32 table = lsb_table(byte(GROUP_XG + u32(msb & 0x7f)), set);
		return !table || byte(table + u32(lsb & 0x7f)) != byte(table);
	}

	// 音色の記録の位置。mode は 0 が GS、1 が XG（ほかは群 76）。引けなければ 0
	u32 lookup(int mode, int set, int msb, int lsb, int prog) const
	{
		if (!m_ok)
			return 0;
		const u32 bank = u32(msb & 0x7f), sub = u32(lsb & 0x7f);
		u32 group = 76;
		if (mode == 0 && byte(GROUP_GM + bank) != 0xff) {
			group = byte(GROUP_GM + bank);
		} else if (mode == 1) {
			if (bank == 16 && sub < 2)
				return 0;
			const u8 kind = byte(GROUP_XG + bank);
			const u32 table = lsb_table(kind, set);
			group = table ? byte(table + sub) : kind;
		}
		const u32 entry = VOICE_TABLE + group * 512 + u32(prog & 0x7f) * 4;
		if (entry + 4 > m_rom->size())
			return 0;
		const u32 rec = VOICES + be32(entry) * 2;
		return rec >= VOICES && rec + 16 <= VOICES_END ? rec : 0;
	}

	// ドラムキット（バンク 127 と 126）の名前。SilentKit と同じ名前のものは空
	std::string kit_name(int msb, int prog) const
	{
		const u32 at = kit_record(msb, prog);
		if (!at || std::memcmp(m_rom->data() + at, m_rom->data() + NAME_SILENT_KIT, 8) == 0)
			return {};
		return trimmed(chars(at, 8));
	}

	// ドラムの鍵ごとの楽器名（12 文字、鍵 13-91）。音の無い鍵（全部 *）と読めない文字は空
	std::string drum_key_name(int msb, int prog, int key) const
	{
		const u32 at = kit_record(msb, prog);
		if (!at || key < DRUM_KEY_FIRST || key >= DRUM_KEY_FIRST + DRUM_KEYS)
			return {};
		const u32 table = be32(at + 8);
		if (table < NAME_TABLES_FIRST || table + DRUM_KEYS * 12 > m_rom->size())
			return {};
		const std::string s = chars(table + u32(key - DRUM_KEY_FIRST) * 12, 12);
		const bool printable = std::all_of(s.begin(), s.end(), [](char c) { return u8(c) >= 0x20 && u8(c) <= 0x7e; });
		if (!printable || s.find_first_not_of('*') == std::string::npos)
			return {};
		return trimmed(s);
	}

	// 演奏画面の名前（8 文字そのまま）。ドラムはキットの名前、旋律は記録の名前
	std::string screen_name(u32 rec, int msb, int prog) const
	{
		if (const u32 at = kit_record(msb, prog))
			return chars(at, 8);
		if (!m_ok || !voice_record(rec))
			return {};
		return chars(rec + 2, 8);
	}

	// 演奏画面の絵（16 行）。ドラムは共通の絵、名前が無音の音色は 56、バンク 64 は 57、ほかはプログラムの絵
	bool icon_of(u32 rec, int msb, int prog, u16 rows[16]) const
	{
		if (m_ok && kit_bank(msb))
			return be16(DRUM_ICON) == 0x000e && copy_icon(DRUM_ICON, rows);
		if (!m_ok)
			return false;
		if (!voice_record(rec))
			return false;
		u32 picture = byte(ICON_OF_PROGRAM + u32(prog & 0x7f));
		if (std::memcmp(m_rom->data() + rec + 2, m_rom->data() + NAME_SILENT_VOICE, 7) == 0)
			picture = 56;
		else if (msb == 64)
			picture = 57;
		return copy_icon(ICONS + picture * 32, rows);
	}

	bool icon_at(u32 address, u16 rows[16]) const
	{
		return m_ok && address + 32 <= m_rom->size() && copy_icon(address, rows);
	}

private:
	static constexpr int DRUM_KEY_FIRST = 13, DRUM_KEYS = 79;

	u8 byte(u32 at) const { return (*m_rom)[at]; }
	u16 be16(u32 at) const { return u16(byte(at) << 8 | byte(at + 1)); }
	u32 be32(u32 at) const { return u32(be16(at)) << 16 | be16(at + 2); }
	std::string chars(u32 at, size_t n) const { return std::string(reinterpret_cast<const char *>(m_rom->data() + at), n); }

	static std::string trimmed(std::string s)
	{
		const size_t end = s.find_last_not_of(std::string(" \0", 2));
		s.resize(end == std::string::npos ? 0 : end + 1);
		return s;
	}

	static bool kit_bank(int msb) { return msb == 126 || msb == 127; }
	bool voice_record(u32 rec) const { return rec >= VOICES && rec + 16 <= VOICES_END; }

	// キットの記録（名前 8 文字と、鍵の名前の表の位置）。キットのバンクでなければ 0
	u32 kit_record(int msb, int prog) const
	{
		if (!m_ok || !kit_bank(msb))
			return 0;
		const bool drums = msb == 127;
		const u8 index = byte((drums ? KIT_MAP : SFX_MAP) + u32(prog & 0x7f));
		return (drums ? KIT_NAMES : SFX_NAMES) + u32(index) * 12;
	}

	// XG のバンクの種類から、LSB で音色の組を引く表。LSB を見ない種類は 0
	static u32 lsb_table(u8 kind, int set)
	{
		switch (kind) {
		case 0: return set == 0 ? GROUP_LSB0 : GROUP_LSB1;
		case 77: return GROUP_LSB77;
		case 0xc9: return set == 0 ? GROUP_LSBC9_0 : GROUP_LSBC9_1;
		default: return 0;
		}
	}

	bool copy_icon(u32 at, u16 rows[16]) const
	{
		for (u32 y = 0; y < 16; y++)
			rows[y] = be16(at + 2 * y);
		return true;
	}

	std::shared_ptr<const std::vector<u8>> m_rom;
	bool m_ok = false;
};

} // namespace xg
