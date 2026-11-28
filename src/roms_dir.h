// license:BSD-3-Clause
// ROM のフォルダーに置くファイルの名前と、フォルダーへ写す手段（プラグイン、AU、AUv3 の入れ物のアプリが使う）

#pragma once

#include <array>
#include <string>
#include <vector>
#include <filesystem>
#include <system_error>

namespace smu2000 {

namespace fs = std::filesystem;

// 波形 ROM 4 枚。エンジンの load() に渡す順
inline constexpr std::array<const char *, 4> kWaveRomNames{ "xv364a0.ic49", "xv365a0.ic50", "xw848a0.ic53", "xw849a0.ic54" };

// 鳴らすのに要るもの: プログラム ROM と、dump/ の下の波形 ROM
inline std::vector<fs::path> roms_required()
{
	std::vector<fs::path> files{ "mu2000_flash.bin" };
	for (const char *wave : kWaveRomNames)
		files.push_back(fs::path("dump") / wave);
	return files;
}

// あればよいもの: 液晶の文字の ROM（standin/ の下でもよい）
inline std::vector<fs::path> roms_optional()
{
	return { "hd44780u_b04.bin", fs::path("standin") / "hd44780u_b04.bin" };
}

namespace detail {

// 1 つ写す。仮の名前へ書いてから名前を替えるので、途中で止まっても半端なファイルは残らない。しくじれば理由を why に入れて false
inline bool copy_file(const fs::path &from, const fs::path &to, std::string &why)
{
	std::error_code error;
	fs::path partial = to;
	partial += ".tmp";
	const auto failed = [&](const std::string &what) {
		why = what + ": " + error.message();
		std::error_code ignored;
		fs::remove(partial, ignored);
		return false;
	};
	if (fs::create_directories(to.parent_path(), error); error)
		return failed("cannot make a directory for " + to.string());
	if (fs::copy_file(from, partial, fs::copy_options::overwrite_existing, error); error)
		return failed("cannot copy " + from.string() + " to " + to.string());
	if (fs::rename(partial, to, error); error)
		return failed("cannot copy " + from.string() + " to " + to.string());
	return true;
}

} // namespace detail

} // namespace smu2000
