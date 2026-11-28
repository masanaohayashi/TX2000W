// license:BSD-3-Clause
// 音色の記録とプログラム ROM の表から、声 1 つに書く語を組む式（doc/voice-flow/driver.md）

#pragma once

#include "compat/types.h"
#include "xg/synth_state.h"
#include "xg/voice_rom_layout.h"

namespace xg {
namespace nv {

using namespace rom_position;

// ---- プログラム ROM を読む

struct rom_view {
	const u8 *bytes = nullptr;
	rom_view(const u8 *p = nullptr) : bytes(p) {}
	explicit operator bool() const { return bytes != nullptr; }
	u8 operator[](u32 at) const { return bytes[at]; }
	u16 be16(u32 at) const { return u16(bytes[at] << 8 | bytes[at + 1]); }
	int be16s(u32 at) const { return s16(be16(at)); }
	u32 be32(u32 at) const { return u32(be16(at)) << 16 | be16(at + 2); }
};

inline u32 be32_at(const u8 *p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }

// 符号付きの 1 バイト・2 バイトとして読み直す（実機は 1 バイト・1 語に詰めて計算する）
inline int as_s8(int v) { return s8(u8(v)); }
inline int as_s16(int v) { return s16(u16(v)); }
// 0 の側へ丸めて 256 で割る
inline int div256(int v) { return v < 0 ? -(-v >> 8) : v >> 8; }
inline int clamp_int(int v, int low, int high) { return v < low ? low : v > high ? high : v; }

// ---- 記録の並び

// 音色の記録: 頭のバイトが要素のビットマスク、1 が音量、12 から要素が 84 バイトずつ
constexpr u32 VOICE_ELEMENT_MASK = 0, VOICE_LEVEL = 1, VOICE_ELEMENTS = 12;
constexpr int ELEM_BYTES = 84;

namespace elem_at {
constexpr int wave_set_high = 2, wave_set_low = 3;
constexpr int key_low = 4, key_high = 5, velocity_low = 6, velocity_high = 7;
constexpr int filter_eg_velocity_table = 8;
constexpr int lfo_wave = 9;              // 0 はのこぎり、1 は三角、2 以上はサンプル＆ホールド
constexpr int lfo_phase_reset = 10;      // 0 なら押すたびに位相が乱数
constexpr int lfo_rate = 11, lfo_delay = 12, lfo_fade = 13;
constexpr int lfo_pitch_depth = 14, lfo_filter_depth = 15, lfo_level_depth = 16;
constexpr int coarse_tune = 17, fine_tune = 18, key_follow = 19, key_pivot = 20;
constexpr int pitch_eg_range = 21, pitch_eg_velocity_depth = 22, pitch_eg_rate_velocity = 23;
constexpr int pitch_eg_rate_key_depth = 24, pitch_eg_rate_key_center = 25;
constexpr int pitch_eg_rates = 26, pitch_eg_release_rate = 29;       // 速さが 4 段（最後が離し）
constexpr int pitch_eg_start_level = 30;
constexpr int pitch_eg_levels = 31, pitch_eg_last_level = 33, pitch_eg_release_level = 34;   // 高さが 4 段（最後が離し）
constexpr int resonance = 35, velocity_lift = 36, cutoff = 37;
constexpr int cutoff_curve_kind = 38, cutoff_curve_row_high = 44, cutoff_curve_row_low = 45;
constexpr int filter_eg_velocity_depth = 46, filter_eg_rate_velocity = 47;
constexpr int filter_eg_rate_key_depth = 48, filter_eg_rate_key_center = 49;
constexpr int filter_eg_attack_rate = 50, filter_eg_first_rate = 51, filter_eg_second_rate = 52, filter_eg_release_rate = 53;
constexpr int filter_eg_start_level = 54, filter_eg_attack_level = 55, filter_eg_first_level = 56, filter_eg_second_level = 57, filter_eg_release_level = 58;
constexpr int level = 59, level_curve_kind = 60, level_curve_row_high = 66, level_curve_row_low = 67;
constexpr int velocity_curve = 68, pan_select = 69, rate_key_depth = 70, rate_key_center = 71;
constexpr int key_delay = 72, attack_rate = 73, first_decay_rate = 74, second_decay_rate = 75, release_rate = 76;
constexpr int first_decay_level = 77, second_decay_level = 78;
constexpr int wave_skip_high = 79, wave_skip_low = 80, resonance_velocity = 81, highpass = 82;
}

// ドラムの 1 打の記録。頭の 23 バイトはドラムセットアップと同じ順
namespace drum_at {
constexpr int gs_base_key = 0, fine_tune = 1, second_decay_level = 10;
constexpr int cutoff = 11, resonance = 12, attack_rate = 13, first_decay_rate = 14, second_decay_rate = 15;
constexpr int highpass = 20, sfx_pitch_key = 23, sfx_voice_high = 24, sfx_voice_low = 25;
constexpr int wave = 26, wave_base_key = 26, gs_pitch_offset = 27, pitch_offset = 28, level_offset = 29, wave_format = 38;
}

// 語の中の決まった値
constexpr u16 LOWPASS_WORD_FLAG = 0x1000, HIGHPASS_WORD_FLAG = 0x8000;
constexpr u16 PITCH_FORMAT3_FLAG = 0x4000;    // 形式 3 の波形の音程の語に立てる
constexpr u16 LFO_RESET_FLAG = 0x4000;        // 音程の包絡線の語に立てる。押鍵で LFO の位相を揃える
constexpr u16 NO_PITCH_TARGET = 0xffff;       // 音程の包絡線に書く行き先が無い
constexpr u16 PAN_CENTER_WORD = 0x0808;
constexpr u16 DRUM_LFO_WORD = 0x7000;
constexpr u16 MOVING_LEVEL_LFO = 0xaa00;      // 音量の LFO を動かしているときの語の上位
constexpr u16 HARD_CUT_RATE = 0xf000;         // オールサウンドオフの離しの速さ
constexpr u16 ROUTED_CHORUS_LOW = 0x10;       // インサーションへ送る声の、コーラス送りの語の下位
constexpr int ATTACK_FASTEST_RATE = 0x3f, ATTACK_START_LEVEL = 0x7e;
constexpr int SILENT_ATT = 0xfe;
constexpr int LFO_TRIANGLE_FLAG = 0x40;       // LFO の語の上位。三角波
constexpr int RELEASE_KEY_FLAG = 0x80;        // 離しの語の上位。離せの印
constexpr int DRUM_FIRST_DECAY_LEVEL = 0x04;
constexpr int BEND_CENTER = 0x2000;
constexpr int XG_PROGRAM = -1;                // gs_program に渡す。XG のモード
constexpr int SFX_NOTE = 64;                  // SFX の打を組む鍵
constexpr u8 SILENT_KIT = 0x80;               // 打の記録を持たないキット
constexpr u32 PORTA_TICK = 441;               // ポルタメントの刻み（10 ms）
constexpr u32 VIB_TICK = 882;                 // ビブラートのせり上がりの刻み（20 ms）
constexpr int VIB_PART_CNT_END = 127;         // Vib Depth のぶんのカウンタが止まる所
constexpr int FENV_NEXT = 0x8000;             // フィルタの包絡線の増分。すぐ次の段へ
constexpr int CUTOFF_MAX = 0x7c0;             // 共振が浅いときの切る高さの頭
constexpr int VOL_GAIN_DEF = ((100 + 1) * (127 + 1)) >> 7;    // 音量 100・エクスプレッション 127 の大きさ

// 声 1 つの語
namespace word {
enum : int {
	lowpass_cut,
	highpass_cut,
	resonance,
	amplitude_lfo,
	attack,
	first_decay,
	second_decay,
	release,
	lfo,
	pitch_env_rate,
	pitch_env_target,
	pitch,
	lead_high,
	lead_low,
	loop_high,
	loop_low,
	wave_high,
	wave_low,
	eq_low_previous,
	eq_low_feedback,
	eq_low_current,
	eq_high_feedback,
	eq_high_previous,
	eq_high_current,
	pan_mix,
	reverb_send,
	chorus_send,
	route_first,
	route_second,
	route_third,
	count
};
}

// 組み立てた語。write のビットが立っている語だけ書く
struct element_words {
	u16 v[word::count] = {};
	u64 write = 0;
	void set(int which, u16 value) { v[which] = value; write |= u64(1) << which; }
};

// 式の分かっていない語に置く値（素直な音色を実機で鳴らして読んだもの）。
// 声の EQ は素通し、ミキサはパート 1・音量 100・パン中央・リバーブ送り 40 のとき。出口 3 つ（route_*）までで、効果の戻りの語は含まない
constexpr u16 PLAIN_LEVEL_LFO = 0xfa00;
constexpr u16 PLAIN_EQ[6] = { 0xe05d, 0x1fa3, 0x2000, 0x0257, 0xfda9, 0x2000 };
constexpr u16 PLAIN_MIXER[6] = { 0x0808, 0x182b, 0xffff, 0x4d00, 0x4800, 0x4400 };

inline void put_plain_eq_and_mixer(element_words &w)
{
	for (int i = 0; i < 6; i++) {
		w.set(word::eq_low_previous + i, PLAIN_EQ[i]);
		w.set(word::pan_mix + i, PLAIN_MIXER[i]);
	}
}

// ---- 要素と波形

inline const u8 *element(rom_view rom, u32 rec, int index = 0) { return rom.bytes + rec + VOICE_ELEMENTS + u32(index * ELEM_BYTES); }

inline int element_count(rom_view rom, u32 rec)
{
	int n = 0;
	for (u8 mask = rom[rec + VOICE_ELEMENT_MASK] & 0x0f; mask; mask &= u8(mask - 1))
		n++;
	return n;
}

inline bool element_active(const u8 *e, int note, int vel)
{
	return e[elem_at::key_low] <= note && note <= e[elem_at::key_high] && e[elem_at::velocity_low] <= vel && vel <= e[elem_at::velocity_high];
}

inline int wave_set(const u8 *e) { return e[elem_at::wave_set_high] << 7 | (e[elem_at::wave_set_low] & 0x7f); }

// 波形の組から、鍵の上限が key 以上の最初の記録（16 バイト）。上限 127 の記録で止まる
inline const u8 *wave_entry(rom_view rom, int set, int key)
{
	constexpr int SETS = 0x1f8, RECORDS_PER_SET = 80, RECORD = 16;
	if (set < 0 || set >= SETS)
		return nullptr;
	const u8 *record = rom.bytes + WAVE_BASE + rom.be16(SET_TABLE + u32(set) * 2);
	for (int i = 0; i < RECORDS_PER_SET; i++, record += RECORD)
		if (record[3] == 0x7f || record[3] >= key)
			return record;
	return nullptr;
}

struct wave_info {
	int level;           // この波形ぶんの減衰（多段サンプルの段ごと）
	int base_key;        // もとの鍵
	int fine_cents;      // もとの鍵からのずれ（セント）
	u32 pre_loop, loop_len, format_addr;
};

inline wave_info read_wave(const u8 *e)
{
	return { e[0], e[1], as_s8(e[2]), be32_at(e + 4), be32_at(e + 8), be32_at(e + 12) };
}

// 逆向きのサンプル（ループの長さの最上位ビット）は、ループ前とループの長さの下 24 ビットを入れ替える
inline void swap_if_backwards(u32 &pre, u32 &loop)
{
	if (loop >> 31) {
		const u32 low = 0xffffff;
		const u32 pre_low = pre & low;
		pre = (pre & ~low) | (loop & low);
		loop = (loop & ~low) | pre_low;
	}
}

inline int key_follow(rom_view rom, const u8 *e)
{
	const int row = e[elem_at::key_follow];
	return row < 6 ? int(rom[KEY_FOLLOW_TAB + u32(row)]) : 100;
}

inline int key_pivot(const u8 *e) { return e[elem_at::key_pivot]; }
inline int coarse_semitones(const u8 *e) { return int(e[elem_at::coarse_tune]) - 64; }

// 要素の粗調と微調（セント）
inline int elem_tune(const u8 *e) { return coarse_semitones(e) * 100 + int(e[elem_at::fine_tune]) - 64; }

// 鳴らす鍵 note（ずらした shift 半音を含む）で、要素が出す高さの鍵。追従は押した鍵のぶんだけに掛かる
inline int sounding_key(rom_view rom, const u8 *e, int note, int shift)
{
	const int pivot = key_pivot(e);
	return pivot + (note - shift - pivot) * key_follow(rom, e) / 100 + shift + coarse_semitones(e);
}
inline int wave_note(rom_view rom, const u8 *e, int note, int shift = 0) { return clamp_int(sounding_key(rom, e, note, shift), 0, 127); }
// 0-127 からはみ出した半音（下なら負）
inline int note_overflow(rom_view rom, const u8 *e, int note, int shift = 0)
{
	const int key = sounding_key(rom, e, note, shift);
	return key - clamp_int(key, 0, 127);
}

// 遅れて鳴る要素の待ち（サンプル）。刻み 441 の数は 1, 2, 4, 8 のあと 12, 16, 24, 32, … と 1.5 倍と 4/3 倍を交互に。23 から先は同じ
constexpr u32 key_delay_steps(int n)
{
	if (n > 23)
		n = 23;
	return n < 4 ? 1u << (n - 1) : (n & 1 ? 3u : 2u) << (n / 2);
}
static_assert(key_delay_steps(1) == 1 && key_delay_steps(4) == 8 && key_delay_steps(5) == 12 && key_delay_steps(10) == 64);
inline u32 elem_wait(const u8 *e)
{
	const int n = e[elem_at::key_delay] & 0x7f;
	return n ? 441 * key_delay_steps(n) : 0;
}

// 音程の語。cents_extra は要素の外から足すセント。形式 3 の波形はビット 14 を立てる
inline u16 pitch_word(const wave_info &w, int note, int follow = 100, int cents_extra = 0, int pivot = 60)
{
	const int cents = follow * (note - pivot) + 100 * (pivot - w.base_key) + cents_extra + w.fine_cents;
	const int steps = cents * 1024 / 1200;                  // 1 オクターブが 1024
	return u16((steps & 0x3fff) | ((w.format_addr >> 30) == 3 ? PITCH_FORMAT3_FLAG : 0));
}

// ---- つまみを語の値に直す

inline int porta_step(rom_view rom, int time)
{
	if (time < 0 || time > 127)
		return 0;
	const int raw = rom.be16(PORTA_TAB + u32(time) * 2);
	return time < 24 ? raw << 9 : raw << 1;
}
// ポルタメントの残り（セント × 256）をセントに。下へ丸める
inline int glide_cents(int glide) { return glide >> 8; }

inline int bend_cents(int value14, int range)
{
	int d = value14 - 8192;
	if (d > 0)
		d = std::min(d * 8192 / 8190, 8192);     // 上側は 8191 で 1 段ぶんになるよう伸ばす
	return (d * range * 100) >> 13;              // 下へ丸める
}

// パートのデチューン（08 pp 09・0A）のセント。負は下へ丸める
inline int detune_cents(int high, int low)
{
	const int d = (high << 8) + (low << 4) - 0x800;
	const int scaled = d * (d < 0 ? 0x659 : 0x63a);
	return scaled < 0 ? -((0xffff - scaled) >> 16) : scaled >> 16;
}

// 音量とエクスプレッションの大きさ（0-128）。音量 0 は 0
inline int vol_gain(int volume, int expression)
{
	const int v = volume < 0 ? 100 : std::min(volume, 127);
	const int x = expression < 0 ? 127 : std::min(expression, 127);
	return v ? ((v + 1) * (x + 1)) >> 7 : 0;
}

// 割り当ての 1 つぶん（深さ 64 が 0）を、音量の目盛りへ足すぶんに
inline int amp_assign(rom_view rom, int depth, int value)
{
	const int d = depth - 64;
	if (!d || !value)
		return 0;
	const int step = u16(rom[AMP_ASSIGN_TAB + u32(std::abs(d))] * value) >> 8;
	return d < 0 ? -step : step;
}

inline int level_att(rom_view rom, int index) { return rom[LEVEL_TAB + u32(index)]; }
// 大きさ（0-128）の減衰
inline int gain_att(rom_view rom, int gain) { return gain > 0 ? 2 * level_att(rom, std::min(gain, 128) - 1) : 255; }
// 送りの値（0-127）の減衰
inline int send_att(rom_view rom, int value) { return value > 0 ? int(rom[SEND_TAB + u32(std::min(value, 127) - 1)]) : 255; }

// 明るさ（CC74）で切る高さを動かすぶん
inline int bright_shift(int value, bool gs = false)
{
	const int d = value - 64;
	if (!gs)
		return 16 * d;
	const int a = std::abs(d);
	const int shift = a <= 16 ? 8 * a : a <= 20 ? 128 + (a - 16) * 43 / 4 : 171 + (a - 20) * 64 / 3;
	return d < 0 ? -shift : shift;
}
// 共振（CC71）で共振の目盛りを動かすぶん（2 つで 1 段、0 の側へ丸める）
inline int reso_shift(int value) { return (value - 64) / 2; }

// ハイパスの語（パートの HPF は 64 が素のまま）
inline u16 filter2_word(int highpass, int part_hpf = 64)
{
	return u16(HIGHPASS_WORD_FLAG | clamp_int(16 * highpass + 24 * (part_hpf - 64), 0, 0x7ff));
}

// 強さの感度（08 pp 0C 深さ・0D ずらし）
inline int vel_sense(int vel, int depth, int offset)
{
	const int d = depth < 0 ? 64 : std::min(depth, 127);
	const int o = offset < 0 ? 64 : std::min(offset, 127);
	return clamp_int(vel * d / 64 + 2 * (o - 64), 1, 127);
}

inline int velocity_att(rom_view rom, int vel, int curve = 0)
{
	const u32 row = curve >= 0 && curve < 7 ? u32(curve) : 0;
	return level_att(rom, rom[VEL_CURVE + row * 128 + u32(vel & 0x7f)] & 0x7f);
}

// ---- EG の速さの目盛り

// 立ち上がり（CC73）と音程の包絡線のアタック。64 以下は遅くする足し算、上は ROM の表で頭打ち
inline int eg_rate_cc(rom_view rom, int base, int cc)
{
	if (cc < 0 || cc == 64)
		return std::min(base, 63);
	if (cc < 64)
		return std::min(63, base + (65 - cc) / 2);
	return std::min(int(rom[EG_RATE_CC + u32(std::min(cc, 127) - 64)]), base);
}
// 減衰（CC75）は足し算だけ
inline int eg_rate_cc_add(int base, int cc)
{
	if (cc < 0 || cc == 64)
		return base;
	if (cc < 64)
		return base + (67 - cc) / 4;
	return base - 7 * (std::min(cc, 127) - 64) / 16;
}
// 減衰 1 には立ち上がりのつまみが上側だけ効く
inline int eg_dec1_cc(int base, int cc)
{
	if (cc <= 64)
		return base;
	const int cap = 2 + ((127 - std::min(cc, 127)) >> 2);
	return cap < base ? cap : base;
}

// 鍵による速さの補正
inline int rate_key_corr(const u8 *e, int note)
{
	return div256((note - int(e[elem_at::rate_key_center])) * (int(e[elem_at::rate_key_depth]) - 64) * 16);
}
inline int clamp_idx(int i) { return clamp_int(i, 0, 127); }
// 目盛りと補正を足して表の索引に（2 倍）。rate_scale は 1 より遅くしない
inline int rate_scale(int raw, int corr) { return 2 * clamp_int(raw + corr, 1, 63); }
inline int rate_scale2(int raw, int corr) { return 2 * clamp_int(raw + corr, 0, 63); }
inline int attack_idx(int rate) { return std::min(2 * (rate > 0 ? rate : 4), 126); }

// 離し（CC72）。64 より下は素が 55 より速ければ効かず、55 で止まる。上は表で頭打ち（TG300B はプログラムごとにずらして引く）
inline int rel_rate_cc(rom_view rom, int base, int cc, int gs_program = XG_PROGRAM)
{
	if (cc < 0 || cc == 64)
		return base;
	if (cc < 64)
		return base > 55 ? base : std::min(55, base + (65 - cc) / 2);
	const int shift = gs_program == XG_PROGRAM ? 1 : int(rom[GS_REL_RATE_SHIFT_TAB + u32(gs_program & 0x7f)]);
	return std::min(int(rom[REL_RATE_CC + u32(std::min(cc, 127) - 64 + shift)]), base);
}

inline u16 attack_word(rom_view rom, const u8 *e, int cc_atk)
{
	const int rate = eg_rate_cc(rom, e[elem_at::attack_rate], cc_atk);
	return u16(rom[ATTACK_TAB + u32(attack_idx(rate))] << 8 | (rate < ATTACK_FASTEST_RATE ? ATTACK_START_LEVEL : 0));
}

inline u16 release_marked(int rate_byte, int att) { return u16((RELEASE_KEY_FLAG | (rate_byte & 0x7f)) << 8 | (att & 0xff)); }

inline u16 release_word(rom_view rom, const u8 *e, int note, int att, int cc_rel = 64, int gs_program = XG_PROGRAM)
{
	const int rate = rel_rate_cc(rom, e[elem_at::release_rate], cc_rel, gs_program);
	return release_marked(rom[REL_TAB + u32(rate_scale(rate, rate_key_corr(e, note)))], att);
}

// ダンパーで拾った音: 離しをやめて減衰 2 の速さに戻す（離せの印は立てたまま）
inline u16 damper_hold_word(rom_view rom, const u8 *e, int note, int att, int cc_dec = 64)
{
	const int index = clamp_idx(rate_scale2(eg_rate_cc_add(e[elem_at::second_decay_rate], cc_dec), rate_key_corr(e, note)));
	return release_marked(rom[DECAY_TAB + u32(index)], att);
}

// ---- 音量

inline int vel_shift(const u8 *e, int vel)
{
	const int lift = e[elem_at::velocity_lift];
	return lift ? std::min(127, vel + (((127 - vel) * lift * 36) >> 8)) : vel;
}

inline int level_with_gain(int level, int gain)
{
	if (level <= 0 || gain <= 0)
		return 0;
	return clamp_int((level * std::min(gain, 128)) >> 7, 1, 128);
}

// 鍵の曲線（ROM の曲線の表の行）。種類が 0xFF でなければ 0
inline int curve_at(rom_view rom, const u8 *e, int kind, int row_high, int row_low, int note)
{
	if (e[kind] != 0xff)
		return 0;
	const u32 at = LEVEL_CURVE + (u32(e[row_high]) << 8 | e[row_low]) * 128 + u32(note & 0x7f);
	return at < PROGRAM_ROM_SIZE ? as_s8(rom[at]) : 0;
}

inline int volume_level(rom_view rom, u32 rec, const u8 *e, int note)
{
	const int voice = rec ? int(rom[rec + VOICE_LEVEL]) * int(e[elem_at::level]) / 99 : 64;
	const int curve = as_s8(2 * curve_at(rom, e, elem_at::level_curve_kind, elem_at::level_curve_row_high, elem_at::level_curve_row_low, note));
	return clamp_int(voice + curve, 0, 128);
}

// 目盛りに乗らない減衰: 強さと、波形の段のぶん
inline int volume_rest(rom_view rom, const u8 *e, int note, int vel, int shift = 0)
{
	const u8 *wave = wave_entry(rom, wave_set(e), wave_note(rom, e, note, shift));
	return velocity_att(rom, vel_shift(e, vel), e[elem_at::velocity_curve]) + (wave ? wave[0] : 0);
}

inline int volume_att_from(rom_view rom, int level, int rest, int gain, int add = 0)
{
	int scaled = level_with_gain(level, gain);
	if (add)
		scaled = clamp_int(scaled + add, 0, 128);
	return 2 * clamp_int(level_att(rom, 0x80 + scaled) + rest, 0, 127);
}

inline int clamp_att(int v) { return clamp_int(v, 0, 255); }

// ---- パンと送り

// 左右の減衰の語。base はパートの表の位置、curve は音色の位置。使わないほうは -1
inline u16 pan_pair(rom_view rom, int base, int curve)
{
	int left = 0, right = 0;
	if (base >= 0) {
		left += rom[PAN_BASE_TAB + u32(base)];
		right += rom[PAN_BASE_TAB + u32(0x80 - base)];
	}
	if (curve >= 0) {
		left += rom[PAN_CURVE_TAB + u32(curve)];
		right += rom[PAN_CURVE_TAB + u32(0x80 - curve)];
	}
	return u16(std::min(left, 255) << 8 | std::min(right, 255));
}

inline int elem_pan(rom_view rom, const u8 *e, int note)
{
	const int select = e[elem_at::pan_select];
	return select == 15 ? rom[PAN_SEL_KEY + u32(note & 0x7f)] : rom[PAN_SEL_TAB + u32(select & 0xf)];
}
inline int voice_pan_pos(rom_view rom, const u8 *e, int note, int cc10 = 64) { return clamp_int(cc10 + elem_pan(rom, e, note) - 64, 0, 127); }
inline u16 voice_pan_word(rom_view rom, const u8 *e, int note, int cc10 = 64, int part_pan = 64)
{
	return pan_pair(rom, part_pan & 0x7f, voice_pan_pos(rom, e, note, cc10));
}
inline u16 drum_pan_word(rom_view rom, int pan, int part_pan = 64)
{
	return pan_pair(rom, (part_pan < 0 ? 64 : part_pan) & 0x7f, pan < 0 ? 64 : std::min(pan, 127));
}
inline u16 pan_rnd_word(rom_view rom, int r) { return pan_pair(rom, clamp_int(r, 0, 127), -1); }
// インサーションへ送る声は音色自身のパンだけ
inline u16 ins_pan_word(rom_view rom, int pos) { return pan_pair(rom, -1, clamp_int(pos, 0, 127)); }

// パンの位置で送りが目減りするぶん（中央で 0）
inline int pan_send_adj(rom_view rom, int pos) { return int(rom[PAN_SEND_TAB + u32(pos & 0x7f)]) - int(rom[PAN_SEND_TAB + 64]); }

// 送りの語の 1 バイト: パートの送り × 打の送りを表で引き、16 の下駄とパンの目減りを足す
inline int send_level_att(rom_view rom, int part_send, int extra_send, int pan)
{
	const int ps = part_send < 0 ? 40 : std::min(part_send, 127);
	const int ds = extra_send < 0 ? 127 : std::min(extra_send, 127);
	return clamp_int(16 + send_att(rom, ps * ds / 127) + pan_send_adj(rom, pan < 0 ? 64 : pan), 0, 255);
}

// ---- 共振と切る高さ

inline int reso_raw(const u8 *e, int vel, int part_res = 64)
{
	int own = e[elem_at::resonance];
	if (const int d = int(e[elem_at::resonance_velocity]) - 64) {
		const int weight = d > 0 ? 0x80 - (vel & 0x7f) : vel & 0x7f;
		own -= int(u32(18 * std::abs(d) * weight) & 0xffff) >> 8;
	}
	own = std::max(own, 0);
	const int knob = part_res - 64;
	return std::max(knob < 0 ? own + knob : std::max(own, knob), 0);
}
inline int reso_level(const u8 *e, int vel, int part_res = 64) { return (reso_raw(e, vel, part_res) >> 1) & 31; }

inline u16 cutoff_cap(u16 v, const u8 *e, int vel, int part_res = 64)
{
	if (reso_level(e, vel, part_res) >= 4 || (v & 0xfff) <= CUTOFF_MAX)
		return v;
	return u16((v & 0xf000) | CUTOFF_MAX);
}

// ---- フィルタの包絡線

inline int fenv_depth(rom_view rom, const u8 *e, int vel)
{
	const int d = int(e[elem_at::filter_eg_velocity_depth]) - 64;
	const int t = rom[(e[elem_at::filter_eg_velocity_table] ? FENV_VEL_TAB1 : FENV_VEL_TAB0) + u32(vel & 0x7f)];
	const int product = 36 * std::abs(d) * (d < 0 ? t : 0x80 - t);
	return int((u32(product) << 1) & 0xffff) >> 8;
}

// 高さのバイトの行き先
inline int fenv_target(rom_view rom, const u8 *e, int level, int vel)
{
	const int x = 2 * (level - 64);
	return 64 * (x - div256(x * fenv_depth(rom, e, vel)));
}

inline int fenv_key_adj(const u8 *e, int note)
{
	const int d = int(e[elem_at::filter_eg_rate_key_depth]) - 64;
	return d ? div256(16 * d * (note - int(e[elem_at::filter_eg_rate_key_center]))) : 0;
}
inline int fenv_vel_adj(const u8 *e, int vel)
{
	const int d = int(e[elem_at::filter_eg_rate_velocity]) - 64;
	if (!d)
		return 0;
	return div256(d > 0 ? 16 * d * vel : -16 * d * (0x80 - vel));
}

inline int fenv_inc(rom_view rom, int rate)
{
	return rate >= 63 ? FENV_NEXT : rom.be16s(FENV_INC_TAB + u32(std::max(rate, 0)) * 2);
}

// 包絡線の速さにつまみを掛ける。64 より上は表と小さいほう、下は大きいほう
inline int fenv_rate_cc(rom_view rom, int base, int cc)
{
	if (cc < 0 || (cc & 0x7f) == 64)
		return base;
	const int t = rom[FENV_ATK_CC + u32(cc & 0x7f)];
	return (cc & 0x7f) > 64 ? std::min(t, base) : std::max(t, base);
}
// 段 0 の速さ。下がる包絡線には遅くする側が効かない
inline int fenv_atk_rate(rom_view rom, const u8 *e, int cc_atk = 64)
{
	const bool falls = e[elem_at::filter_eg_attack_level] < e[elem_at::filter_eg_start_level];
	const int cc = (cc_atk & 0x7f) < 64 && falls ? 64 : cc_atk & 0x7f;
	return fenv_rate_cc(rom, e[elem_at::filter_eg_attack_rate], cc);
}
// 段 0 の行き先へすぐ着くか。鍵の補正の前とあとの 2 回見る
inline bool fenv_atk_instant(rom_view rom, const u8 *e, int cc_atk = 64, int note = 60)
{
	const int rate = fenv_atk_rate(rom, e, cc_atk);
	return rate >= 63 || std::max(rate + fenv_key_adj(e, note), 0) >= 63;
}
// ソフトペダルを踏んでいると、深さに使う強さを 32 下げる
inline int soft_vel(int vel, bool soft) { return soft ? std::max(vel - 32, 0) : vel; }

// 押したときの包絡線の値。すぐ着くなら段 0 の高さ、そうでなければ初めの高さ
inline int fenv_init(rom_view rom, const u8 *e, int vel, int cc_atk = 64, int note = 60)
{
	const int level = fenv_atk_instant(rom, e, cc_atk, note) ? e[elem_at::filter_eg_attack_level] : e[elem_at::filter_eg_start_level];
	return fenv_target(rom, e, level, vel);
}

// 切る高さの語。cap が true なら共振の浅い音を頭打ちにする（明るさのつまみは頭打ちの前に効くので、つまみを足すときは false）
inline u16 cutoff_of(rom_view rom, const u8 *e, int note, int vel, int facc, bool cap = true)
{
	const int curve = 32 * curve_at(rom, e, elem_at::cutoff_curve_kind, elem_at::cutoff_curve_row_high, elem_at::cutoff_curve_row_low, note);
	int cut = clamp_int(rom.be16(CUTOFF_TAB + 2 * u32(e[elem_at::cutoff])) + curve, 0, 0xfff) + (facc >> 2);
	cut = cut > 0x800 ? std::min(cut, 0xfff) & 0x7ff : 1;
	const u16 v = u16(LOWPASS_WORD_FLAG | cut);
	return cap ? cutoff_cap(v, e, vel) : v;
}

inline u16 cutoff_keyon(rom_view rom, const u8 *e, int note, int vel, bool cap = true, int cc_atk = 64, int fvel = -1)
{
	return cutoff_of(rom, e, note, vel, fenv_init(rom, e, fvel < 0 ? vel : fvel, cc_atk, note), cap);
}

// ---- 音程の包絡線

inline int cents_to_pitch(rom_view rom, int cents)
{
	const int c = std::abs(cents);
	int v = 0;
	if (c > 4800)
		v = (c / 1200) * 256 + rom.be16s(CENT_PITCH_TAB + u32(c % 1200) * 2);
	else if (c)
		v = rom.be16s(CENT_PITCH_TAB + u32(c) * 2);
	return cents < 0 ? -v : v;
}

inline u16 peg_word(rom_view rom, int cents, const u8 *e = nullptr)
{
	const u16 reset = !e || e[elem_at::lfo_phase_reset] ? LFO_RESET_FLAG : 0;
	return u16(reset | (cents_to_pitch(rom, cents) & 0x3fff));
}

// 高さのバイトをセントに。強さで深さが減り、幅（4 通り）で倍率が変わる
inline int peg_cents(const u8 *e, int level, int vel)
{
	const int d = level - 64;
	if (!d)
		return 0;
	int shrink = 0;
	if (const int depth = int(e[elem_at::pitch_eg_velocity_depth]) - 64) {
		const int weight = depth > 0 ? 0x80 - (vel & 0x7f) : vel & 0x7f;
		shrink = int((u32(as_s16(36 * std::abs(depth) * weight)) << 1) & 0xffff) >> 8;
	}
	// 上向きは実機も 1 を足す
	const int steps = d > 0 ? d + 1 - (int(u32(as_s16((d + 1) * shrink)) & 0xffff) >> 8)
	                        : -(d + (int(u32(-as_s16(d * shrink)) & 0xffff) >> 8));
	int v = as_s16(75 * steps);
	const int range = e[elem_at::pitch_eg_range];
	if (range == 0)
		v = as_s16(as_s16(v) >> 1) >> 1;
	else if (range == 1)
		v = as_s16(v) >> 1;
	else if (range == 3)
		v = as_s16(v) << 1;
	return d > 0 ? v : -v;
}

// パートの初めの高さ（08 pp 69）。幅 ±半オクターブ、強さの効かない目盛りで別に直して足す
inline int part_peg_cents(int value)
{
	const int d = value - 64;
	return d > 0 ? (75 * (d + 1)) >> 1 : -((-75 * d) >> 1);
}

inline int peg_level_of(const u8 *e, int stage) { return e[elem_at::pitch_eg_levels + clamp_int(stage, 0, 3)]; }

// 速さの目盛り。途中の判定は実機と同じく 1 バイトの符号付きで見る
inline int peg_rate_idx_of(const u8 *e, int raw, int note, int vel, int part_rate = 64, int cc_atk = 64)
{
	int r = raw + (as_s8(64 - part_rate) >> 2) + (as_s8(64 - cc_atk) >> 2);
	if (as_s8(r) > 63)
		r = 63;
	if (as_s8(r) < 0)
		r = 0;
	if (const int key_depth = int(e[elem_at::pitch_eg_rate_key_depth]) - 64)
		r += as_s16(16 * key_depth * (note - int(e[elem_at::pitch_eg_rate_key_center]))) >> 8;
	if (as_s8(r) < 0)
		r = 0;
	if (as_s8(r) >= 63)
		return 63;
	if (const int vel_depth = int(e[elem_at::pitch_eg_rate_velocity]) - 64) {
		const int product = vel_depth > 0 ? 16 * vel_depth * (vel & 0x7f) : -16 * vel_depth * (0x80 - (vel & 0x7f));
		r += int(u32(as_s16(product)) & 0xffff) >> 8;
	}
	return as_s8(r) > 62 ? 62 : r;
}
inline int peg_rate_reg_raw(rom_view rom, const u8 *e, int raw, int note, int vel, int part_rate = 64, int cc_atk = 64)
{
	return rom.be16s(PEG_RATE_TAB + 2 * u32(peg_rate_idx_of(e, raw, note, vel, part_rate, cc_atk)));
}
inline int peg_rate_reg_stage(rom_view rom, const u8 *e, int stage, int note, int vel, int part_rate = 64, int cc_atk = 64)
{
	return peg_rate_reg_raw(rom, e, e[elem_at::pitch_eg_rates + clamp_int(stage, 0, 3)], note, vel, part_rate, cc_atk);
}

// ---- ビブラートと LFO

// 実機で 128 段ずつ測った、Vib Depth（08 pp 16）のつまみの値ごとの頭。64 以下は 0。（値, 続く数）の並び
struct run { u8 value, count; };
template <size_t N>
constexpr std::array<u8, 128> from_runs(const run (&runs)[N])
{
	std::array<u8, 128> table{};
	size_t at = 64;
	for (const run &r : runs)
		for (int i = 0; i < r.count; i++)
			table[at++] = r.value;
	return table;
}
constexpr run VIB_DEPTH_RUNS_XG[] = { { 0, 1 }, { 29, 1 }, { 40, 1 }, { 52, 1 }, { 69, 1 }, { 86, 5 }, { 145, 5 }, { 150, 13 }, { 160, 12 }, { 163, 10 }, { 168, 10 }, { 173, 4 } };
constexpr run VIB_DEPTH_RUNS_GS[] = {
	{ 0, 1 }, { 6, 2 }, { 12, 2 }, { 17, 2 }, { 23, 1 }, { 29, 2 }, { 35, 2 }, { 40, 1 }, { 46, 2 }, { 52, 2 }, { 58, 2 }, { 63, 1 }, { 69, 2 }, { 75, 1 }, { 81, 2 }, { 86, 2 },
	{ 92, 2 }, { 104, 4 }, { 115, 3 }, { 127, 4 }, { 145, 3 }, { 147, 3 }, { 148, 3 }, { 150, 2 }, { 151, 1 }, { 154, 1 }, { 155, 1 }, { 158, 1 }, { 160, 1 }, { 165, 1 }, { 173, 7 },
};
constexpr std::array<u8, 128> VIB_DEPTH_TAB = from_runs(VIB_DEPTH_RUNS_XG);
constexpr std::array<u8, 128> VIB_DEPTH_TAB_GS = from_runs(VIB_DEPTH_RUNS_GS);

// ビブラートの速さのつまみ（08 pp 15）。中央のまわりは素の目盛りを残す印（63 と 0）
inline int vib_rate(int base, int cc, rom_view rom, int gs_program = XG_PROGRAM)
{
	if (cc < 0 || cc == 64)
		return base;
	const int c = std::min(cc, 127);
	int mark;
	if (gs_program != XG_PROGRAM) {
		constexpr int GS_SHIFT_ZERO = 14;
		mark = rom[VIB_RATE_CURVE + u32(clamp_int(c + rom[GS_VIB_RATE_SHIFT_TAB + u32(gs_program & 0x7f)] - GS_SHIFT_ZERO, 0, 127))];
	} else if (c == 63) {
		mark = 63;
	} else if (c >= 65 && c <= 74) {
		mark = 0;
	} else {
		mark = rom[VIB_RATE_CURVE + u32(c)];
	}
	return clamp_int(c < 64 ? std::min(mark, base) : std::max(mark, base), 0, 63);
}

// Vib Depth で深さを動かす。TG300B のモードでは下げられない
inline int vib_depth(int base, int cc, bool gs = false)
{
	if (cc < 0 || cc == 64 || (gs && cc < 64))
		return base;
	const int c = std::min(cc, 127);
	const int top = (gs ? VIB_DEPTH_TAB_GS : VIB_DEPTH_TAB)[size_t(c)];
	return clamp_int(c < 64 ? std::min(top, base) : std::max(top, base), 0, 255);
}

// Vib Delay（08 pp 17）。TG300B は音色の種類で 3 つの曲線を使い分ける
inline int vib_delay(int base, int cc, rom_view rom, int gs_program = XG_PROGRAM)
{
	if (cc < 0 || cc == 64)
		return base;
	u32 curve = VIB_DELAY_CURVE;
	if (gs_program != XG_PROGRAM) {
		const u8 kind = rom[GS_VIB_DELAY_CLASS_TAB + u32(gs_program & 0x7f)];
		curve = kind == 0x40 ? VIB_DELAY_CURVE_GS_SLOW : kind == 0x80 ? VIB_DELAY_CURVE_GS_MIDDLE : curve;
	}
	const int c = std::min(cc, 127);
	const int t = rom[curve + u32(c)];
	return std::max(c < 64 ? std::min(t, base) : std::max(t, base), 0);
}

// 深さの語の 1 バイトの大きさ（ビット 7 が立つと 8 倍の目盛り）
inline int depth_units(int d) { return d & 0x80 ? (d & 0x7f) * 8 : d & 0x7f; }
// せり上がりのカウンタの深さの語
inline int vib_count_word(rom_view rom, int count) { return rom[VIB_WORD_TAB + u32(rom[VIB_CNT_TAB + u32(count)])]; }

// 音色のせり上がりのぶんと Vib Depth のぶんの大きいほう
inline int vib_ramp_value(rom_view rom, int knob, int own_count, int part_count, bool gs = false)
{
	knob = knob < 0 ? 64 : std::min(knob, 127);
	if (gs)
		knob = std::max(knob, 64);
	int own = vib_count_word(rom, clamp_int(own_count, 0, 127));
	if (knob < 64) {
		const int u = depth_units(own) - 14 * (64 - knob);
		own = u <= 0 ? 0 : u < 128 ? u : 0x80 | std::min(u / 8, 127);
	}
	const int top = (gs ? VIB_DEPTH_TAB_GS : VIB_DEPTH_TAB)[size_t(knob)];
	int part = 0;
	if (top) {
		part = vib_count_word(rom, clamp_int(part_count, 0, 127));
		if (depth_units(part) >= depth_units(top))
			part = top;
	}
	return depth_units(part) > depth_units(own) ? part : own;
}

// Vib Depth の深さごとの、カウンタが頭に着く所
inline void vib_part_targets(rom_view rom, const std::array<u8, 128> &tops, u8 (&out)[128])
{
	for (size_t d = 0; d < 128; d++) {
		int count = 0;
		while (count < VIB_PART_CNT_END && depth_units(vib_count_word(rom, count)) < depth_units(tops[d]))
			count++;
		out[d] = u8(count);
	}
}
// Vib Depth のカウンタの 1 歩。音色のせり上がりの刻みで頭に着くよう、1 から 5 に収める
inline int vib_part_step(const u8 *e, int target) { return clamp_int((target + 1) / (e[elem_at::lfo_fade] + 1), 1, 5); }

// 音色のせり上がり: 遅れ（20 ms の目盛り）、止まる所、1 歩
inline int vib_delay_ticks(const u8 *e)
{
	const int delay = e[elem_at::lfo_delay];
	return delay ? 3 * delay / 4 + 3 : 0;
}
inline int vib_ramp_target(const u8 *e) { return e[elem_at::lfo_pitch_depth]; }
inline int vib_ramp_step(const u8 *e)
{
	const int depth = e[elem_at::lfo_pitch_depth], fade = e[elem_at::lfo_fade];
	return std::max(fade ? (depth - 1) / fade : depth, 1);
}
// 遅れが明けたときの音量の揺れ
inline int vib_amp_depth(const u8 *e) { return (2 * e[elem_at::lfo_level_depth]) & 0x7f; }
// 遅れかせり上がりがあり、揺れを持つ要素か
inline bool vib_ramps(const u8 *e)
{
	const bool shaped = e[elem_at::lfo_delay] || e[elem_at::lfo_fade];
	const bool moves = e[elem_at::lfo_pitch_depth] || e[elem_at::lfo_level_depth];
	return e[elem_at::lfo_wave] < 2 && shaped && moves;
}

// 音量の揺れの語の下位（割り当ての合計を 0-15 に収め、素の深さより小さくしない）
inline int amod_word(int sum, int base) { return (2 * std::max(clamp_int(sum, 0, 15), base)) & 0x7f; }
// 音程の揺れの語の下位（XG と TG300B で頭打ちの表が違う）
inline int pmod_word(rom_view rom, int sum, bool xg = true)
{
	return rom[VIB_WORD_TAB + u32(rom[(xg ? PMOD_CAP_XG : VIB_CAP_TAB) + u32(clamp_int(sum, 0, 127))])];
}

inline u16 lfo_step(rom_view rom, int rate) { return rom.be16(LFO_STEP_TAB + 2 * u32(rate & 0x3f)); }

// フィルタ側の LFO の深さ。割り当てのぶん（0-22）を段に直し、要素の深さより小さくしない
inline int lfo_fdepth(rom_view rom, const u8 *e, int extra = 0)
{
	const int n = clamp_int(extra, 0, 22);
	const int step = n < 2 ? 4 * n : ((n + 1) >> 1) + 4;
	return rom[LFO_FDEP_TAB + u32(std::max(step, e[elem_at::lfo_filter_depth] & 0x7f) & 0x7f)];
}

// 位相（0-0x7FFF）の波形。のこぎりは半分の大きさ
inline int lfo_fwave(u32 phase, bool triangle)
{
	const int p = int(phase & 0x7fff);
	if (!triangle)
		return (p < 0x4000 ? p : p - 0x8000) >> 1;
	return p < 0x2000 ? p : p < 0x6000 ? 0x4000 - p : p - 0x8000;
}
// 切る高さへ足すぶん（負のときは絶対値で掛けてから符号を戻す）
inline int lfo_fcut(int wave, int depth)
{
	const int amount = int((u32(std::abs(wave)) * u32(depth)) >> 9);
	return wave < 0 ? -amount : amount;
}
inline u32 lfo_next(u32 phase, u16 step) { return ((phase + step) & 0xffff) % 0x8000; }

// サンプル＆ホールド（LFO の波形が 2 以上）
inline bool sh_lfo(const u8 *e) { return e[elem_at::lfo_wave] >= 2; }
inline int sh_ticks(const u8 *e) { return std::max(0x40 - int(e[elem_at::lfo_rate]), 1); }
inline int sh_pitch_off(int random, const u8 *e) { return ((as_s8(random) >> 1) * e[elem_at::lfo_pitch_depth]) >> 2; }
inline bool lfo_rnd_phase(const u8 *e) { return e[elem_at::lfo_phase_reset] == 0; }

// ---- 声の EQ

// 係数の表から 3 つずつ。周波数と利得（4 つで 1 段）で引く
inline void eq_set(rom_view rom, element_words &w, int low_gain, int high_gain, int low_freq, int high_freq)
{
	const auto row = [](int freq, int gain, int lowest, int highest) {
		return u32(96 * (clamp_int(freq, lowest, highest) - lowest) + 3 * (clamp_int(gain, 0, 127) >> 2));
	};
	const u32 low = row(low_freq, low_gain, 4, 40), high = row(high_freq, high_gain, 28, 58);
	for (u32 i = 0; i < 3; i++) {
		w.set(word::eq_low_previous + int(i), rom.be16(EQ_LOW_TAB + 2 * (low + i)));
		w.set(word::eq_high_feedback + int(i), rom.be16(EQ_HIGH_TAB + 2 * (high + i)));
	}
}

// ---- ドラム

// キットの鍵の 1 打の記録。無ければ nullptr
inline const u8 *drum_record(rom_view rom, int kit, int note)
{
	if (!rom || (kit & SILENT_KIT))
		return nullptr;
	const u32 keys = rom.be32(DRUM_KIT_TABLE + 4 * u32(kit & 0x7f));
	if (keys < DRUM_KIT_RECORDS_FIRST || keys > DRUM_KIT_RECORDS_LAST)
		return nullptr;
	const u16 offset = rom.be16(keys + 2 * u32(note & 0x7f));
	return offset == 0xffff ? nullptr : rom.bytes + DRUM_RECORDS + offset;
}

// ドラムセットアップの項目（0-22）のキットの既定。記録から取るのは 2-10、16-19、21-22
inline int drum_setup_kit_default(rom_view rom, const u8 *rec, int index)
{
	if (index < 0 || index > 22)
		return 64;
	const bool from_record = (index >= 2 && index <= 10) || (index >= 16 && index <= 19) || index >= 21;
	if (!rec)
		return index < 11 ? int(rom[EMPTY_DRUM_RECORD + u32(index)]) : settings::drum_setup_default(index);
	return from_record ? int(rec[index]) : settings::drum_setup_default(index);
}

// 波形を持つ打か（持たない打は SFX の音色を指す）
inline bool drum_rec_has_wave(const u8 *rec) { return rec && rec[drum_at::sfx_voice_high] == 0xff && rec[drum_at::sfx_voice_low] == 0xff; }

inline u32 sfx_voice_record(rom_view rom, const u8 *rec)
{
	if (!rec || rec[drum_at::sfx_voice_high] == 0xff)
		return 0;
	const u32 index = u32(rec[drum_at::sfx_voice_high]) << 7 | (rec[drum_at::sfx_voice_low] & 0x7f);
	const u32 at = SFX_VOICES + 2 * rom.be32(SFX_VOICE_TABLE + 4 * index);
	return at >= SFX_VOICES && at + 16 <= SFX_VOICES_END ? at : 0;
}

// SFX の打の要素へ、ドラムセットアップの切る高さ・共振・立ち上がり・減衰 1・2 を足す
inline void sfx_setup_apply(u8 *e, int cut, int reso, int atk, int dec1, int dec2)
{
	const struct { int at, delta, top; } moves[] = {
		{ elem_at::cutoff, cut - 64, 127 }, { elem_at::resonance, (reso - 64) >> 1, 63 }, { elem_at::attack_rate, atk - 64, 63 },
		{ elem_at::first_decay_rate, dec1 - 64, 63 }, { elem_at::second_decay_rate, dec2 - 64, 63 },
	};
	for (const auto &m : moves)
		e[m.at] = u8(clamp_int(e[m.at] + m.delta, 0, m.top));
}

// 打の音程（セント）。TG300B のモードでは、基準の鍵が 64 でない打はその鍵と専用のずれを使う
inline int drum_cents(const u8 *rec, int coarse = 64, int fine = 64, bool gs = false)
{
	const int own_key = rec[drum_at::gs_base_key];
	const int key = gs && own_key != 64 ? coarse - 64 + own_key + as_s8(rec[drum_at::gs_pitch_offset]) : coarse + as_s8(rec[drum_at::pitch_offset]);
	return 100 * (key - rec[drum_at::wave_base_key]) + int(rec[drum_at::fine_tune]) - 64 + fine - 64;
}

// 打の音程の語。上下に頭がある（形式 3 の波形は上が 2 オクターブ）
inline u16 drum_pitch_word(rom_view rom, const u8 *rec, int cents)
{
	const int step = rom.be16(DRUM_PITCH_TAB + 2 * u32(std::min(std::abs(cents), 9600))) & 0x3fff;
	const bool format3 = (be32_at(rec + drum_at::wave_format) >> 30) == 3;
	const int v = clamp_int(cents < 0 ? -step : step, -0x1fff, format3 ? 0x7ff : 0x1bff);
	return u16((v & 0x3fff) | (format3 ? PITCH_FORMAT3_FLAG : 0));
}

// 記録の索引をドラムセットアップの値（64 が 0）でずらす
inline int drum_rec_idx(const u8 *rec, int at, int value)
{
	return clamp_idx((rec[at] & 0x7f) + (value < 0 ? 0 : value - 64));
}

// 打の減衰。打の音量が 0 なら 0xFE。強さの曲線は 1
inline int drum_att(rom_view rom, const u8 *rec, int level, int vel, int gain = VOL_GAIN_DEF)
{
	if (level <= 0)
		return SILENT_ATT;
	const int own = rec ? as_s8(rec[drum_at::level_offset]) : 0;
	const int scaled = clamp_int((level + own + 1) * clamp_int(gain, 0, 128) >> 7, 1, 128);
	return 2 * clamp_int(level_att(rom, 0x80 + scaled) + velocity_att(rom, vel, 1), 0, 127);
}

// 波形の番地とループの語（旋律は頭を skip だけ詰める）
inline void put_wave(element_words &w, const wave_info &wave, u32 skip = 0)
{
	u32 pre = wave.pre_loop, loop = wave.loop_len;
	swap_if_backwards(pre, loop);
	pre = pre > skip ? pre - skip : 0;
	w.set(word::lead_high, u16(pre >> 16));
	w.set(word::lead_low, u16(pre));
	w.set(word::loop_high, u16(loop >> 16));
	w.set(word::loop_low, u16(loop));
	w.set(word::wave_high, u16(wave.format_addr >> 16));
	w.set(word::wave_low, u16(wave.format_addr));
}

// 打 1 つの語に要るもの。ドラムセットアップの値とパートのつまみは 64 が素のまま
struct drum_request {
	const u8 *rec;
	int att;
	int coarse = 64, fine = 64, attack = 64, cutoff = 64, resonance = 64, first_decay = 64, second_decay = 64;
	int cents_extra = 0;
	bool gs = false;
	int part_cutoff = 64, part_resonance = 64, part_attack = 64, part_decay = 64;
};

inline element_words drum_note(rom_view rom, const drum_request &q)
{
	element_words w;
	const u8 *rec = q.rec;
	// 共振と切る高さ。パートの共振は上げる側が大きいほう、下げる側が引き算。共振が浅ければ切る高さは頭打ち
	const int own_reso = drum_rec_idx(rec, drum_at::resonance, q.resonance) >> 2;
	int reso = own_reso;
	if (q.part_resonance > 64)
		reso = std::max(own_reso, reso_shift(q.part_resonance));
	else if (q.part_resonance < 64)
		reso = std::max(own_reso + reso_shift(q.part_resonance), 0);
	int cut = rom.be16(CUTOFF_TAB + 2 * u32(drum_rec_idx(rec, drum_at::cutoff, q.cutoff))) & 0x7ff;
	if (q.part_cutoff != 64)
		cut = clamp_int(cut + bright_shift(q.part_cutoff, q.gs), 0, 0x7ff);
	if (reso < 4)
		cut = std::min(cut, CUTOFF_MAX);
	w.set(word::lowpass_cut, u16(LOWPASS_WORD_FLAG | cut));
	w.set(word::highpass_cut, filter2_word(rec[drum_at::highpass]));
	w.set(word::resonance, u16(reso << 11));
	w.set(word::amplitude_lfo, PLAIN_LEVEL_LFO);
	// 打の速さの索引は目盛りの 2 倍のまま。パートの立ち上がりは旋律と同じ表で、目盛り 16 より遅くしない
	int attack = drum_rec_idx(rec, drum_at::attack_rate, q.attack);
	if (q.part_attack != 64)
		attack = attack_idx(std::max(eg_rate_cc(rom, attack / 2, q.part_attack), 16));
	w.set(word::attack, u16(rom[ATTACK_TAB + u32(attack)] << 8 | (attack < 126 ? ATTACK_START_LEVEL : 0)));
	w.set(word::first_decay, u16(rom[DECAY_TAB + u32(drum_rec_idx(rec, drum_at::first_decay_rate, q.first_decay))] << 8 | DRUM_FIRST_DECAY_LEVEL));
	// パートの減衰は減衰 2 だけ
	int decay = drum_rec_idx(rec, drum_at::second_decay_rate, q.second_decay);
	if (q.part_decay != 64)
		decay = rate_scale2(eg_rate_cc_add(decay / 2, q.part_decay), 0);
	w.set(word::second_decay, u16(rom[DECAY_TAB + u32(decay)] << 8 | ((2 * (0x7f - rec[drum_at::second_decay_level])) & 0xff)));
	w.set(word::release, u16(q.att & 0xff));
	w.set(word::lfo, DRUM_LFO_WORD);
	w.set(word::pitch_env_rate, 0);
	w.set(word::pitch_env_target, 0);
	w.set(word::pitch, drum_pitch_word(rom, rec, drum_cents(rec, q.coarse, q.fine, q.gs) + q.cents_extra));
	put_wave(w, read_wave(rec + drum_at::wave));
	put_plain_eq_and_mixer(w);
	return w;
}

// ---- 旋律の 1 要素

// 1 要素の語に要るもの。note は鳴らす鍵（ずらした shift 半音を含む）、wave_key は波形を選ぶ鍵、curve_key は鍵の曲線を引く鍵
struct note_request {
	const u8 *elem;
	int note, att;
	int cents_extra = 0;
	int vel = 100;
	int cc_attack = 64, cc_decay = 64, cc_vib_rate = 64, cc_vib_depth = 64;
	int wave_key, curve_key;
	bool soft = false;
	int peg_initial = 64, peg_attack = 64;       // パートの音程の包絡線（08 pp 69・6A）
	int gs_program = XG_PROGRAM;
	int shift = 0;
};

inline element_words build_note(rom_view rom, const note_request &q)
{
	element_words w;
	const u8 *e = q.elem;
	const u8 *entry = wave_entry(rom, wave_set(e), wave_note(rom, e, q.wave_key, q.shift));
	if (!entry)
		return w;
	const wave_info wave = read_wave(entry);
	const int key = q.curve_key;

	w.set(word::lowpass_cut, cutoff_keyon(rom, e, key, q.vel, true, q.cc_attack, soft_vel(q.vel, q.soft)));
	w.set(word::highpass_cut, filter2_word(e[elem_at::highpass]));
	w.set(word::resonance, u16(reso_level(e, q.vel) << 11));

	// 遅れやせり上がりを持つ要素は揺れを 0 から始める。サンプル＆ホールドは音程の深さも 0
	const bool delayed = e[elem_at::lfo_delay] || e[elem_at::lfo_fade];
	w.set(word::amplitude_lfo, u16((PLAIN_LEVEL_LFO & 0xff00) | (delayed ? 0 : (2 * e[elem_at::lfo_level_depth]) & 0x7f)));
	const int rate = vib_rate(e[elem_at::lfo_rate] & 0x3f, q.cc_vib_rate, rom, q.gs_program);
	int depth = 0;
	if (!delayed && e[elem_at::lfo_wave] < 2)
		depth = vib_depth(rom[VIB_WORD_TAB + u32(rom[VIB_CNT_TAB + u32(clamp_int(e[elem_at::lfo_pitch_depth], 0, 63))])], q.cc_vib_depth, q.gs_program != XG_PROGRAM);
	w.set(word::lfo, u16(((e[elem_at::lfo_wave] ? LFO_TRIANGLE_FLAG : 0) | (rate & 0x3f)) << 8 | (depth & 0xff)));

	// 音程の包絡線。アタックの目盛りにはパートの値が立ち上がりのつまみと同じ表で効く。即到達なら段 0 の高さから
	const int peg_raw = q.peg_attack == 64 ? int(e[elem_at::pitch_eg_rates]) : eg_rate_cc(rom, e[elem_at::pitch_eg_rates], q.peg_attack);
	const int peg_rate = peg_rate_reg_raw(rom, e, peg_raw, key, q.vel, 64, q.cc_attack);
	w.set(word::pitch_env_rate, u16(peg_rate << 8));
	const int start = peg_rate == 127 ? peg_cents(e, e[elem_at::pitch_eg_levels], q.vel)
	                                  : peg_cents(e, e[elem_at::pitch_eg_start_level], q.vel) + part_peg_cents(q.peg_initial);
	w.set(word::pitch_env_target, peg_word(rom, start, e));

	// 音量の包絡線
	const int corr = rate_key_corr(e, key);
	const int attack = eg_rate_cc(rom, e[elem_at::attack_rate], q.cc_attack);
	const int decay1 = rom[DECAY_TAB + u32(clamp_idx(rate_scale(eg_dec1_cc(e[elem_at::first_decay_rate], q.cc_attack), corr)))];
	const int decay2 = rom[DECAY_TAB + u32(clamp_idx(rate_scale2(eg_rate_cc_add(e[elem_at::second_decay_rate], q.cc_decay), corr)))];
	const auto level_byte = [&](int at) { return (2 * (0x7f - e[at])) & 0xff; };
	w.set(word::attack, u16(rom[ATTACK_TAB + u32(attack_idx(attack))] << 8 | (attack < ATTACK_FASTEST_RATE ? ATTACK_START_LEVEL : 0)));
	w.set(word::first_decay, u16(decay1 << 8 | level_byte(elem_at::first_decay_level)));
	w.set(word::second_decay, u16(decay2 << 8 | level_byte(elem_at::second_decay_level)));
	w.set(word::release, u16(q.att & 0xff));

	// 音程は押した鍵のぶんに追従を掛け、ずらしたぶんと要素の調律を足す。0-127 からはみ出したぶんは引く
	const int extra = q.cents_extra + 100 * (q.shift - note_overflow(rom, e, q.note, q.shift)) + elem_tune(e);
	w.set(word::pitch, pitch_word(wave, q.note - q.shift, key_follow(rom, e), extra, key_pivot(e)));
	put_wave(w, wave, u32(e[elem_at::wave_skip_high]) * 128 + e[elem_at::wave_skip_low]);

	put_plain_eq_and_mixer(w);
	w.set(word::pan_mix, voice_pan_word(rom, e, q.note));
	// リバーブの送りはパンのぶん目減りする（切ってあるコーラスの送りはそのまま）
	const int pan_drop = pan_send_adj(rom, voice_pan_pos(rom, e, q.note));
	for (int i = 0; i < 2; i++) {
		const u16 plain = PLAIN_MIXER[1 + i];
		if ((plain & 0xff) != 0xff)
			w.set(word::reverb_send + i, u16((plain & 0xff00) | clamp_int((plain & 0xff) + pan_drop, 0, 255)));
	}
	return w;
}

} // namespace nv
} // namespace xg
