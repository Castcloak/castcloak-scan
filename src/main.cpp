// castcloak-scan: decides whether one frame is safe to broadcast. Runs offline and never writes what it reads.
//   castcloak-scan --serve <mapping> <request-event> <app-pid>
//   castcloak-scan --image <png>...      print verdicts for files (testing)
//   castcloak-scan --windows             print whether any open window or process name matches (testing)
#include "detect.hpp"
#include "cloak-guard-protocol.h"

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.Storage.h>
#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <future>

using namespace winrt;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Media::Ocr;
using namespace Windows::Storage::Streams;

namespace {

OcrEngine CreateEngine()
{
	OcrEngine engine = OcrEngine::TryCreateFromUserProfileLanguages();
	if (!engine)
		throw std::runtime_error("no Windows OCR language installed");
	return engine;
}

SoftwareBitmap WrapPixels(const uint8_t *pixels, uint32_t width, uint32_t height)
{
	const uint32_t size = width * height * 4;
	Buffer buffer(size);
	buffer.Length(size);
	memcpy(buffer.data(), pixels, size);
	return SoftwareBitmap::CreateCopyFromBuffer(buffer, BitmapPixelFormat::Bgra8, width, height);
}

// Doubles the size with linear interpolation. Recognition misses text below about 12 pixels otherwise.
std::vector<uint8_t> Enlarge(const std::vector<uint8_t> &in, uint32_t w, uint32_t h)
{
	const size_t row = size_t(w) * 4, wide = row * 2;
	std::vector<uint8_t> out(wide * h * 2);
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *src = &in[y * row];
		uint8_t *dst = &out[y * 2 * wide];
		for (uint32_t x = 0; x < w; x++) {
			const uint8_t *here = src + x * 4, *next = x + 1 < w ? here + 4 : here;
			for (int c = 0; c < 4; c++) {
				dst[x * 8 + c] = here[c];
				dst[x * 8 + 4 + c] = static_cast<uint8_t>((here[c] + next[c] + 1) >> 1);
			}
		}
	}
	for (uint32_t y = 0; y < h; y++) {
		const uint8_t *above = &out[y * 2 * wide], *below = y + 1 < h ? above + 2 * wide : above;
		uint8_t *between = &out[(y * 2 + 1) * wide];
		for (size_t i = 0; i < wide; i++)
			between[i] = static_cast<uint8_t>((above[i] + below[i] + 1) >> 1);
	}
	return out;
}

struct Rect {
	uint32_t left = 0, top = 0, right = 0, bottom = 0;
	uint32_t Width() const { return right - left; }
	uint32_t Height() const { return bottom - top; }
	bool Touches(const Rect &o) const { return left < o.right && o.left < right && top < o.bottom && o.top < bottom; }
};

// Recognition time grows with the amount of text, so the frame is split into overlapping tiles that are read
// in parallel, and a tile whose pixels did not change keeps its previous text. When only a part of a tile changed,
// only that part is read, unless it shows words: those are judged together with everything around them.
class TiledReader {
	static constexpr uint32_t kCols = 2, kRows = 8, kOverlapX = 320, kOverlapY = 32;
	static constexpr uint32_t kMargin = 32; // recognition needs some space around text
	struct PlacedLine {
		TextLine words;
		Rect box;
	};
	struct Tile {
		OcrEngine engine = CreateEngine();
		std::vector<uint8_t> pixels;
		std::vector<PlacedLine> lines;
		uint32_t width = 0;
		bool patched = false; // has parts that were read on their own
	};
	std::vector<Tile> tiles{kCols * kRows};
	size_t refresh = 0, scans = 0;

	static std::vector<PlacedLine> Recognize(Tile &tile, const std::vector<uint8_t> &pixels, uint32_t width, const Rect &part)
	{
		const uint32_t w = part.Width(), h = part.Height();
		std::vector<uint8_t> cut;
		const bool whole = size_t(w) * h * 4 == pixels.size();
		if (!whole) {
			cut.resize(size_t(w) * h * 4);
			for (uint32_t y = 0; y < h; y++)
				memcpy(&cut[size_t(y) * w * 4], &pixels[(size_t(part.top + y) * width + part.left) * 4], size_t(w) * 4);
		}
		const auto result = tile.engine.RecognizeAsync(WrapPixels(Enlarge(whole ? pixels : cut, w, h).data(), w * 2, h * 2)).get();
		std::vector<PlacedLine> lines;
		for (const auto &line : result.Lines()) {
			PlacedLine placed;
			float left = 1e9f, top = 1e9f, right = 0, bottom = 0;
			for (const auto &word : line.Words()) {
				const auto box = word.BoundingRect();
				left = std::min(left, box.X), top = std::min(top, box.Y);
				right = std::max(right, box.X + box.Width), bottom = std::max(bottom, box.Y + box.Height);
				placed.words.emplace_back(word.Text());
			}
			if (placed.words.empty())
				continue;
			placed.box = {part.left + uint32_t(std::max(left, 0.0f) / 2), part.top + uint32_t(std::max(top, 0.0f) / 2),
				      part.left + uint32_t(right / 2) + 1, part.top + uint32_t(bottom / 2) + 1};
			lines.push_back(std::move(placed));
		}
		return lines;
	}

	// The changed parts, side by side, each widened until it cuts through no line that was read before.
	static std::vector<Rect> ChangedParts(const Tile &tile, const std::vector<uint8_t> &pixels, uint32_t width, uint32_t height)
	{
		constexpr uint32_t kStep = 16;
		struct Span {
			uint32_t top = UINT32_MAX, bottom = 0;
		};
		std::vector<Span> spans((width + kStep - 1) / kStep);
		for (uint32_t y = 0; y < height; y++) {
			const uint8_t *before = &tile.pixels[size_t(y) * width * 4], *after = &pixels[size_t(y) * width * 4];
			if (!memcmp(before, after, size_t(width) * 4))
				continue;
			for (uint32_t i = 0; i < spans.size(); i++) {
				const size_t x = size_t(i) * kStep * 4, n = size_t(std::min(kStep, width - i * kStep)) * 4;
				if (memcmp(before + x, after + x, n))
					spans[i] = {std::min(spans[i].top, y), y + 1};
			}
		}
		std::vector<Rect> parts;
		for (uint32_t i = 0; i < spans.size(); i++) {
			if (!spans[i].bottom)
				continue;
			const Rect part{i * kStep > kMargin ? i * kStep - kMargin : 0, spans[i].top > kMargin ? spans[i].top - kMargin : 0,
					std::min(width, (i + 1) * kStep + kMargin), std::min(height, spans[i].bottom + kMargin)};
			parts.push_back(part);
		}
		const auto absorb = [](Rect &part, const Rect &other) {
			const Rect joined{std::min(part.left, other.left), std::min(part.top, other.top), std::max(part.right, other.right),
					  std::max(part.bottom, other.bottom)};
			const bool grew = joined.Width() != part.Width() || joined.Height() != part.Height();
			part = joined;
			return grew;
		};
		for (bool grew = true; grew;) {
			grew = false;
			for (size_t i = 0; i < parts.size(); i++) {
				for (const PlacedLine &line : tile.lines)
					if (parts[i].Touches(line.box))
						grew |= absorb(parts[i], {line.box.left, line.box.top, std::min(width, line.box.right),
									  std::min(height, line.box.bottom)});
				for (size_t j = parts.size(); j-- > i + 1;) {
					if (!parts[i].Touches(parts[j]))
						continue;
					absorb(parts[i], parts[j]);
					parts.erase(parts.begin() + j);
					grew = true;
				}
			}
		}
		return parts;
	}

	// Numbers and picture noise cannot be part of a phrase or key; anything with letters can.
	static bool ShowsWords(const std::vector<PlacedLine> &lines)
	{
		for (const PlacedLine &line : lines)
			for (const auto &word : line.words)
				if (std::count_if(word.begin(), word.end(), [](wchar_t c) { return (c | 32) >= L'a' && (c | 32) <= L'z'; }) >= 3)
					return true;
		return false;
	}

	static void ReadTile(Tile &tile, const uint8_t *frame, uint32_t frameWidth, const Rect &area, bool whole)
	{
		const uint32_t w = area.Width(), h = area.Height();
		std::vector<uint8_t> pixels(size_t(w) * h * 4);
		for (uint32_t y = 0; y < h; y++)
			memcpy(&pixels[size_t(y) * w * 4], frame + (size_t(area.top + y) * frameWidth + area.left) * 4, size_t(w) * 4);
		const bool changed = pixels != tile.pixels;
		if (!changed && !whole)
			return;

		if (!whole && tile.width == w && tile.pixels.size() == pixels.size()) {
			const auto parts = ChangedParts(tile, pixels, w, h);
			size_t size = 0;
			for (const Rect &part : parts)
				size += size_t(part.Width()) * part.Height();
			if (size * 10 < size_t(w) * h * 7) {
				auto lines = std::move(tile.lines);
				tile.pixels.clear(); // stays empty if recognition throws, so stale text is never reused
				bool words = false;
				for (const Rect &part : parts) {
					auto found = Recognize(tile, pixels, w, part);
					if (words = ShowsWords(found); words)
						break;
					std::erase_if(lines, [&](const PlacedLine &line) { return part.Touches(line.box); });
					lines.insert(lines.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
				}
				if (!words) {
					tile.lines = std::move(lines);
					tile.pixels = std::move(pixels);
					tile.patched = true;
					return;
				}
			}
		}
		tile.pixels.clear();
		tile.lines = Recognize(tile, pixels, w, {0, 0, w, h});
		tile.pixels = std::move(pixels);
		tile.width = w;
		tile.patched = false;
	}

public:
	std::vector<std::vector<TextLine>> Read(const uint8_t *frame, uint32_t width, uint32_t height)
	{
		// Now and then one patched tile is read as a whole, so a small part that was misread does not stay that way.
		size_t whole = tiles.size();
		const bool due = ++scans % 3 == 0;
		for (size_t i = 0; due && i < tiles.size() && whole == tiles.size(); i++)
			if (tiles[(refresh + i) % tiles.size()].patched)
				whole = (refresh + i) % tiles.size();
		if (whole < tiles.size())
			refresh = whole + 1;

		std::vector<std::future<void>> pending;
		for (uint32_t i = 0; i < tiles.size(); i++) {
			const Rect area{width * (i % kCols) / kCols, height * (i / kCols) / kRows,
					std::min(width, width * (i % kCols + 1) / kCols + kOverlapX),
					std::min(height, height * (i / kCols + 1) / kRows + kOverlapY)};
			pending.push_back(std::async(std::launch::async, [this, i, frame, width, area, whole] {
				ReadTile(tiles[i], frame, width, area, i == whole);
			}));
		}
		std::exception_ptr failed;
		for (auto &task : pending) { // wait for all of them: they use the frame
			try {
				task.get();
			} catch (...) {
				failed = std::current_exception();
			}
		}
		if (failed)
			std::rethrow_exception(failed);

		// Rows of one column are joined, so a phrase written downwards stays in one piece.
		std::vector<std::vector<TextLine>> columns(kCols);
		for (size_t i = 0; i < tiles.size(); i++)
			for (const PlacedLine &line : tiles[i].lines)
				columns[i % kCols].push_back(line.words);
		return columns;
	}
};

struct WindowFindings {
	std::string rule; // block at once
	bool hint = false; // a web page about recovery phrases: judge the text more strictly, but do not block for the title
};

std::wstring ProcessNameOf(HWND window)
{
	DWORD pid = 0;
	GetWindowThreadProcessId(window, &pid);
	handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
	wchar_t path[MAX_PATH];
	DWORD size = MAX_PATH;
	if (!process || !QueryFullProcessImageNameW(process.get(), 0, path, &size))
		return {};
	const wchar_t *name = wcsrchr(path, L'\\');
	return name ? name + 1 : path;
}

WindowFindings CheckWindows()
{
	WindowFindings findings;
	EnumWindows(
		[](HWND window, LPARAM param) -> BOOL {
			wchar_t title[512];
			if (!IsWindowVisible(window) || IsIconic(window) || !GetWindowTextW(window, title, 512))
				return TRUE;
			if (DetectInWindowName(title).empty())
				return TRUE;
			auto &out = *reinterpret_cast<WindowFindings *>(param);
			if (IsWebPageTitle(ProcessNameOf(window), title)) {
				out.hint = true;
				return TRUE;
			}
			out.rule = "window-name";
			return FALSE;
		},
		reinterpret_cast<LPARAM>(&findings));
	if (!findings.rule.empty())
		return findings;

	handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
	PROCESSENTRY32W entry{sizeof(entry)};
	if (snapshot && Process32FirstW(snapshot.get(), &entry)) {
		do {
			if (!DetectInWindowName(entry.szExeFile).empty()) {
				findings.rule = "process-name";
				break;
			}
		} while (Process32NextW(snapshot.get(), &entry));
	}
	return findings;
}

void Answer(cloak_shared &shared, int verdict, const std::string &reason)
{
	shared.verdict = verdict;
	strncpy_s(shared.reason, reason.c_str(), _TRUNCATE);
	InterlockedExchange(&shared.state, CLOAK_SLOT_DONE);
}

int Serve(const wchar_t *mappingName, const wchar_t *eventName, DWORD appPid)
{
	handle app(OpenProcess(SYNCHRONIZE, FALSE, appPid));
	handle request(OpenEventW(SYNCHRONIZE, FALSE, eventName));
	handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName));
	if (!app || !request || !mapping)
		return 2;
	auto *shared = static_cast<cloak_shared *>(MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(cloak_shared)));
	if (!shared || shared->magic != CLOAK_PROTOCOL_MAGIC || shared->version != CLOAK_PROTOCOL_VERSION)
		return 3;

	TiledReader reader;
	HANDLE waits[] = {request.get(), app.get()};
	while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
		if (InterlockedCompareExchange(&shared->state, 0, 0) != CLOAK_SLOT_SUBMITTED)
			continue;
		try {
			const uint32_t width = shared->width, height = shared->height;
			if (!width || !height || width > CLOAK_MAX_WIDTH || height > CLOAK_MAX_HEIGHT)
				throw std::runtime_error("bad frame size");
			// Names of windows only matter while the scene shows windows.
			const WindowFindings windows = shared->captures_windows ? CheckWindows() : WindowFindings();
			std::string rule = windows.rule;
			if (rule.empty())
				rule = DetectInColumns(reader.Read(shared->pixels, width, height), windows.hint);
			Answer(*shared, rule.empty() ? CLOAK_VERDICT_CLEAN : CLOAK_VERDICT_DANGER, rule);
		} catch (...) {
			Answer(*shared, CLOAK_VERDICT_ERROR, "scanner-error");
		}
	}
	return 0;
}

int ScanImages(int count, wchar_t **paths)
{
	TiledReader reader;
	for (int i = 0; i < count; i++) {
		auto file = Windows::Storage::StorageFile::GetFileFromPathAsync(paths[i]).get();
		auto decoder = BitmapDecoder::CreateAsync(file.OpenReadAsync().get()).get();
		auto bitmap = decoder.GetSoftwareBitmapAsync(BitmapPixelFormat::Bgra8, BitmapAlphaMode::Premultiplied).get();
		Buffer pixels(bitmap.PixelWidth() * bitmap.PixelHeight() * 4);
		bitmap.CopyToBuffer(pixels);
		auto start = std::chrono::steady_clock::now();
		auto columns = reader.Read(pixels.data(), bitmap.PixelWidth(), bitmap.PixelHeight());
		std::string rule = DetectInColumns(columns, false);
		double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		size_t words = 0;
		SeedRun best;
		for (const auto &column : columns) {
			SeedRun run = FindSeedRun(column);
			if (run.score > best.score)
				best = run;
			for (const auto &line : column)
				words += line.size();
		}
		printf("%ls\t%s\t%.2f\t%.0f\t%zu\t", wcsrchr(paths[i], L'\\') ? wcsrchr(paths[i], L'\\') + 1 : paths[i],
		       rule.empty() ? "clean" : rule.c_str(), best.score, ms, words);
		for (const auto &word : best.words)
			printf("%s ", word.c_str());
		puts("");
	}
	return 0;
}

} // namespace

int wmain(int argc, wchar_t **argv)
{
	init_apartment();
	try {
		if (argc == 5 && !wcscmp(argv[1], L"--serve"))
			return Serve(argv[2], argv[3], wcstoul(argv[4], nullptr, 10));
		if (argc >= 3 && !wcscmp(argv[1], L"--image"))
			return ScanImages(argc - 2, argv + 2);
		if (argc == 2 && !wcscmp(argv[1], L"--windows")) {
			const WindowFindings windows = CheckWindows();
			puts(!windows.rule.empty() ? windows.rule.c_str() : windows.hint ? "hint" : "clean");
			return 0;
		}
	} catch (const hresult_error &e) {
		fprintf(stderr, "error: %ls\n", e.message().c_str());
		return 1;
	} catch (const std::exception &e) {
		fprintf(stderr, "error: %s\n", e.what());
		return 1;
	}
	fputs("usage: castcloak-scan --serve <mapping> <event> <pid> | --image <png>... | --windows\n", stderr);
	return 64;
}
