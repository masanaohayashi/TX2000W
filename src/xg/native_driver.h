// license:BSD-3-Clause
// MIDI と音源の設定から、声 128 個のどれに、いつ、どの語を書き、いつ鍵を押すかを決める（doc/voice-flow/driver.md）

#pragma once

#include "xg/native_voice.h"
#include "xg/synth_state.h"


namespace xg {

namespace word = nv::word;

class native_driver
{
public:
	static constexpr int PARTS = 64;
	static constexpr int SLOTS = 128;          // 0-63 が第 1 群、64-127 が第 2 群
	static constexpr int CHIP_SLOTS = 64;

	// 声の束（128 ビット）。群ごとに 64 ビット
	struct slot_bits {
		u64 w[2] = { 0, 0 };
		void set(int i) { w[i / 64] |= u64(1) << (i % 64); }
		bool test(int i) const { return (w[i / 64] >> (i % 64)) & 1; }
		bool any() const { return w[0] || w[1]; }
		void merge(const slot_bits &other)
		{
			for (int group = 0; group < 2; group++)
				w[group] |= other.w[group];
		}
	};

	using poke_fn = std::function<void(int voice, int word, u16 value)>;
	using key_on_fn = std::function<void(int group, u64 mask)>;
	using peek_fn = std::function<bool(int)>;
	void set_poke(poke_fn f) { m_poke = std::move(f); }
	void set_key_on(key_on_fn f) { m_key_on = std::move(f); }
	void set_peg_peek(peek_fn f) { m_peg_reached = std::move(f); }      // 音程の包絡線が行き先に着いたか
	void set_slot_peek(peek_fn f) { m_sounding = std::move(f); }        // 声がまだ鳴っているか
	void set_slot_held(peek_fn f) { m_slot_kept = std::move(f); }       // 声がまだスロットを持っているか
	void set_level_peek(std::function<int(int)> f) { m_eg_level = std::move(f); }
	void set_state(synth_state *state) { m_state = state; }
	void set_rom(const u8 *rom)
	{
		m_rom = rom;
		if (rom) {
			nv::vib_part_targets(m_rom, nv::VIB_DEPTH_TAB, m_vib_target[0]);
			nv::vib_part_targets(m_rom, nv::VIB_DEPTH_TAB_GS, m_vib_target[1]);
		}
	}

	void reset()
	{
		for (auto &keys : m_key_pressure)
			keys.fill(0);
		m_slot.fill(voice());
		m_cc.fill(part_controls());
		clear_schedule();
	}

	// 音を全部止め、時計を 0 から数え直す（同じ入力にはいつでも同じ音を返す）
	void stop_all_sound()
	{
		for (int p = 0; p < PARTS; p++)
			all_off(p, true);
		m_slot.fill(voice());
		clear_schedule();
	}

	void reset_parts()
	{
		for (int p = 0; p < PARTS; p++) {
			all_off(p, true);
			m_cc[size_t(p)] = part_controls();
		}
		m_pend.clear();
		m_bend_due.fill(0);
		m_bend_next = NEVER;
	}

	// パートモード（08 pp 07）が 0 でなければドラム
	bool is_drum(int part) const { return part >= 0 && part < PARTS && setting(part, settings::PART_MODE) != 0; }

	// ---- 10 ms の格子（doc/voice-flow/voice.md）

	u32 eg_phase() const { return m_eg_phase; }

	// 格子の位相を 1/4 サンプルで受ける（2.5 ms の刻みは 110.25 サンプル）
	void force_eg_phase(u32 quarters)
	{
		m_eg_quarters = quarters % GRID_QUARTERS;
		m_eg_phase = u32(((m_eg_quarters + 2) / 4) % STEP);
		m_eg_have = true;
	}

	// いま書いた音のあいだに 2.5 ms の刻みが 2 つ以上通ったら、増えたぶん（格子を後ろへずらす数）
	int note_writes_lost_ticks()
	{
		const u64 grid = u64(m_eg_phase) * 4;
		const auto ticks_to = [grid](u64 sample) { return (4 * sample + GRID_QUARTERS - grid) / GROUP_QUARTERS; };
		const u64 from = m_burst_start / 64;
		const bool counted = from > WRITES_BLOCK_BEFORE;
		const u64 first = counted ? from - WRITES_BLOCK_BEFORE : 0;
		const u64 last = counted ? m_busy / 64 + WRITES_BLOCK_AFTER : 0;
		const u64 passed = ticks_to(last) - ticks_to(first);
		const int lost = int(passed > 1 ? passed - 1 : 0) - m_burst_lost_ticks;
		if (lost <= 0)
			return 0;
		m_burst_lost_ticks += lost;
		return lost;
	}

	// 格子がずれた。鳴っている声のつぎの刻みと、まだ押していない鍵も同じだけ遅らせる
	void delay_voice_steps(u32 samples)
	{
		const u64 last_key = (m_busy + 32) / 64;
		for (pending_key &p : m_pend)
			if (p.at > last_key)
				p.at += samples;
		for (voice &s : m_slot) {
			if (!s.elem)
				continue;
			if (s.key_at > last_key)
				s.key_at += samples;
			s.fe.next += samples;
			s.pe.next += samples;
			s.gl.next += samples;
			if (s.vib.next != NEVER)
				s.vib.next += samples;
			if (s.sh.next != NEVER)
				s.sh.next += samples;
		}
	}

	// 1 つの MIDI の音を書き終えた。いま書いた声の最初の刻みを決める（書いている間は刻みの仕事が止まる）
	void settle_note_steps()
	{
		const u64 last_key = (m_busy + 32) / 64;
		m_steps_from = last_key + STEP_AFTER_LAST_KEY;
		if (m_eg_have) {
			const u64 near_last_key = last_key > STEP_BEFORE_LAST_KEY ? last_key - STEP_BEFORE_LAST_KEY : 0;
			for (int i = 0; i < SLOTS; i++) {
				voice &s = m_slot[size_t(i)];
				if (!m_burst_voices.test(i) || !s.elem)
					continue;
				const u64 from = s.key_at > last_key ? lagged(s.key_at) : std::max(lagged(s.started), near_last_key);
				const u64 first = slot_grid_after(from, i);
				s.pe.next = first;
				if (s.keeps_steps || !s.fe.next)
					continue;
				const s64 moved = s64(first + s.fe.skip) - s64(s.fe.next);
				s.fe.next = first + s.fe.skip;
				s.gl.next = u64(s64(s.gl.next) + moved);
				if (s.sh.next != NEVER)
					s.sh.next = u64(s64(s.sh.next) + moved);
				if (s.vib.next != NEVER)
					s.vib.next = s.fe.next + (off_vibrato_step(s.fe.next, i) ? STEP : 0);
			}
		}
		m_burst_voices = {};
	}

	void set_clock(u64 clock) { m_clock = clock; }

	// 鍵を押すのを早く読んでいる間（時計はその音の時刻を指す）
	void begin_read_ahead(u64 ahead)
	{
		m_read_ahead = ahead;
		m_clock += ahead;
	}
	void end_read_ahead()
	{
		m_clock -= m_read_ahead;
		m_read_ahead = 0;
	}

	// tick に次に仕事がある時刻。それまでは呼ばなくてよい
	u64 next_tick() const
	{
		u64 next = std::min(m_alt_kill_next, m_bend_next);
		for (const pending_key &p : m_pend)
			next = std::min(next, p.at);
		return m_traj ? std::min(next, m_traj_next) : next;
	}

	void tick(u64 clock)
	{
		m_clock = clock;
		press_due_keys(clock);
		finish_alt_cuts(clock);
		run_due_bends(clock);
		if (!m_traj || clock < m_traj_next)
			return;
		u64 next = NEVER;
		int live = 0;
		for (int i = 0; i < SLOTS; i++) {
			voice &s = m_slot[size_t(i)];
			// サンプル＆ホールドは、押していても離していても、声が空くまで回す（止めると乱数の列がずれる）
			if (follows(s, i, clock) && sample_hold_step(s, i, clock, next))
				live++;
			if (!s.on) {
				// 離しの最中も、声が鳴っている間は包絡線と LFO を動かす
				if (!follows(s, i, clock))
					continue;
				if (s.elem) {
					filter_steps(s, i, clock, false);
					if (s.fe.inc || s.lf.depth) {
						live++;
						next = std::min(next, s.fe.next);
					}
				}
				if (vibrato_moving(s)) {
					live++;
					vibrato_steps(s, i, clock, next);
				}
				continue;
			}
			live++;
			if (s.pe.stage < 3 && s.elem) {
				while (clock >= s.pe.next && clock >= m_steps_from) {
					if (m_peg_reached(i))
						pitch_env_next(s, i);
					s.pe.next += STEP;
					if (s.pe.stage >= 3)
						break;
				}
				if (s.pe.stage < 3 && s.pe.next < next)
					next = std::max(s.pe.next, m_steps_from);
			}
			if (s.elem) {
				filter_steps(s, i, clock, true);
				if (s.fe.next < next)
					next = std::max(s.fe.next, m_steps_from);
			}
			vibrato_steps(s, i, clock, next);
			if (s.gl.left && s.elem && s.wave)
				glide_steps(s, i, clock);
			if (s.gl.left && s.gl.next < next)
				next = s.gl.next;
		}
		m_traj = live > 0;
		m_traj_next = next;
	}

	// ---- 設定とつまみ

	// パフォーマンスの間、全部の声に足す減衰
	void set_global_attenuation(int att) { m_global_att = att; }
	// パフォーマンスのモードか（バリエーションへの送りが変わる）
	void set_performance_mode(bool on) { m_performance = on; }

	void refresh_part(int part) { apply_cc(part); }

	// パートの値（08 pp nn）が変わった。押している音にも効くものを書き直す
	void set_part_param(int part, u8 addr, u8)
	{
		if (part < 0 || part >= PARTS)
			return;
		if (addr == settings::PART_VIBRATO_RATE)
			refresh_vibrato_rate(part);
		else if (addr == settings::PART_ATTACK)
			refresh_attack(part);
		if (assign_depth_address(addr))
			refresh_assign(part);
	}

	// MIDI のコントロールチェンジの番号
	static constexpr int CC_MODULATION = 0x01, CC_PORTAMENTO_TIME = 0x05, CC_DATA_ENTRY = 0x06, CC_VOLUME = 0x07, CC_PAN = 0x0a, CC_EXPRESSION = 0x0b;
	static constexpr int CC_DAMPER = 0x40, CC_PORTAMENTO_SWITCH = 0x41, CC_SOSTENUTO = 0x42, CC_SOFT = 0x43, CC_RESONANCE = 0x47, CC_RELEASE = 0x48;
	static constexpr int CC_ATTACK = 0x49, CC_BRIGHTNESS = 0x4a, CC_DECAY = 0x4b, CC_PORTAMENTO_FROM = 0x54, CC_REVERB = 0x5b, CC_CHORUS = 0x5d;
	static constexpr int CC_VARIATION = 0x5e, CC_NRPN_LSB = 0x62, CC_NRPN_MSB = 0x63, CC_RPN_LSB = 0x64, CC_RPN_MSB = 0x65, CC_ALL_SOUND_OFF = 0x78;
	static constexpr int CC_RESET_CONTROLLERS = 0x79, CC_ALL_NOTES_OFF = 0x7b, CC_OMNI_OFF = 0x7c, CC_OMNI_ON = 0x7d, CC_MONO = 0x7e, CC_POLY = 0x7f;

	// 値は設定（エンジンが書く）か part_controls に置く。鳴っている音を書き直したら true
	bool control(int part, int cc, int value)
	{
		if (part < 0 || part >= PARTS)
			return false;
		part_controls &c = m_cc[size_t(part)];
		switch (cc) {
		case CC_VOLUME: case CC_EXPRESSION: case CC_PAN:
		case CC_DECAY: case CC_RELEASE:
		case CC_REVERB: case CC_CHORUS: case CC_BRIGHTNESS: case CC_RESONANCE:
			break;
		case CC_ATTACK:
			refresh_attack(part);
			break;
		case CC_MODULATION:
			refresh_assigned(part);
			break;
		// CC124-127 はどれも鍵を離す。モノ・ポリの切り替えは最速で切る
		case CC_MONO:
		case CC_POLY:
			c.mono = cc == CC_MONO;
			all_off(part, true);
			return true;
		case CC_PORTAMENTO_TIME:
			c.porta_time = value;
			return true;
		case CC_PORTAMENTO_SWITCH:
			c.porta_on = value >= 64;
			return true;
		case CC_PORTAMENTO_FROM:
			c.porta_from = value & 0x7f;
			return true;
		case CC_DAMPER: {
			const bool was_down = c.damper;
			c.damper = value >= 64;
			if (!c.damper)
				release_held(part);
			else if (!was_down)
				damper_catch(part);
			return true;
		}
		case CC_SOSTENUTO:
			c.sostenuto = value >= 64;
			if (c.sostenuto) {
				for (voice &s : m_slot)
					if (s.on && s.part == part)
						s.sost = true;
			} else {
				release_sost(part);
			}
			return true;
		// 音量・パン・送りは戻さない
		case CC_RESET_CONTROLLERS:
			c.bend = nv::BEND_CENTER;
			c.damper = c.sostenuto = c.porta_on = false;
			c.porta_from = -1;
			release_held(part);
			release_sost(part);
			apply_bend(part);
			apply_cc(part);
			return false;
		// ソフトペダルはこのあと押す音のフィルタの深さだけ
		case CC_SOFT:
			c.soft = value >= 64;
			return false;
		case CC_ALL_SOUND_OFF:
			all_off(part, true);
			return false;
		case CC_ALL_NOTES_OFF: case CC_OMNI_OFF: case CC_OMNI_ON:
			all_off(part);
			return false;
		// RPN・NRPN はエンジンが設定へ書く
		case CC_NRPN_MSB: case CC_NRPN_LSB: case CC_RPN_MSB: case CC_RPN_LSB: case CC_DATA_ENTRY: case CC_VARIATION:
			return false;
		default:
			assignable(part, cc, value);   // AC1・AC2 に割り当てた CC かもしれない
			return false;
		}
		apply_cc(part);
		return true;
	}

	// ベンド。音程は 10 ms の格子に乗せ、ほかの割り当てはその場で
	void bend(int part, int value14)
	{
		if (part < 0 || part >= PARTS)
			return;
		m_cc[size_t(part)].bend = value14;
		if (!bend_assign_plain(part)) {
			refresh_lfo_depth(part);
			refresh_assign_amp(part);
			refresh_assign_amod(part);
			refresh_pmod(part);
		}
		if (!m_eg_have) {
			apply_bend(part);
			return;
		}
		const u64 due = grid_after(m_clock, m_eg_phase);
		m_bend_due[size_t(part)] = due;
		m_bend_next = std::min(m_bend_next, due);
	}

	void poly_at(int part, int note, int value)
	{
		if (part < 0 || part >= PARTS || note < 0 || note > 127)
			return;
		m_key_pressure[size_t(part)][size_t(note)] = u8(value & 0x7f);
		refresh_assigned(part);
	}

	void chan_press(int part, int value)
	{
		if (part < 0 || part >= PARTS)
			return;
		m_cc[size_t(part)].pressure = value & 0x7f;
		refresh_assigned(part);
	}

	// パートごとの液晶のメーター: 押している音と、離して 1/4 秒までの音の強さ × パートの大きさ
	void fill_meter(u8 *dst, int n) const
	{
		std::fill(dst, dst + n, u8(0));
		if (!m_rom)
			return;
		for (const voice &s : m_slot) {
			if (s.part < 0 || s.part >= n || s.vel <= 0)
				continue;
			if (s.on || (s.rel && m_clock - s.rel_at < METER_TAIL))
				dst[s.part] = std::max(dst[s.part], u8(meter_of(s.part, s.vel)));
		}
	}

	// ---- 押す・離す

	// 打が押しを受けるか（3n rr 0A。既定は受ける）
	bool drum_rcv_note_on(int part, int note) const { return drum_setup_of(part, note, settings::drum_param::receive_note_on) != 0; }

	// 鍵がパートの範囲（08 pp 0F・10）の中か。下限 > 上限なら外側が鳴る
	bool note_in_range(int part, int note) const
	{
		if (part < 0 || part >= PARTS)
			return true;
		const int low = setting(part, settings::PART_NOTE_LOW), high = setting(part, settings::PART_NOTE_HIGH);
		return low <= high ? low <= note && note <= high : note <= high || note >= low;
	}

	bool note_on(int part, int note, int vel)
	{
		return is_drum(part) ? drum_on(part, note, vel) : melodic_on(part, note, vel, record_of(part), -1);
	}

	// 1 回のノートオフは、その鍵のいちばん古い 1 回ぶんだけ離す。all なら全部
	bool note_off(int part, int note, bool all = false)
	{
		const auto pressed = [&](const voice &s) { return s.on && s.part == part && s.keynote == note; };
		u32 oldest = 0;
		if (!all) {
			for (const voice &s : m_slot)
				if (pressed(s) && (!oldest || s.inst < oldest))
					oldest = s.inst;
			if (!oldest)
				return false;
		}
		bool any = false;
		for (int i = 0; i < SLOTS; i++) {
			voice &s = m_slot[size_t(i)];
			if (!pressed(s) || (!all && s.inst != oldest))
				continue;
			any = true;
			if (s.keyed)
				release_slot(i);
			else
				s.off_wait = true;      // 鍵を押してから離す
		}
		return any;
	}

private:
	static constexpr u64 NEVER = ~u64(0);
	static constexpr u64 STEP = 441;                                   // 10 ms
	static constexpr u64 GRID_QUARTERS = 4 * STEP, GROUP_QUARTERS = STEP;   // 1/4 サンプルで数えた格子と 2.5 ms
	static constexpr s64 EG_LAG = -3;                                  // 書いた時刻から刻みを数え始めるまで
	static constexpr int SLOTS_PER_GROUP = 32;                         // 10 ms の仕事は 32 声ずつ 2.5 ms おきに回る
	static constexpr u64 WRITES_BLOCK_BEFORE = 11, WRITES_BLOCK_AFTER = 9;
	static constexpr u64 STEP_BEFORE_LAST_KEY = 60, STEP_AFTER_LAST_KEY = 5;
	static constexpr u64 REL_FOLLOW = 44100 * 8;                       // 離した音を追う長さの上限
	static constexpr u64 METER_TAIL = 44100 / 4;
	static constexpr u64 ALT_KILL_DELAY = 1010;                        // オルタネートの止めを刺すまで（23 ms）
	static constexpr u16 SINGLE_CUT_RATE = 0xd900, DRUM_OFF_RATE = 0xcf00;
	// 書き込みの手間（1/64 サンプル）: 第 1 群の要素 1 つ 30 サンプル（語 34 本）、第 2 群 6.5 サンプル、続けて次のパート 2 サンプル
	static constexpr u64 ELEM_COST64 = 30 * 64, WORD_COST64 = ELEM_COST64 / 34, SECOND_CHIP_ELEM_COST64 = 6 * 64 + 32, NEXT_PART_GAP64 = 2 * 64;
	static constexpr s64 DRUM_KEY_LEAD = -2, SFX_KEY_DELAY = 4;
	// レガート
	static constexpr int LEGATO_SOURCES = 8, LEGATO_LEVEL_UNIT = 64, LEGATO_LEVEL_FREE = 15, LEGATO_LEVEL_GONE = 128;
	static constexpr int LEGATO_GONE_SLOW = 54, LEGATO_GONE_FAST = 182, LEGATO_SLOW_RATE_GAP = 3, LEGATO_GOAL_FADING = 0xfe, LEGATO_GOAL_NEW = 0xfc;
	static constexpr int LEGATO_SILENT = 16383;
	static constexpr u16 LEGATO_ATTACK = 0x3a7e, LEGATO_DECAY_SKIP = 0x7800;
	// 割り当ての番地（08 pp）。どのつまみも行き先が 音程・切る高さ・音量・LFO の音程・フィルタ・音量 の順に 6 つ
	static constexpr u32 ASSIGN_WHEEL = 0x1d, ASSIGN_BEND = 0x23, ASSIGN_PRESSURE = 0x4d, ASSIGN_KEY_PRESSURE = 0x53;
	static constexpr u32 ASSIGN_AC1_CC = 0x59, ASSIGN_AC1 = 0x5a, ASSIGN_AC2_CC = 0x60, ASSIGN_AC2 = 0x61;
	static constexpr u32 TO_PITCH = 0, TO_CUTOFF = 1, TO_LEVEL = 2, TO_LFO_PITCH = 3, TO_LFO_FILTER = 4, TO_LFO_LEVEL = 5;
	static constexpr u16 ROUTE_TO[5] = { 0x4000, 0x1000, 0x0001, 0x0002, 0x0004 };   // バリエーション、インサーション 1-4 の入口

	// フィルタの包絡線
	struct filter_env {
		int acc = 0, target = 0, inc = 0, stage = 0, rate_adj = 0;
		int vel = 100, depth_vel = 100;     // 共振に使う強さ、深さだけに使う強さ（ソフトペダルで下がる）
		u64 next = 0;
		u32 skip = 0;                       // 押した時にもう段 0 の行き先なら、最初の 1 目を飛ばす
	};
	// 音程の包絡線
	struct pitch_env {
		int stage = 3, vel = 100;
		u64 next = 0;
		u16 target = nv::NO_PITCH_TARGET;   // 鍵を押した直後に書く段 0 の行き先
	};
	// 遅れて掛かるビブラート（20 ms ごと）。音色のせり上がりと Vib Depth のぶん
	struct vib_ramp {
		int count = 0, goal = 0, step = 1, delay = 0;
		int part_count = 0, part_step = 5, part_depth = 64;
		bool part_active = false;
		u64 next = NEVER;
		u16 lfo_high = 0;                   // LFO の語の上位（型と速さ）
		int amp = 0;
		bool amp_pending = false;           // 遅れが明けたら音量の揺れを書く
	};
	// フィルタ側の LFO（10 ms ごと）
	struct filter_lfo {
		u32 phase = 0;
		u16 step = 0;
		int depth = 0, full = 0, cut = 0;
		bool triangle = true, running = false;
	};
	struct sample_hold {
		u64 next = NEVER;
		int left = 0, offset = 0;
	};
	struct glide {
		s32 left = 0, step = 0;             // 残り（セント × 256）と 10 ms の歩幅
		u64 next = 0;
	};

	// 声 1 つ
	struct voice {
		bool on = false;
		bool keyed = false, off_wait = false;   // 鍵を押したか。押す前に届いた離し
		bool held = false, sost = false, caught = false;   // ダンパー・ソステヌートで待たせている。ダンパーが離しの最中に拾った
		bool rel = false;                      // 離しの最中
		bool hard = false;                     // 最速で切った
		bool single_cut = false;               // シングル・モノ・オルタネートで切った
		bool keeps_steps = false;              // レガートで前の音の刻みを受け継いだ
		bool sfx = false;                      // SFX の打（旋律の道で組むが、離しはドラムの決まり）
		bool pitch_dirty = false;              // 割り当ての音程を次の刻みで書き直す
		int part = -1, note = -1, keynote = -1, key_shift = 0;   // note は鳴らす鍵、keynote は MIDI の鍵
		int att = 0, vel = 0, rnd_pan = -1;
		int level = 0, rest_att = 0, legato_att = 0;   // 音量の目盛り、目盛りに乗らない減衰、レガートで引き継いだ減衰
		u8 attack_low = 0;
		u16 reverb_base = 0, chorus_base = 0, lfo = 0, cut = 0;
		u32 inst = 0;                          // 何回目の押しか
		u64 started = 0, key_at = 0, rel_at = 0, alt_kill = 0, age = 0;
		const u8 *elem = nullptr, *wave = nullptr;
		std::array<u8, nv::ELEM_BYTES> sfx_elem{};
		filter_env fe;
		pitch_env pe;
		vib_ramp vib;
		filter_lfo lf;
		sample_hold sh;
		glide gl;
	};

	// 設定に置かないパートのつまみ
	struct part_controls {
		int porta_time = 0, porta_from = -1, last_key = -1;
		bool porta_on = false;
		int bend = nv::BEND_CENTER;
		bool mono = false, damper = false, sostenuto = false, soft = false;
		int pressure = 0, ac1 = 0, ac2 = 0;
	};

	struct legato_source { const u8 *elem; int level; u16 cut; filter_env fe; };
	struct pending_key { slot_bits mask; u64 at; };

	// ---- 設定を読む

	int setting(int part, u32 at) const { return m_state->parts[size_t(part)][at]; }
	const part_state &part_of(int part) const { return m_state->parts[size_t(part)]; }
	bool gs_mode() const { return m_state->voice_mode == 0; }
	int gs_program(int part) const { return gs_mode() ? setting(part, settings::PART_PROGRAM) : nv::XG_PROGRAM; }
	int part_vol(int part) const { return setting(part, settings::PART_VOLUME); }
	int part_expr(int part) const { return part_of(part).expression; }
	int part_pan(int part) const { return setting(part, settings::PART_PAN); }
	int part_atk(int part) const { return setting(part, settings::PART_ATTACK); }
	int part_dec(int part) const { return setting(part, settings::PART_DECAY); }
	int part_rel(int part) const { return setting(part, settings::PART_RELEASE); }
	int part_bri(int part) const { return setting(part, settings::PART_CUTOFF); }
	int part_res(int part) const { return setting(part, settings::PART_RESONANCE); }
	int part_hpf(int part) const { return part_of(part).highpass; }
	int bend_range(int part) const { return std::clamp(setting(part, settings::PART_BEND_RANGE) - 64, -24, 24); }

	u32 record_of(int part) const
	{
		const u32 rec = part_of(part).voice_record;
		return rec >= rom_position::VOICES && rec + 16 <= rom_position::VOICES_END ? rec : 0;
	}

	// パートの大きさ: 設定の大きさ（音量・エクスプレッション・マスター音量・インサーションの有無を畳んだもの）。つまみの大きさが 0 なら 0
	int part_gain(int part) const
	{
		const int knobs = (nv::vol_gain(part_vol(part), part_expr(part)) * (m_state->system[settings::SYS_VOLUME] + 1)) >> 7;
		return knobs > 0 ? std::min(int(part_of(part).gain), 128) : 0;
	}

	int part_vel(int part, int vel) const
	{
		return nv::vel_sense(vel, setting(part, settings::PART_VELOCITY_DEPTH), setting(part, settings::PART_VELOCITY_OFFSET));
	}

	// 鍵のずらし: ノートシフト、マスター移調、RPN 2
	int part_shift(int part) const
	{
		return setting(part, settings::PART_NOTE_SHIFT) - 64 + m_state->system[settings::SYS_TRANSPOSE] - 64 + part_of(part).coarse;
	}

	int part_detune_cents(int part) const { return nv::detune_cents(setting(part, settings::PART_DETUNE), setting(part, settings::PART_DETUNE_LOW)); }

	// RPN 1（8192 で 100 セント）、マスターチューン（0x400 が 0、0.1 セントきざみ）、デチューン
	int part_fine_cents(int part) const
	{
		const auto &sys = m_state->system;
		const int tune = ((sys[1] & 0xf) << 8 | (sys[2] & 0xf) << 4 | (sys[3] & 0xf)) - 0x400;
		return part_of(part).fine * 100 / 8192 + tune / 10 + part_detune_cents(part);
	}

	// スケールチューニング（08 pp 41-4C）
	int part_scale_cents(int part, int note) const { return setting(part, settings::PART_SCALE + u32(((note % 12) + 12) % 12)) - 64; }

	int drum_shift_cents(int part) const { return 100 * (setting(part, settings::PART_NOTE_SHIFT) - 64 + part_of(part).coarse) + part_detune_cents(part); }

	bool key_assign_single(int part) const { return setting(part, settings::PART_SAME_NOTE) == 0; }

	// ---- ドラムセットアップ

	const u8 *drum_rec_of(int part, int note) const { return nv::drum_record(m_rom, part_of(part).kit, note); }

	static bool in_drum_setup(int note) { return note >= settings::DRUM_SETUP_NOTE0 && note < settings::DRUM_SETUP_NOTE0 + int(settings::DRUM_SETUP_NOTES); }

	// パートモード 2-5 がドラムセットアップの組 0-3
	int drum_set_of(int part) const
	{
		const int mode = setting(part, settings::PART_MODE);
		return mode >= 2 && mode - 2 < settings::DRUM_SETUP_SETS ? mode - 2 : -1;
	}

	// 打の項目（番号 0-15）。組を持たないパートはキットの既定、鍵 13-91 の外は -1
	int drum_setup_of(int part, int note, int index) const
	{
		if (!in_drum_setup(note))
			return -1;
		const int set = drum_set_of(part);
		return set < 0 ? nv::drum_setup_kit_default(m_rom, drum_rec_of(part, note), index) : int(m_state->drum_setup(set, note, index));
	}

	// XG の番号（3n rr pp の pp）で引く打の項目。表の外は既定
	int drum_live(int part, int note, int address) const
	{
		const int index = settings::drum_setup_index(address);
		if (index < 0 || note < 0 || note > 127)
			return 64;
		const int set = drum_set_of(part);
		if (set < 0)
			return nv::drum_setup_kit_default(m_rom, drum_rec_of(part, note), index);
		return in_drum_setup(note) ? int(m_state->drum_setup(set, note, index)) : settings::drum_setup_default(index);
	}

	bool drum_rcv_note_off(int part, int note) const { return drum_setup_of(part, note, settings::drum_param::receive_note_off) > 0; }
	bool drum_pan_rnd(int part, int note) const { return drum_setup_of(part, note, settings::drum_param::pan) == 0; }
	int drum_alt_group(int part, int note) const { return std::max(drum_setup_of(part, note, settings::drum_param::alternate_group), 0); }
	// 打の HPF はパートの HPF と足し算
	int drum_hpf(int part, int note) const { return part_hpf(part) + drum_live(part, note, settings::drum_param::highpass) - 64; }

	void apply_part_eq(nv::element_words &w, int part) const
	{
		nv::eq_set(m_rom, w, setting(part, settings::PART_EQ_BASS), setting(part, settings::PART_EQ_TREBLE),
		           setting(part, settings::PART_EQ_BASS_FREQUENCY), setting(part, settings::PART_EQ_TREBLE_FREQUENCY));
	}
	void apply_drum_eq(nv::element_words &w, int part, int note) const
	{
		using namespace settings::drum_param;
		nv::eq_set(m_rom, w, drum_live(part, note, eq_low_gain), drum_live(part, note, eq_high_gain), drum_live(part, note, eq_low_freq), drum_live(part, note, eq_high_freq));
	}

	// SFX の打: 粗調で鍵を動かし（TG300B は打の記録が鍵を持つ）、パンは打のパン、音量は打の音量を掛ける
	int sfx_pitch_note(int part, int note, int pnote) const
	{
		const u8 *hit = gs_mode() ? nv::drum_record(m_rom, part_of(part).kit, note) : nullptr;
		const int coarse = drum_setup_of(part, note, settings::drum_param::coarse);
		return std::clamp((hit ? int(hit[nv::drum_at::sfx_pitch_key]) : pnote) + (coarse < 0 ? 0 : coarse - 64), 0, 127);
	}
	int sfx_pan(int part, int note) const
	{
		const int pan = drum_setup_of(part, note, settings::drum_param::pan);
		return pan > 0 ? pan : 64;
	}
	int sfx_level(int part, int note, int level) const
	{
		return in_drum_setup(note) ? (level * (drum_live(part, note, settings::drum_param::level) + 1)) >> 7 : level;
	}

	// ---- 割り当て（08 pp 1D-66）

	static bool assign_depth_address(u32 at)
	{
		for (u32 block : { ASSIGN_WHEEL, ASSIGN_BEND, ASSIGN_PRESSURE, ASSIGN_KEY_PRESSURE, ASSIGN_AC1, ASSIGN_AC2 })
			if (at >= block && at < block + 6)
				return true;
		return false;
	}

	// ホイール（wheel の値）・チャンネルのアフタータッチ・AC1・AC2・キーのアフタータッチ（鍵 36-97）のぶんを足す。
	// term(深さのバイト, つまみの値)。ベンドは行き先ごとに形が違うので呼ぶ側で
	template <class Term>
	int sum_assigned(int part, int note, u32 target, int wheel, Term term) const
	{
		const part_controls &c = m_cc[size_t(part)];
		const std::pair<u32, int> sources[4] = { { ASSIGN_WHEEL, wheel }, { ASSIGN_PRESSURE, c.pressure }, { ASSIGN_AC1, c.ac1 }, { ASSIGN_AC2, c.ac2 } };
		int sum = 0;
		for (const auto &[block, value] : sources)
			sum += term(setting(part, block + target), value);
		if (note >= 36 && note < 98)
			sum += term(setting(part, ASSIGN_KEY_PRESSURE + target), int(m_key_pressure[size_t(part)][size_t(note)]));
		return sum;
	}
	int bend_depth(int part, u32 target) const { return setting(part, ASSIGN_BEND + target); }
	int wheel_of(int part) const { return part_of(part).modulation; }
	// ベンドの LFO 系の割り当てに渡す値: 中央からの差の絶対値を 256 で割る（0 の側へ丸める）
	int bend_lfo_amount(int part) const { return std::abs(nv::div256(m_cc[size_t(part)].bend - nv::BEND_CENTER)); }

	// 音量の目盛りへ足すぶん
	int assign_amp(int part, int note) const
	{
		int sum = sum_assigned(part, note, TO_LEVEL, wheel_of(part), [this](int d, int v) { return nv::amp_assign(m_rom, d, v); });
		if (const int b = (m_cc[size_t(part)].bend - nv::BEND_CENTER) >> 6) {
			const int q = nv::amp_assign(m_rom, bend_depth(part, TO_LEVEL), std::abs(b));
			sum += b < 0 ? -q : q;
		}
		return sum;
	}

	// 切る高さへ足すぶん
	int assign_cut(int part, int note) const
	{
		int sum = sum_assigned(part, note, TO_CUTOFF, wheel_of(part), [](int d, int v) { return d == 64 || !v ? 0 : ((d - 64) * v) >> 2; });
		const int depth = bend_depth(part, TO_CUTOFF);
		const int b = m_cc[size_t(part)].bend - nv::BEND_CENTER;
		if (depth != 64 && b)
			sum += ((depth - 64) * b) >> 8;
		return sum;
	}

	// 音程へ足すセント（ベンドはベンドの幅で別に足す）
	int assign_cents(int part, int note) const
	{
		return sum_assigned(part, note, TO_PITCH, wheel_of(part), [](int d, int v) {
			return d == 64 || !v ? 0 : int(s16(u16((u32(v) * u32(d - 64) * 0xc947u) >> 16)));
		});
	}

	// LFO の音程の深さへ足すぶん。wheel と bend を替えて「つまみに触れていないとき」も出す
	int assign_pmod(int part, int note, int wheel, int bend) const
	{
		int sum = sum_assigned(part, note, TO_LFO_PITCH, std::max(wheel, 0), [](int d, int v) { return d && v ? d * v / 128 : 0; });
		if (const int depth = bend_depth(part, TO_LFO_PITCH)) {
			const int amount = ((bend < 0 ? bend + 63 : bend) >> 6) - 128;
			if (amount)
				sum += std::abs(amount) * depth / 128;
		}
		return sum;
	}

	// LFO の音量の深さへ足すぶん
	int assign_amod(int part, int note) const
	{
		int sum = sum_assigned(part, note, TO_LFO_LEVEL, wheel_of(part), [](int d, int v) { return d && v ? d * v / 1024 : 0; });
		if (const int depth = nv::as_s8(bend_depth(part, TO_LFO_LEVEL)))
			sum += depth * bend_lfo_amount(part) / 256;
		return sum;
	}

	// フィルタ側の LFO の深さへ足すぶん（深さは符号付き）
	int assign_lfo_filter(int part, int note) const
	{
		int sum = sum_assigned(part, note, TO_LFO_FILTER, wheel_of(part), [](int d, int v) { return nv::as_s8(d) && v ? nv::as_s8(d) * v / 1024 : 0; });
		if (const int depth = nv::as_s8(bend_depth(part, TO_LFO_FILTER)))
			sum += depth * bend_lfo_amount(part) / 256;
		return sum;
	}

	// ベンドの音程以外の割り当てが全部素のままか
	bool bend_assign_plain(int part) const
	{
		return bend_depth(part, TO_CUTOFF) == 64 && bend_depth(part, TO_LEVEL) == 64 && !bend_depth(part, TO_LFO_PITCH) &&
		       !bend_depth(part, TO_LFO_FILTER) && !bend_depth(part, TO_LFO_LEVEL);
	}

	// AC1・AC2（08 pp 59・60 の CC）の値を覚える
	void assignable(int part, int cc, int value)
	{
		part_controls &c = m_cc[size_t(part)];
		if (cc == setting(part, ASSIGN_AC1_CC)) {
			c.ac1 = value & 0x7f;
			refresh_assigned(part);
		}
		if (cc == setting(part, ASSIGN_AC2_CC)) {
			c.ac2 = value & 0x7f;
			refresh_assigned(part);
		}
	}

	// ---- 鳴っている音を書き直す

	// 離した音を追ってよいか: 押しているか、離して REL_FOLLOW までで、声がまだスロットを持ち、鳴っている
	bool follows(const voice &s, int i, u64 now) const
	{
		if (s.on)
			return true;
		return s.rel && now - s.rel_at <= REL_FOLLOW && m_slot_kept(i) && m_sounding(i);
	}
	bool follows(const voice &s, int i) const { return follows(s, i, m_clock); }

	template <class F>
	void for_part(int part, F f)
	{
		for (int i = 0; i < SLOTS; i++)
			if (m_slot[size_t(i)].part == part)
				f(m_slot[size_t(i)], i);
	}

	// 音量・パン・送り・LFO・切る高さ・共振
	void apply_cc(int part)
	{
		const bool routed = ins_target(part) >= 0;
		for_part(part, [&](voice &s, int i) {
			if (!s.on) {
				if (s.elem && follows(s, i))
					m_poke(i, word::release, release_of(s, part, s.keynote));
				return;
			}
			m_poke(i, word::release, u16(note_att(s, part)));
			m_poke(i, word::pan_mix, routed ? u16(0) : s.rnd_pan >= 0 ? nv::pan_rnd_word(m_rom, s.rnd_pan) : exact_pan(s, part));
			if (s.lfo)
				m_poke(i, word::lfo, lfo_word(s.lfo, part, s.keynote));
			m_poke(i, word::reverb_send, exact_send(s, part, false, s.reverb_base));
			const u16 chorus = exact_send(s, part, true, s.chorus_base);
			m_poke(i, word::chorus_send, routed ? u16((chorus & 0xff00) | nv::ROUTED_CHORUS_LOW) : chorus);
			if (s.cut)
				m_poke(i, word::lowpass_cut, cut_with_cc(s, s.cut));
			if (s.elem)
				m_poke(i, word::resonance, u16(nv::reso_level(s.elem, s.fe.vel, part_res(part)) << 11));
		});
	}

	void refresh_attack(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (!s.on || !s.elem)
				return;
			m_poke(i, word::attack, u16((nv::attack_word(m_rom, s.elem, part_atk(part)) & 0xff00) | s.attack_low));
			if (s.fe.stage == 0 && s.fe.inc)
				filter_attack_inc(s);
		});
	}

	// ビブラートの速さは押している音にも効く（フィルタ側の LFO の歩幅も）
	void refresh_vibrato_rate(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (!s.on || !s.elem)
				return;
			const int rate = nv::vib_rate(s.elem[nv::elem_at::lfo_rate] & 0x3f, setting(part, settings::PART_VIBRATO_RATE), m_rom, gs_program(part));
			s.vib.lfo_high = u16(((s.elem[nv::elem_at::lfo_wave] ? nv::LFO_TRIANGLE_FLAG : 0) | rate) << 8);
			s.lfo = u16(s.vib.lfo_high | (s.lfo & 0xff));
			if (s.lf.step)
				s.lf.step = nv::lfo_step(m_rom, rate);
			m_poke(i, word::lfo, lfo_word(s.lfo, part, s.keynote));
		});
	}

	void refresh_assign(int part)
	{
		refresh_assigned(part);
		refresh_pmod(part);
	}

	// つまみの値が動いた: フィルタ側の LFO の深さ、音程、音量、音量の揺れ
	void refresh_assigned(int part)
	{
		refresh_lfo_depth(part);
		refresh_assign_pitch(part);
		refresh_assign_amp(part);
		refresh_assign_amod(part);
	}

	void refresh_lfo_depth(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (!s.elem || !s.lf.step || !follows(s, i))
				return;
			s.lf.full = nv::lfo_fdepth(m_rom, s.elem, assign_lfo_filter(part, s.note));
			if (s.lf.running)
				s.lf.depth = s.lf.full;
		});
	}

	// 音程は次の 10 ms の刻みで書く
	void refresh_assign_pitch(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (!s.elem || !s.wave || !follows(s, i))
				return;
			s.pitch_dirty = true;
			m_traj = true;
			m_traj_next = 0;
		});
	}

	void refresh_assign_amp(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (!s.elem)
				return;
			if (s.on)
				m_poke(i, word::release, u16(note_att(s, part)));
			else if (follows(s, i))
				m_poke(i, word::release, release_of(s, part, s.keynote));
		});
	}

	void refresh_assign_amod(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (s.elem && follows(s, i))
				m_poke(i, word::amplitude_lfo, u16(nv::MOVING_LEVEL_LFO | nv::amod_word(assign_amod(part, s.keynote), s.lf.running ? s.vib.amp / 2 : 0)));
		});
	}

	void refresh_pmod(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (s.lfo && follows(s, i))
				m_poke(i, word::lfo, lfo_word(s.lfo, part, s.keynote));
		});
	}

	void apply_bend(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (s.elem && s.wave && follows(s, i))
				m_poke(i, word::pitch, pitch_of(s));
		});
	}

	// ---- 語の値

	// 音程の語（押したときの build_note と同じ足し算。サンプル＆ホールドとポルタメントの残りも）
	u16 pitch_of(const voice &s) const
	{
		const int extra = s.key_shift * 100 + nv::bend_cents(m_cc[size_t(s.part)].bend, bend_range(s.part)) + nv::elem_tune(s.elem) +
		                  part_fine_cents(s.part) + part_scale_cents(s.part, s.note) + nv::glide_cents(s.gl.left) +
		                  assign_cents(s.part, s.keynote) + s.sh.offset - 100 * nv::note_overflow(m_rom, s.elem, s.note, s.key_shift);
		return nv::pitch_word(nv::read_wave(s.wave), s.note - s.key_shift, nv::key_follow(m_rom, s.elem), extra, nv::key_pivot(s.elem));
	}

	// LFO の語: 音色の深さとつまみの深さの大きいほう。音色の深さがつまみに触れていないときの値と同じなら、つまみのほうだけ
	u16 lfo_word(u16 base, int part, int note) const
	{
		const bool xg = !gs_mode();
		const int untouched = nv::pmod_word(m_rom, assign_pmod(part, note, 0, nv::BEND_CENTER), xg);
		const int knobs = nv::pmod_word(m_rom, assign_pmod(part, note, wheel_of(part), m_cc[size_t(part)].bend), xg);
		int own = base & 0xff;
		if (untouched > 0 && own == untouched)
			own = 0;
		return u16((base & 0xff00) | std::max(own, knobs));
	}

	// 切る高さの語: 明るさのつまみ、フィルタ側の LFO と割り当て、共振による頭打ち
	u16 cut_with_cc(const voice &s, u16 base) const { return cut_plain(base, s.part, s.elem, s.fe.vel, s.lf.cut + assign_cut(s.part, s.keynote)); }
	u16 cut_plain(u16 base, int part, const u8 *elem, int vel, int add) const
	{
		int cut = base & 0xfff;
		if (part_bri(part) != 64)
			cut += nv::bright_shift(part_bri(part), gs_mode());
		cut = std::clamp(cut, 0, 0x7ff);
		if (add)
			cut = std::clamp(cut + add, 1, 0x7ff);
		return nv::cutoff_cap(u16((base & 0xf000) | cut), elem, vel, part_res(part));
	}

	// 減衰（release の下位）。いまのつまみで作り直す
	int note_att(const voice &s, int part) const
	{
		const int assigned = assign_amp(part, s.keynote);
		if (s.sfx && !s.level)
			return nv::SILENT_ATT;
		if (s.level > 0)
			return nv::clamp_att(nv::volume_att_from(m_rom, s.level, s.rest_att, part_gain(part), assigned) + m_global_att + s.legato_att);
		// ドラム: 押したときの減衰を、つまみの大きさの差だけ動かす
		return nv::clamp_att(s.att + nv::gain_att(m_rom, nv::vol_gain(part_vol(part), part_expr(part))) - nv::gain_att(m_rom, nv::VOL_GAIN_DEF));
	}

	u16 release_of(const voice &s, int part, int note) const
	{
		const u16 v = nv::release_word(m_rom, s.elem, note, note_att(s, part), part_rel(part), gs_program(part));
		if (s.hard)
			return u16(nv::HARD_CUT_RATE | (v & 0xff));
		return s.single_cut ? u16(SINGLE_CUT_RATE | (v & 0xff)) : v;
	}

	// パートが挿さっている効果: 1-4 がインサーション、0 がインサーション接続のバリエーション、-1 は無し
	int ins_target(int part) const
	{
		for (int n = 0; n < 4; n++)
			if (m_state->insertion[size_t(n)][settings::XG_INSERTION_PART] == part)
				return n + 1;
		const auto &fx = m_state->effect;
		return fx[settings::XG_VARIATION_CONNECTION] == 0 && fx[settings::XG_VARIATION_PART] == part ? 0 : -1;
	}
	bool variation_is_system() const { return m_state->effect[settings::XG_VARIATION_CONNECTION] == 1; }

	// 効果へ挿すパートの声: パンは音色（打）自身のぶんだけ、出口 3 つはその効果の入口
	void ins_mixer(nv::element_words &w, int pan_pos, int target) const
	{
		w.set(word::pan_mix, nv::ins_pan_word(m_rom, pan_pos));
		w.set(word::chorus_send, u16((w.v[word::chorus_send] & 0xff00) | nv::ROUTED_CHORUS_LOW));
		const u16 route = ROUTE_TO[target >= 0 && target <= 4 ? target : 0];
		for (int out : { word::route_first, word::route_second, word::route_third })
			w.set(out, route);
	}

	u16 exact_pan(const voice &s, int part) const
	{
		const int pan = part_pan(part);
		if (s.elem)
			return nv::voice_pan_word(m_rom, s.elem, s.note, s.sfx ? sfx_pan(part, s.keynote) : 64, pan);
		const int own = drum_setup_of(part, s.keynote, settings::drum_param::pan);
		return nv::drum_pan_word(m_rom, own < 0 ? 64 : own, pan);
	}

	// リバーブ（reverb_send の下位）とコーラス（chorus_send の上位）の送り。もう片方のバイトは base から
	u16 exact_send(const voice &s, int part, bool chorus, u16 base) const
	{
		const int amount = setting(part, chorus ? settings::PART_CHORUS : settings::PART_REVERB);
		const int key_send = drum_setup_of(part, s.keynote, chorus ? settings::drum_param::chorus : settings::drum_param::reverb);
		int extra = 127, pan;
		if (s.elem && !s.sfx) {
			pan = nv::voice_pan_pos(m_rom, s.elem, s.note);
		} else {
			extra = key_send < 0 ? 127 : key_send;
			if (s.elem) {
				pan = nv::voice_pan_pos(m_rom, s.elem, s.note, sfx_pan(part, s.keynote));
			} else {
				const int own = drum_setup_of(part, s.keynote, settings::drum_param::pan);
				pan = own < 0 ? 64 : own;
			}
		}
		const int v = nv::send_level_att(m_rom, amount, extra, s.rnd_pan >= 0 ? 0 : pan);
		return chorus ? u16(v << 8 | variation_send(s, part, base)) : u16(dry_att(part, base) << 8 | v);
	}

	// 乾いた音（reverb_send の上位）。バリエーションがシステム接続のときだけ Dry Level（08 pp 11）を足す
	int dry_att(int part, u16 base) const
	{
		const int full = base >> 8;
		return variation_is_system() ? std::min(full + nv::send_att(m_rom, setting(part, settings::PART_DRY)), 255) : full;
	}

	// バリエーションへの送り（chorus_send の下位）。システム接続のときだけ組む。
	// XG の旋律にはパンの目減りが掛からない（パフォーマンスでは掛かり、Rnd は位置 0）
	int variation_send(const voice &s, int part, u16 base) const
	{
		if (!variation_is_system())
			return base & 0xff;
		const int amount = setting(part, settings::PART_VARIATION);
		if (s.elem && !s.sfx) {
			const int pan = !m_performance ? 64 : s.rnd_pan >= 0 ? 0 : nv::voice_pan_pos(m_rom, s.elem, s.note);
			return nv::send_level_att(m_rom, amount, 127, pan);
		}
		const int key_send = drum_setup_of(part, s.keynote, settings::drum_param::variation);
		return std::min(16 + nv::send_att(m_rom, (amount * (key_send < 0 ? 127 : key_send)) >> 7), 255);
	}

	int meter_of(int part, int vel) const
	{
		const int g = int(part_of(part).gain) - 1;
		return g > 0 ? std::min((vel * g) >> 7, 127) : 0;
	}

	// パンの Rnd などに使う乱数（線形合同、8 ビット）
	int rnd_next()
	{
		u8 &x = m_state->pan_random;
		x = u8(0xb3 * x + 0x11);
		return x;
	}

	// ---- フィルタの包絡線

	// 行き先へ向けて増分を張る（下りなら負。すぐ次の段の印はそのまま）
	void aim_filter(voice &s, int rate)
	{
		s.fe.inc = nv::fenv_inc(m_rom, rate);
		if (s.fe.acc > s.fe.target && s.fe.inc != nv::FENV_NEXT)
			s.fe.inc = -s.fe.inc;
	}

	// 段 1・2 へ進む（高さの変わらない段は飛ばす）。離しの段（9）からは進まない
	void filter_next_stage(voice &s)
	{
		filter_env &f = s.fe;
		const u8 *e = s.elem;
		if (!e) {
			f.inc = 0;
			return;
		}
		f.acc = f.target;
		if (f.stage >= 9) {
			f.inc = 0;
			return;
		}
		f.stage++;
		using namespace nv::elem_at;
		int rate = 0, level = -1;
		if (f.stage == 1) {
			if (e[filter_eg_attack_level] == e[filter_eg_first_level])
				f.stage = 2;
			else
				rate = e[filter_eg_first_rate] + f.rate_adj, level = e[filter_eg_first_level];
		}
		if (level < 0 && f.stage == 2) {
			// 段 2 の速さにだけ CC75 が効く
			if (e[filter_eg_first_level] == e[filter_eg_second_level])
				f.stage = 3;
			else
				rate = nv::fenv_rate_cc(m_rom, e[filter_eg_second_rate], part_dec(s.part)) + f.rate_adj, level = e[filter_eg_second_level];
		}
		if (level < 0) {
			f.inc = 0;
			return;
		}
		f.target = nv::fenv_target(m_rom, e, level, f.depth_vel);
		aim_filter(s, std::clamp(rate, 0, 63));
	}

	// 段 0 の増分。立ち上がりのつまみは押している間も効く
	void filter_attack_inc(voice &s)
	{
		const int atk = part_atk(s.part);
		if (nv::fenv_atk_instant(m_rom, s.elem, atk, s.keynote))
			s.fe.inc = nv::FENV_NEXT;
		else
			aim_filter(s, std::clamp(nv::fenv_atk_rate(m_rom, s.elem, atk) + s.fe.rate_adj, 0, 62));
	}

	void filter_start(voice &s, int slot, int vel)
	{
		if (!s.elem)
			return;
		filter_env &f = s.fe;
		f.vel = vel;
		f.depth_vel = nv::soft_vel(vel, m_cc[size_t(s.part)].soft);
		f.rate_adj = nv::fenv_key_adj(s.elem, s.keynote) + nv::fenv_vel_adj(s.elem, vel);
		f.target = nv::fenv_target(m_rom, s.elem, s.elem[nv::elem_at::filter_eg_attack_level], f.depth_vel);
		f.acc = nv::fenv_init(m_rom, s.elem, f.depth_vel, part_atk(s.part), s.keynote);
		f.inc = 0;
		f.stage = 0;
		const bool arrived = f.acc == f.target;
		if (arrived)
			filter_next_stage(s);
		else
			filter_attack_inc(s);
		f.skip = arrived ? u32(STEP) : 0;
		// 遅れて鳴る要素は、その要素を打ってから数える
		const u64 from = s.started + delayed_key_offset(s.elem);
		f.next = m_eg_have ? slot_grid_after(lagged(from), slot) + f.skip : lagged(from + STEP + f.skip);
	}

	void filter_release(voice &s)
	{
		const u8 *e = s.elem;
		if (!e)
			return;
		s.fe.stage = 9;
		s.fe.target = nv::fenv_target(m_rom, e, e[nv::elem_at::filter_eg_release_level], s.fe.depth_vel);
		aim_filter(s, std::clamp(nv::fenv_rate_cc(m_rom, e[nv::elem_at::filter_eg_release_rate], part_rel(s.part)) + s.fe.rate_adj, 0, 63));
	}

	void filter_step(voice &s)
	{
		filter_env &f = s.fe;
		if (f.inc == nv::FENV_NEXT) {
			filter_next_stage(s);
		} else if (f.inc) {
			f.acc += f.inc;
			if (f.inc > 0 ? f.acc >= f.target : f.acc <= f.target)
				filter_next_stage(s);
		}
	}

	// フィルタ側の LFO の 1 刻み: 足すぶんを先に作ってから位相を進める
	void lfo_step(voice &s)
	{
		filter_lfo &l = s.lf;
		if (!l.step)
			return;
		l.cut = nv::lfo_fcut(nv::lfo_fwave(l.phase, l.triangle), l.depth);
		if (l.depth)
			l.phase = nv::lfo_next(l.phase, l.step);
	}

	// 過ぎた 10 ms の刻みを全部進め、動いたら切る高さ（と、割り当ての音程）を書く。gated なら書き込み中の刻みは待つ
	void filter_steps(voice &s, int i, u64 clock, bool gated)
	{
		bool moved = false;
		while (clock >= s.fe.next && (!gated || clock >= m_steps_from)) {
			filter_step(s);
			lfo_step(s);
			s.fe.next += STEP;
			moved = true;
		}
		if (!moved)
			return;
		s.cut = nv::cutoff_of(m_rom, s.elem, s.keynote, s.fe.vel, s.fe.acc, false);
		m_poke(i, word::lowpass_cut, cut_with_cc(s, s.cut));
		if (s.pitch_dirty && s.wave) {
			s.pitch_dirty = false;
			m_poke(i, word::pitch, pitch_of(s));
		}
	}

	// ---- 音程の包絡線

	void pitch_env_next(voice &s, int i)
	{
		const u8 *e = s.elem;
		if (!e)
			return;
		pitch_env &p = s.pe;
		// 高さの変わらない段は飛ばす。段 2 のあとは無い
		int stage = p.stage + 1;
		while (stage <= 2 && nv::peg_level_of(e, stage - 1) == nv::peg_level_of(e, stage))
			stage++;
		p.stage = std::min(stage, 3);
		if (stage > 2)
			return;
		// 段 2 の速さには CC75 が効く
		const int decay = part_dec(s.part);
		const int cc = p.stage == 2 && decay >= 0 ? decay : 64;
		const int rate = nv::peg_rate_reg_stage(m_rom, e, p.stage, s.keynote, p.vel, 64, cc);
		m_poke(i, word::pitch_env_rate, u16(rate << 8));
		m_poke(i, word::pitch_env_target, nv::peg_word(m_rom, nv::peg_cents(e, nv::peg_level_of(e, p.stage), p.vel), e));
	}

	// 離しの段。速さと高さにパートの値（08 pp 6C・6B）が乗る
	void pitch_env_release(voice &s, int i)
	{
		const u8 *e = s.elem;
		if (!e)
			return;
		using namespace nv::elem_at;
		const int release_level = setting(s.part, settings::PART_PITCH_EG_RELEASE_LEVEL);
		if (e[pitch_eg_last_level] == e[pitch_eg_release_level] && s.pe.stage >= 3 && release_level == 64)
			return;
		s.pe.stage = 3;
		int raw = e[pitch_eg_release_rate];
		const int time = setting(s.part, settings::PART_PITCH_EG_RELEASE_TIME) - 64;
		if (time > 0)
			raw = std::min(raw, int(m_rom[nv::PEG_REL_TAB + u32(time)]));
		else
			raw = std::min(raw - (time >> 1), 63);
		const int rel = part_rel(s.part);
		const int rate = nv::peg_rate_reg_raw(m_rom, e, raw, s.keynote, s.pe.vel, 64, rel < 0 ? 64 : rel);
		m_poke(i, word::pitch_env_rate, u16(rate << 8));
		const int level = std::clamp(e[pitch_eg_release_level] + release_level - 64, 0, 127);
		m_poke(i, word::pitch_env_target, nv::peg_word(m_rom, nv::peg_cents(e, level, s.pe.vel), e));
	}

	// ---- 20 ms の仕事: ビブラートのせり上がり、サンプル＆ホールド。10 ms: ポルタメント

	static bool vibrato_moving(const voice &s)
	{
		const vib_ramp &v = s.vib;
		return v.delay > 0 || v.count < v.goal || (v.part_active && v.part_count < nv::VIB_PART_CNT_END);
	}

	void vibrato_steps(voice &s, int i, u64 clock, u64 &next)
	{
		if (!vibrato_moving(s))
			return;
		vib_ramp &v = s.vib;
		bool pitch_moved = false, amp_moved = false;
		const int count_before = v.count;
		while (clock >= v.next && vibrato_moving(s)) {
			if (v.delay > 0) {
				v.delay--;
				// 遅れが明けても音程の側が歩まないなら、音量の揺れはこの刻みで
				if (!v.delay && v.amp_pending && !vibrato_moving(s)) {
					v.amp_pending = false;
					amp_moved = true;
				}
			} else {
				if (v.amp_pending) {
					v.amp_pending = false;
					amp_moved = true;
				}
				// フィルタ側の LFO もせり上げの 1 歩目から掛かる
				s.lf.running = true;
				s.lf.depth = s.lf.full;
				v.count = std::min(v.count + v.step, v.goal);
				v.part_count = std::min(nv::VIB_PART_CNT_END, v.part_count + v.part_step);
				pitch_moved = true;
			}
			v.next += nv::VIB_TICK;
		}
		if (amp_moved)
			m_poke(i, word::amplitude_lfo, u16(nv::MOVING_LEVEL_LFO | nv::amod_word(assign_amod(s.part, s.keynote), v.amp / 2)));
		if (pitch_moved) {
			// 値が変わらず、音色のカウンタも止まっている刻みは書かない
			const u16 ramped = u16(v.lfo_high | nv::vib_ramp_value(m_rom, v.part_depth, v.count, v.part_count, gs_mode()));
			if (ramped != s.lfo || v.count != count_before) {
				s.lfo = ramped;
				m_poke(i, word::lfo, lfo_word(s.lfo, s.part, s.keynote));
				// この刻みでも切る高さを作り直す（位相は進めない）
				if (s.lf.step && s.elem) {
					s.lf.cut = nv::lfo_fcut(nv::lfo_fwave(s.lf.phase, s.lf.triangle), s.lf.depth);
					m_poke(i, word::lowpass_cut, cut_with_cc(s, s.cut));
				}
			}
		}
		if (vibrato_moving(s))
			next = std::min(next, v.next);
	}

	bool sample_hold_step(voice &s, int i, u64 clock, u64 &next)
	{
		sample_hold &h = s.sh;
		if (h.left <= 0 || !s.elem)
			return false;
		bool drew = false;
		for (; clock >= h.next; h.next += 2 * STEP) {
			if (--h.left > 0)
				continue;
			h.offset = nv::sh_pitch_off(rnd_next(), s.elem);
			h.left = nv::sh_ticks(s.elem);
			drew = true;
		}
		if (drew && s.wave)
			m_poke(i, word::pitch, pitch_of(s));
		next = std::min(next, h.next);
		return true;
	}

	// 残りのずれを 10 ms ごとに歩幅だけ 0 へ寄せる。動いたときだけ音程を書く
	void glide_steps(voice &s, int i, u64 clock)
	{
		glide &g = s.gl;
		bool moved = false;
		for (; g.left && g.next <= clock; g.next += nv::PORTA_TICK) {
			const s32 size = g.left < 0 ? -g.left : g.left;
			const s32 rest = size > g.step ? size - g.step : 0;
			g.left = g.left < 0 ? -rest : rest;
			moved = true;
		}
		if (moved)
			m_poke(i, word::pitch, pitch_of(s));
	}

	// ---- 時計の仕事

	void press_due_keys(u64 clock)
	{
		if (m_pend.empty())
			return;
		// 同じ時刻に来たものは 1 回で押す
		slot_bits due;
		const auto later = std::remove_if(m_pend.begin(), m_pend.end(), [&](const pending_key &p) {
			if (p.at > clock)
				return false;
			due.merge(p.mask);
			return true;
		});
		m_pend.erase(later, m_pend.end());
		if (due.any())
			key_on(due);
	}

	// オルタネートで切った打に、時が来たら最速の離しを書いて声を空ける
	void finish_alt_cuts(u64 clock)
	{
		if (clock < m_alt_kill_next)
			return;
		u64 next = NEVER;
		for (int i = 0; i < SLOTS; i++) {
			voice &s = m_slot[size_t(i)];
			if (!s.alt_kill)
				continue;
			if (s.alt_kill > clock) {
				next = std::min(next, s.alt_kill);
				continue;
			}
			s.alt_kill = 0;
			m_poke(i, word::release, u16(nv::HARD_CUT_RATE | (note_att(s, s.part) & 0xff)));
			s.on = s.rel = false;
		}
		m_alt_kill_next = next;
	}

	void run_due_bends(u64 clock)
	{
		if (clock < m_bend_next)
			return;
		u64 next = NEVER;
		for (int p = 0; p < PARTS; p++) {
			u64 &due = m_bend_due[size_t(p)];
			if (!due)
				continue;
			if (due > clock) {
				next = std::min(next, due);
				continue;
			}
			due = 0;
			apply_bend(p);
		}
		m_bend_next = next;
	}

	void clear_schedule()
	{
		m_clock = 0;
		m_alt_kill_next = m_bend_next = NEVER;
		m_traj = false;
		m_traj_next = 0;
		m_pend.clear();
		m_busy = 0;
		m_bend_due.fill(0);
		m_age = 0;
	}

	// ---- 10 ms の格子

	static u64 lagged(u64 at) { return u64(s64(at) + EG_LAG); }
	static u64 grid_after(u64 x, u32 phase)
	{
		const u64 mark = x - x % STEP + phase;
		return mark < x ? mark + STEP : mark;
	}
	// 声の組（32 声ずつ）ごとに 2.5 ms ずつ遅れる
	u32 slot_grid_phase(int slot) const { return u32(((m_eg_quarters + u64(slot / SLOTS_PER_GROUP) * GROUP_QUARTERS + 2) / 4) % STEP); }
	u64 slot_grid_after(u64 x, int slot) const { return grid_after(x, slot_grid_phase(slot)); }
	// 20 ms の刻みは、奇数の声が組の 10 ms の目、偶数の声はその 10 ms あと
	bool off_vibrato_step(u64 at, int slot) const
	{
		const u64 phase = (u64(slot_grid_phase(slot)) + (slot & 1 ? 0 : STEP)) % nv::VIB_TICK;
		return (at + nv::VIB_TICK - phase) % nv::VIB_TICK != 0;
	}

	// ---- 書き込みの手間と鍵を押す時刻（doc/voice-flow/voice.md の声の割り当てと鍵を押す時刻）

	// いま書き始められる時刻（1/64 サンプル）。呼ばれるのは 1 要素を書き終えた時刻なので、その手間ぶん手前。前の音を書いている間は待つ
	u64 write_start64() const
	{
		const u64 now = m_clock * 64;
		return std::max(now > ELEM_COST64 ? now - ELEM_COST64 : 0, m_busy);
	}

	// 要素の外で語を n 本書いた（オルタネートの切り）
	void wrote_words(int n)
	{
		if (n > 0)
			m_busy = write_start64() + u64(n) * WORD_COST64;
	}

	// 要素を全部書き終える時刻（サンプル）
	u64 write_done(int elements, int on_second_chip)
	{
		const u64 start = write_start64();
		const bool continues = m_busy > 0 && start == m_busy;
		const u64 begin = continues ? start + NEXT_PART_GAP64 : start;
		if (!continues) {
			m_burst_start = begin;
			m_burst_lost_ticks = 0;
		}
		const int on_first_chip = std::max(elements, 1) - on_second_chip;
		m_busy = begin + u64(on_first_chip) * ELEM_COST64 + u64(on_second_chip) * SECOND_CHIP_ELEM_COST64;
		return (m_busy + 32) / 64;
	}

	// 遅れて鳴る要素の、いまの時計からの遅れ（遅れない要素は 0）。2.5 ms の刻みで待つ
	u32 delayed_key_offset(const u8 *elem) const
	{
		const u32 wait = nv::elem_wait(elem);
		if (!wait)
			return 0;
		constexpr u64 TICK_QUARTERS = 441, FIRST_TICK_QUARTERS = 440, KEY_WRITE_QUARTERS = 6;
		const u64 tick_phase = 4 * u64(m_eg_phase) + KEY_WRITE_QUARTERS;
		// 同じ MIDI の音で続けて書くパートは、最初のパートの書き始めから数える
		const u64 start = write_start64();
		const u64 ready = (start > m_busy ? start : m_burst_start) / 16 + 4 * u64(wait) - FIRST_TICK_QUARTERS;
		const u64 ticks = ready > tick_phase ? (ready - tick_phase + TICK_QUARTERS - 1) / TICK_QUARTERS : 0;
		const u64 at = (tick_phase + ticks * TICK_QUARTERS + 2) / 4;
		return at > m_clock ? u32(at - m_clock) : 1;
	}

	void key_on(const slot_bits &mask)
	{
		for (int group = 0; group < 2; group++)
			if (mask.w[group])
				m_key_on(group, mask.w[group]);
		// 音程の包絡線の行き先は鍵を押したあとに書く（声は押したときの値を初めの高さとして取る）
		for (int i = 0; i < SLOTS; i++) {
			if (!mask.test(i))
				continue;
			voice &s = m_slot[size_t(i)];
			if (s.pe.target != nv::NO_PITCH_TARGET)
				m_poke(i, word::pitch_env_target, s.pe.target);
			s.pe.target = nv::NO_PITCH_TARGET;
			s.keyed = true;
		}
		for (int i = 0; i < SLOTS; i++) {
			voice &s = m_slot[size_t(i)];
			if (!mask.test(i) || !s.off_wait)
				continue;
			s.off_wait = false;
			if (s.on)
				release_slot(i);
		}
	}

	// 鍵を押す。押してもう鳴っているなら即座に、そうでなければその時刻に
	void schedule_keys(const slot_bits &mask, u64 at)
	{
		if (at > m_clock - m_read_ahead)
			m_pend.push_back({ mask, at });
		else
			key_on(mask);
	}

	// ---- 声の割り当て

	// 前に取った声のつぎから、空いた声。無ければ離しの最中のいちばん古い声、それも無ければ押しているいちばん古い声
	int take_slot(int part, int note)
	{
		int oldest_on = -1, oldest_released = -1;
		u64 on_age = NEVER, released_age = NEVER;
		int taken = -1;
		for (int n = 0; n < SLOTS && taken < 0; n++) {
			const int i = (m_next_slot + n) % SLOTS;
			const voice &s = m_slot[size_t(i)];
			const bool ringing = s.rel && m_clock - s.rel_at <= REL_FOLLOW;
			if (!s.on && !ringing)
				taken = i;
			else if (!s.on && s.age < released_age)
				released_age = s.age, oldest_released = i;
			else if (s.on && s.age < on_age)
				on_age = s.age, oldest_on = i;
		}
		if (taken < 0)
			taken = oldest_released >= 0 ? oldest_released : oldest_on;
		voice &s = m_slot[size_t(taken)];
		s = voice();
		s.on = true;
		s.part = part;
		s.note = s.keynote = note;
		s.started = m_clock;
		s.age = ++m_age;
		s.inst = m_inst;
		m_next_slot = (taken + 1) % SLOTS;
		return taken;
	}

	void write_words(int slot, const nv::element_words &w)
	{
		for (int i = 0; i < word::count; i++)
			if ((w.write >> i) & 1)
				m_poke(slot, i, w.v[i]);
	}

	// ---- 鍵を押す

	// 旋律の音色の記録を押す。fixed_note が 0 以上なら SFX の打で、要素・波形・音程・鍵の曲線をその鍵で組む
	bool melodic_on(int part, int note, int vel, u32 rec, int fixed_note)
	{
		if (!rec || !m_rom)
			return false;
		part_controls &c = m_cc[size_t(part)];
		const bool sfx = fixed_note >= 0;
		legato_source legato[LEGATO_SOURCES];
		const int legato_count = collect_legato(part, note, legato);
		if (c.mono) {
			mono_cut(part, note);
		} else if (key_assign_single(part)) {
			// シングルなら同じ鍵の前の音を離す
			for_part(part, [note](voice &s, int) { s.single_cut |= s.on && s.keynote == note; });
			note_off(part, note, true);
		}
		++m_inst;
		// 鳴らす鍵（ずらしたもの）、鍵の曲線を引く鍵、波形を選ぶ鍵（滑り出す鍵が高ければそちら）
		const int pnote = sfx ? fixed_note : std::clamp(note + part_shift(part), 0, 127);
		const int key_shift = sfx ? 0 : pnote - note;
		const int curve_key = sfx ? fixed_note : note;
		const int glide_from = c.porta_from < 0 ? -1 : std::clamp(c.porta_from + part_shift(part), 0, 127);
		const int wave_key = sfx ? fixed_note : std::max(glide_from, pnote);
		const int pvel = part_vel(part, vel);
		struct written { int slot; u32 wait; } list[4];
		int count = 0;
		const int elements = nv::element_count(m_rom, rec);
		for (int k = 0; k < elements; k++) {
			const u8 *el = nv::element(m_rom, rec, k);
			if (!nv::element_active(el, pnote - key_shift, pvel))
				continue;
			const u8 *wave = nv::wave_entry(m_rom, nv::wave_set(el), nv::wave_note(m_rom, el, wave_key, key_shift));
			const int slot = take_slot(part, note);
			voice &s = m_slot[size_t(slot)];
			s.sfx = sfx;
			if (sfx) {
				std::memcpy(s.sfx_elem.data(), el, s.sfx_elem.size());
				using namespace settings::drum_param;
				nv::sfx_setup_apply(s.sfx_elem.data(), drum_live(part, note, cutoff), drum_live(part, note, resonance), drum_live(part, note, attack),
				                    drum_live(part, note, first_decay), drum_live(part, note, second_decay));
				el = s.sfx_elem.data();
			}
			s.elem = el;
			s.wave = wave;
			s.note = pnote;
			s.key_shift = key_shift;
			filter_start(s, slot, pvel);
			if (nv::sh_lfo(el)) {
				s.sh.left = 4;
				s.sh.next = s.fe.next + STEP;
			}
			// 位相を使わない要素でも、実機と同じ回数だけ乱数を引く
			if (nv::lfo_rnd_phase(el))
				s.lf.phase = u32(rnd_next()) & 0x7fff;
			m_traj = true;
			m_traj_next = 0;
			// 音量: 鍵の曲線は押した鍵で、波形の段のぶんは波形を選んだ鍵で
			s.level = nv::volume_level(m_rom, rec, el, curve_key);
			if (sfx)
				s.level = sfx_level(part, note, s.level);
			s.rest_att = nv::volume_rest(m_rom, el, wave_key, pvel, key_shift);
			s.att = nv::clamp_att(nv::volume_att_from(m_rom, s.level, s.rest_att, part_gain(part), assign_amp(part, note)) + m_global_att);
			if (sfx && !s.level)
				s.att = nv::SILENT_ATT;
			// ポルタメント: 前の鍵（CC84 があればその鍵）の音程から滑る
			const int from = c.porta_from >= 0 ? c.porta_from : c.last_key;
			if (c.porta_on && c.porta_time > 0 && from >= 0 && from != note) {
				s.gl.step = nv::porta_step(m_rom, c.porta_time);
				if (s.gl.step > 0) {
					s.gl.left = (from - note) * nv::key_follow(m_rom, el) * 256;
					s.gl.next = m_eg_have ? slot_grid_after(lagged(m_clock), slot)
					                      : s.fe.next > nv::PORTA_TICK ? s.fe.next - nv::PORTA_TICK : (m_clock / nv::PORTA_TICK + 1) * nv::PORTA_TICK;
				}
			}
			m_peg_flag = el[nv::elem_at::lfo_phase_reset] ? nv::LFO_RESET_FLAG : 0;
			nv::note_request q{ el, sfx ? sfx_pitch_note(part, note, pnote) : pnote, note_att(s, part) };
			q.cents_extra = nv::bend_cents(c.bend, bend_range(part)) + part_fine_cents(part) + (sfx ? drum_live(part, note, settings::drum_param::fine) - 64 : 0) +
			                part_scale_cents(part, pnote) + nv::glide_cents(s.gl.left) + assign_cents(part, note);
			q.vel = pvel;
			q.cc_attack = part_atk(part);
			q.cc_decay = part_dec(part);
			q.cc_vib_rate = setting(part, settings::PART_VIBRATO_RATE);
			q.cc_vib_depth = setting(part, settings::PART_VIBRATO_DEPTH);
			q.wave_key = wave_key;
			q.curve_key = curve_key;
			q.soft = c.soft;
			q.peg_initial = setting(part, settings::PART_PITCH_EG_INITIAL);
			q.peg_attack = setting(part, settings::PART_PITCH_EG_ATTACK);
			q.gs_program = gs_program(part);
			q.shift = key_shift;
			nv::element_words w = nv::build_note(m_rom, q);
			s.attack_low = u8(w.v[word::attack]);
			// SFX の打は打ごとの EQ
			if (sfx)
				apply_drum_eq(w, part, note);
			else
				apply_part_eq(w, part);
			// 段 0 の行き先は、初めの高さと違うときだけ鍵を押したあとに書く
			const u16 first_target = nv::peg_word(m_rom, nv::peg_cents(el, el[nv::elem_at::pitch_eg_levels], pvel), el);
			s.pe.target = first_target == w.v[word::pitch_env_target] ? nv::NO_PITCH_TARGET : first_target;
			// フィルタ側の LFO は位相を 1 歩目から始める
			filter_lfo &l = s.lf;
			l.step = nv::lfo_step(m_rom, nv::vib_rate(el[nv::elem_at::lfo_rate] & 0x3f, setting(part, settings::PART_VIBRATO_RATE), m_rom, gs_program(part)));
			l.triangle = el[nv::elem_at::lfo_wave] != 0;
			l.phase = l.step;
			l.full = l.step ? nv::lfo_fdepth(m_rom, el, assign_lfo_filter(part, pnote)) : 0;
			l.running = true;
			l.depth = l.full;
			l.cut = 0;
			start_vibrato_ramp(s, slot, w, part);
			// もう段 0 の行き先に居る音は包絡線が最初の目を飛ばすが、LFO はその目も進む
			if (s.fe.stage != 0 && l.running && l.depth)
				l.phase = nv::lfo_next(l.phase, l.step);
			s.pe.vel = pvel;
			s.vel = vel;
			s.pe.stage = 0;
			s.pe.next = m_eg_have ? slot_grid_after(lagged(m_clock), slot) : s.fe.next > STEP ? s.fe.next - STEP : (m_clock / STEP + 1) * STEP;
			finish_mixer(s, w, part, note);
			s.lfo = w.v[word::lfo];
			s.cut = w.v[word::lowpass_cut];
			w.set(word::lfo, lfo_word(s.lfo, part, note));
			const u16 keyon_cut = nv::cutoff_keyon(m_rom, el, curve_key, pvel, false, part_atk(part), nv::soft_vel(pvel, c.soft));
			w.set(word::lowpass_cut, cut_plain(keyon_cut, part, el, pvel, assign_cut(part, note)));
			w.set(word::resonance, u16((w.v[word::resonance] & 0x07ff) | nv::reso_level(el, pvel, part_res(part)) << 11));
			w.set(word::highpass_cut, nv::filter2_word(el[nv::elem_at::highpass], sfx ? drum_hpf(part, note) : part_hpf(part)));
			w.set(word::reverb_send, exact_send(s, part, false, s.reverb_base));
			w.set(word::chorus_send, exact_send(s, part, true, s.chorus_base));
			if (ins_target(part) >= 0) {
				ins_mixer(w, nv::voice_pan_pos(m_rom, el, pnote), ins_target(part));
				if (s.rnd_pan >= 0)
					w.set(word::pan_mix, nv::pan_rnd_word(m_rom, s.rnd_pan));
			}
			if (legato_count > 0)
				legato_take_over(s, w, legato, legato_count, part);
			write_words(slot, w);
			list[count++] = { slot, delayed_key_offset(el) };
		}
		if (count) {
			c.last_key = note;      // つぎの音はここから滑る
			c.porta_from = -1;      // CC84 は 1 度で使い切る
		}
		int on_second_chip = 0;
		for (int n = 0; n < count; n++)
			on_second_chip += list[n].slot >= CHIP_SLOTS;
		const u64 at = u64(std::max<s64>(s64(write_done(count, on_second_chip)) + (sfx ? SFX_KEY_DELAY : 0), 0));
		slot_bits now;
		for (int n = 0; n < count; n++) {
			slot_bits one;
			one.set(list[n].slot);
			m_burst_voices.merge(one);
			const u64 key = list[n].wait ? std::max(at, m_clock + list[n].wait) : at;
			m_slot[size_t(list[n].slot)].key_at = key;
			if (list[n].wait || at > m_clock - m_read_ahead)
				m_pend.push_back({ one, key });
			else
				now.merge(one);
		}
		if (!now.any())
			return count > 0;
		key_on(now);
		return true;
	}

	// 遅れて掛かるビブラート。遅れのあと 20 ms ごとに深さをせり上げる。Vib Delay で遅れが付けば、せり上がらない音色も遅れて掛かる
	void start_vibrato_ramp(voice &s, int slot, nv::element_words &w, int part)
	{
		const u8 *e = s.elem;
		vib_ramp &v = s.vib;
		const int delay = nv::vib_delay(nv::vib_delay_ticks(e), setting(part, settings::PART_VIBRATO_DELAY), m_rom, gs_program(part));
		if (!nv::vib_ramps(e) && delay <= 0)
			return;
		v.goal = nv::vib_ramp_target(e);
		v.step = nv::vib_ramp_step(e);
		v.delay = delay;
		if (delay > 0) {
			// 遅れのあいだは揺れない。せり上がらない音色の深さもここで 0 から
			s.lf.depth = 0;
			s.lf.running = false;
			w.set(word::lfo, u16(w.v[word::lfo] & 0xff00));
			w.set(word::amplitude_lfo, u16(w.v[word::amplitude_lfo] & 0xff00));
		}
		v.lfo_high = u16(w.v[word::lfo] & 0xff00);
		v.amp = nv::vib_amp_depth(e);
		v.amp_pending = v.amp > 0;
		v.part_depth = setting(part, settings::PART_VIBRATO_DEPTH);
		v.part_count = 0;
		v.part_step = nv::vib_part_step(e, m_vib_target[gs_mode() ? 1 : 0][std::clamp(v.part_depth, 0, 127)]);
		v.part_active = true;
		v.next = s.fe.next;
		if (m_eg_have && off_vibrato_step(v.next, slot))
			v.next += STEP;
		m_traj = true;
		m_traj_next = 0;
	}

	// パンと送り。パートのパンが 0（Rnd。SFX の打は打のパンも）なら要素ごとに乱数
	void finish_mixer(voice &s, nv::element_words &w, int part, int note)
	{
		s.rnd_pan = part_pan(part) == 0 || (s.sfx && drum_pan_rnd(part, note)) ? rnd_next() >> 1 : -1;
		s.reverb_base = w.v[word::reverb_send];
		s.chorus_base = w.v[word::chorus_send];
		w.set(word::pan_mix, s.rnd_pan >= 0 ? nv::pan_rnd_word(m_rom, s.rnd_pan) : exact_pan(s, part));
	}

	// ---- レガート（モノ + ポルタメントで、押さえたまま次の鍵）

	int collect_legato(int part, int note, legato_source *out) const
	{
		const part_controls &c = m_cc[size_t(part)];
		if (!c.mono || !c.porta_on || c.porta_time <= 0)
			return 0;
		int n = 0;
		for (int i = 0; i < SLOTS && n < LEGATO_SOURCES; i++) {
			const voice &s = m_slot[size_t(i)];
			if (s.on && s.part == part && s.keynote != note && s.elem)
				out[n++] = { s.elem, m_eg_level(i), s.cut, s.fe };
		}
		return n;
	}

	// 前の音の EG の高さを引き継ぎ、フィルタの包絡線は前の音の続きから。同じ要素の音が無ければ、すっかり下がった所から
	void legato_take_over(voice &s, nv::element_words &w, const legato_source *sources, int count, int part)
	{
		legato_source from = sources[0];
		from.level = LEGATO_SILENT;
		for (int n = 0; n < count; n++)
			if (sources[n].elem == s.elem)
				from = sources[n];
		const int level = from.level / LEGATO_LEVEL_UNIT;
		const int goal = w.v[word::second_decay] & 0xff;
		if (goal >= LEGATO_GOAL_FADING) {
			// 消えていく音: 減衰 1 を飛ばす。減衰 1 と 2 の速さが離れていれば半分の勢い
			using namespace nv::elem_at;
			const bool slow = int(s.elem[second_decay_rate]) - int(s.elem[first_decay_rate]) >= LEGATO_SLOW_RATE_GAP;
			const int over = std::max(std::min(level, LEGATO_LEVEL_GONE) - LEGATO_LEVEL_FREE, 0);
			if (level >= LEGATO_LEVEL_GONE)
				s.legato_att = slow ? LEGATO_GONE_SLOW : LEGATO_GONE_FAST;
			else
				s.legato_att = ((slow ? over / 2 : over) + 1) & ~1;
			w.set(word::first_decay, LEGATO_DECAY_SKIP);
			w.set(word::second_decay, u16((w.v[word::second_decay] & 0xff00) | LEGATO_GOAL_NEW));
		} else if (goal > 0 && from.level >= goal * LEGATO_LEVEL_UNIT) {
			// 伸びる音で、伸びの高さに着いていれば、その深さを土台へ移す
			s.legato_att = goal;
			w.set(word::second_decay, u16(w.v[word::second_decay] & 0xff00));
		}
		w.set(word::attack, LEGATO_ATTACK);
		s.attack_low = u8(LEGATO_ATTACK & 0xff);
		w.set(word::release, u16(note_att(s, part) & 0xff));
		s.cut = from.cut;
		const filter_env keep = s.fe;
		s.fe = from.fe;
		s.fe.vel = keep.vel;
		s.fe.depth_vel = keep.depth_vel;
		s.fe.skip = keep.skip;
		s.keeps_steps = true;
		w.set(word::lowpass_cut, cut_with_cc(s, s.cut));
	}

	// ---- ドラム

	bool drum_on(int part, int note, int vel)
	{
		if (!m_rom)
			return false;
		// 同じオルタネートグループで鳴っている打を止める
		const int group = drum_alt_group(part, note);
		const int cut = group ? alt_cut(part, note, group) : 0;
		wrote_words(cut);
		const u8 *rec = drum_rec_of(part, note);
		if (!nv::drum_rec_has_wave(rec)) {
			const u32 sfx = nv::sfx_voice_record(m_rom, rec);
			return sfx && melodic_on(part, note, vel, sfx, nv::SFX_NOTE);
		}
		++m_inst;
		const int slot = take_slot(part, note);
		voice &s = m_slot[size_t(slot)];
		s.rnd_pan = part_pan(part) == 0 || drum_pan_rnd(part, note) ? rnd_next() >> 1 : -1;
		s.vel = vel;
		m_traj = true;
		m_traj_next = 0;
		using namespace settings::drum_param;
		const int own_level = drum_setup_of(part, note, level);
		s.att = nv::drum_att(m_rom, rec, own_level < 0 ? 127 : own_level, vel, part_gain(part));
		const int att = nv::clamp_att(s.att);
		const int own_coarse = drum_setup_of(part, note, coarse), own_fine = drum_setup_of(part, note, fine);
		nv::drum_request q{ rec, att };
		q.coarse = own_coarse < 0 ? 64 : own_coarse;
		q.fine = own_fine < 0 ? 64 : own_fine;
		q.attack = drum_live(part, note, attack);
		q.cutoff = drum_live(part, note, cutoff);
		q.resonance = drum_live(part, note, resonance);
		q.first_decay = drum_live(part, note, first_decay);
		q.second_decay = drum_live(part, note, second_decay);
		q.cents_extra = drum_shift_cents(part);
		q.gs = gs_mode();
		q.part_cutoff = part_bri(part);
		q.part_resonance = part_res(part);
		q.part_attack = part_atk(part);
		q.part_decay = part_dec(part);
		nv::element_words w = nv::drum_note(m_rom, q);
		w.set(word::pitch_env_target, m_peg_flag);
		apply_drum_eq(w, part, note);
		w.set(word::pan_mix, s.rnd_pan >= 0 ? nv::pan_rnd_word(m_rom, s.rnd_pan) : exact_pan(s, part));
		w.set(word::reverb_send, exact_send(s, part, false, w.v[word::reverb_send]));
		w.set(word::chorus_send, exact_send(s, part, true, w.v[word::chorus_send]));
		if (ins_target(part) >= 0) {
			const int own_pan = drum_setup_of(part, note, pan);
			ins_mixer(w, own_pan < 0 ? 64 : own_pan, ins_target(part));
		}
		s.reverb_base = w.v[word::reverb_send];
		s.chorus_base = w.v[word::chorus_send];
		w.set(word::release, u16(att));
		write_words(slot, w);
		m_poke(slot, word::highpass_cut, nv::filter2_word(rec[nv::drum_at::highpass], drum_hpf(part, note)));
		// 第 2 群へは打を引く手間のぶん 2 サンプル早い。切った打があると、その書き込みのぶん 1 サンプル遅れる
		const bool second_chip = slot >= CHIP_SLOTS;
		s64 at = s64(write_done(1, second_chip)) + (second_chip ? DRUM_KEY_LEAD : 0);
		if (cut && at <= s64(m_clock))
			at = s64(m_clock) + 1;
		slot_bits mask;
		mask.set(slot);
		schedule_keys(mask, u64(std::max<s64>(at, 0)));
		return true;
	}

	// 同じ組で鳴っている打を 0xD9 で離し、ALT_KILL_DELAY あとに止める。鳴り終わった打は切らない。書いた語の数を返す
	int alt_cut(int part, int except, int group)
	{
		const auto target = [&](const voice &s, int i) {
			return s.part == part && s.keynote != except && !s.alt_kill && follows(s, i) && m_sounding(i);
		};
		std::array<bool, 128> keys{};
		for (int i = 0; i < SLOTS; i++) {
			const voice &s = m_slot[size_t(i)];
			if (target(s, i) && drum_alt_group(part, s.keynote) == group)
				keys[size_t(s.keynote)] = true;
		}
		int written = 0;
		for (int key = 0; key < 128; key++) {
			if (!keys[size_t(key)])
				continue;
			for (int i = 0; i < SLOTS; i++) {
				voice &s = m_slot[size_t(i)];
				if (s.part != part || s.keynote != key || (!s.on && !s.rel) || s.alt_kill || !m_sounding(i))
					continue;
				s.alt_kill = m_clock + ALT_KILL_DELAY;
				m_alt_kill_next = std::min(m_alt_kill_next, s.alt_kill);
				s.single_cut = true;
				s.on = false;
				s.rel = true;
				s.rel_at = m_clock;
				m_poke(i, word::release, s.elem ? release_of(s, part, s.keynote) : u16(SINGLE_CUT_RATE | (note_att(s, part) & 0xff)));
				written++;
			}
		}
		return written;
	}

	// ---- 離す

	void release_slot(int i)
	{
		voice &s = m_slot[size_t(i)];
		const int part = s.part, note = s.keynote;
		if (m_cc[size_t(part)].damper && !s.hard) {
			s.held = true;
			return;
		}
		if (s.sost)
			return;
		// 旋律は要素の離し。SFX の打とドラムは、離しを受ける打（3n rr 09）だけ
		const bool takes_off = drum_rcv_note_off(part, note);
		if (s.elem && (!s.sfx || takes_off))
			m_poke(i, word::release, release_of(s, part, note));
		else if (!s.elem && takes_off)
			m_poke(i, word::release, u16(DRUM_OFF_RATE | (note_att(s, part) & 0xff)));
		// ドラムも尾が鳴っている間は声を空けない
		s.on = false;
		s.rel = true;
		s.rel_at = m_clock;
		filter_release(s);
		pitch_env_release(s, i);
		if (s.elem) {
			m_traj = true;
			m_traj_next = 0;
		}
	}

	// モノのパート: ほかの鍵で押している音をシングルの速さで離す
	void mono_cut(int part, int except)
	{
		std::array<bool, 128> keys{};
		for (voice &s : m_slot)
			if (s.on && s.part == part && s.keynote != except) {
				s.single_cut = true;
				keys[size_t(s.keynote)] = true;
			}
		release_keys(part, keys);
	}

	void release_keys(int part, const std::array<bool, 128> &keys)
	{
		for (int key = 0; key < 128; key++)
			if (keys[size_t(key)])
				note_off(part, key, true);
	}

	// ダンパーを離した: 待たせていた音を離し、拾っていた音を離し直す
	void release_held(int part)
	{
		for_part(part, [&](voice &s, int i) {
			if (s.on && s.held) {
				s.held = false;
				note_off(part, s.keynote, true);
			} else if (s.caught && !s.on && s.rel && s.elem) {
				s.caught = false;
				m_poke(i, word::release, release_of(s, part, s.keynote));
			}
		});
	}

	void release_sost(int part)
	{
		for_part(part, [&](voice &s, int) {
			if (!s.sost)
				return;
			s.sost = false;
			if (s.on)
				note_off(part, s.keynote);
		});
	}

	// ダンパーを踏んだ瞬間、離している最中の音を拾う（減衰 2 の速さに戻す）
	void damper_catch(int part)
	{
		if (!m_rom)
			return;
		for_part(part, [&](voice &s, int i) {
			if (s.on || !s.rel || !s.elem || s.hard)
				return;
			s.caught = true;
			m_poke(i, word::release, nv::damper_hold_word(m_rom, s.elem, s.keynote, note_att(s, part), part_dec(part)));
		});
	}

	// CC123 は離す。hard（CC120 など）はダンパーも無視し、離しの最中の音も最速で切り直す
	void all_off(int part, bool hard = false)
	{
		for_part(part, [&](voice &s, int i) {
			if (hard && (s.on || s.rel)) {
				s.hard = true;
				s.held = s.sost = false;
				if (!s.on && s.elem)
					m_poke(i, word::release, release_of(s, part, s.keynote));
			}
			if (s.on)
				note_off(part, s.keynote, true);
		});
	}

	poke_fn m_poke;
	key_on_fn m_key_on;
	peek_fn m_peg_reached, m_sounding, m_slot_kept;
	std::function<int(int)> m_eg_level;
	nv::rom_view m_rom;
	synth_state *m_state = nullptr;
	u8 m_vib_target[2][128] = {};          // Vib Depth の深さ → カウンタが頭に着く所（XG・TG300B）
	std::array<voice, SLOTS> m_slot;
	std::array<part_controls, PARTS> m_cc;
	std::array<std::array<u8, 128>, PARTS> m_key_pressure{};
	u16 m_peg_flag = 0;                    // 最後に組んだ旋律の要素の LFO の位相合わせ（打の音程の包絡線の語に入る）
	int m_global_att = 0;
	bool m_performance = false;
	// 時計と格子
	u64 m_clock = 0;
	bool m_eg_have = false;
	u32 m_eg_phase = 0, m_eg_quarters = 0;
	u64 m_steps_from = 0;                  // 刻みの仕事が動いてよい時刻
	bool m_traj = false;
	u64 m_traj_next = 0;
	u64 m_alt_kill_next = NEVER;
	std::array<u64, PARTS> m_bend_due{};  // 格子に乗せたベンドを流す時刻（0 は無し）
	u64 m_bend_next = NEVER;
	// 書き込み
	u64 m_busy = 0;                        // 前の音を書き終える時刻（1/64 サンプル）
	u64 m_burst_start = 0;                 // 続けて書いている音の書き始め（1/64 サンプル）
	int m_burst_lost_ticks = 0;
	slot_bits m_burst_voices;
	u64 m_read_ahead = 0;
	std::vector<pending_key> m_pend = [] { std::vector<pending_key> v; v.reserve(SLOTS * 4); return v; }();
	// 声の割り当て
	int m_next_slot = 0;
	u32 m_inst = 0;
	u64 m_age = 0;
};

} // namespace xg
