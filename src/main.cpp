// veilcast-scan: decides whether one frame is safe to broadcast. Runs offline and never writes what it reads.
//   veilcast-scan --serve <mapping> <request-event> <app-pid>
//   veilcast-scan --image <png>...      print verdicts for files (testing)
//   veilcast-scan --windows             print whether any open window or process name matches (testing)
#include "detect.hpp"
#include "veil-guard-protocol.h"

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

// Recognition time grows with the amount of text, so the frame is split into overlapping tiles that are read
// in parallel, and a tile whose pixels did not change keeps its previous text.
class TiledReader {
	static constexpr uint32_t kCols = 2, kRows = 8, kOverlapX = 320, kOverlapY = 32;
	struct Tile {
		OcrEngine engine = CreateEngine();
		std::vector<uint8_t> pixels;
		std::vector<TextLine> lines;
	};
	std::vector<Tile> tiles{kCols * kRows};

public:
	int lastRead = 0;

	std::vector<std::vector<TextLine>> Read(const uint8_t *frame, uint32_t width, uint32_t height)
	{
		struct Pending {
			Tile *tile;
			std::vector<uint8_t> pixels;
			Windows::Foundation::IAsyncOperation<OcrResult> result;
		};
		std::vector<Pending> pending;
		for (uint32_t i = 0; i < tiles.size(); i++) {
			const uint32_t left = width * (i % kCols) / kCols, top = height * (i / kCols) / kRows;
			const uint32_t right = std::min(width, width * (i % kCols + 1) / kCols + kOverlapX);
			const uint32_t bottom = std::min(height, height * (i / kCols + 1) / kRows + kOverlapY);
			const uint32_t w = right - left, h = bottom - top;
			std::vector<uint8_t> pixels(size_t(w) * h * 4);
			for (uint32_t y = 0; y < h; y++)
				memcpy(&pixels[size_t(y) * w * 4], frame + (size_t(top + y) * width + left) * 4, size_t(w) * 4);
			if (pixels == tiles[i].pixels)
				continue;
			tiles[i].pixels.clear(); // stays empty if recognition throws, so stale text is never reused
			auto result = tiles[i].engine.RecognizeAsync(WrapPixels(Enlarge(pixels, w, h).data(), w * 2, h * 2));
			pending.push_back({&tiles[i], std::move(pixels), result});
		}
		for (auto &p : pending) {
			std::vector<TextLine> lines;
			for (const auto &line : p.result.get().Lines()) {
				TextLine words;
				for (const auto &word : line.Words())
					words.emplace_back(word.Text());
				lines.push_back(std::move(words));
			}
			p.tile->lines = std::move(lines);
			p.tile->pixels = std::move(p.pixels);
		}
		lastRead = static_cast<int>(pending.size());
		// Rows of one column are joined, so a phrase written downwards stays in one piece.
		std::vector<std::vector<TextLine>> columns(kCols);
		for (size_t i = 0; i < tiles.size(); i++)
			columns[i % kCols].insert(columns[i % kCols].end(), tiles[i].lines.begin(), tiles[i].lines.end());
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

void Answer(veil_shared &shared, int verdict, const std::string &reason)
{
	shared.verdict = verdict;
	strncpy_s(shared.reason, reason.c_str(), _TRUNCATE);
	InterlockedExchange(&shared.state, VEIL_SLOT_DONE);
}

int Serve(const wchar_t *mappingName, const wchar_t *eventName, DWORD appPid)
{
	handle app(OpenProcess(SYNCHRONIZE, FALSE, appPid));
	handle request(OpenEventW(SYNCHRONIZE, FALSE, eventName));
	handle mapping(OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName));
	if (!app || !request || !mapping)
		return 2;
	auto *shared = static_cast<veil_shared *>(MapViewOfFile(mapping.get(), FILE_MAP_ALL_ACCESS, 0, 0, sizeof(veil_shared)));
	if (!shared || shared->magic != VEIL_PROTOCOL_MAGIC || shared->version != VEIL_PROTOCOL_VERSION)
		return 3;

	TiledReader reader;
	HANDLE waits[] = {request.get(), app.get()};
	while (WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0) {
		if (InterlockedCompareExchange(&shared->state, 0, 0) != VEIL_SLOT_SUBMITTED)
			continue;
		try {
			const uint32_t width = shared->width, height = shared->height;
			if (!width || !height || width > VEIL_MAX_WIDTH || height > VEIL_MAX_HEIGHT)
				throw std::runtime_error("bad frame size");
			// Names of windows only matter while the scene shows windows.
			const WindowFindings windows = shared->captures_windows ? CheckWindows() : WindowFindings();
			std::string rule = windows.rule;
			if (rule.empty())
				rule = DetectInColumns(reader.Read(shared->pixels, width, height), windows.hint);
			Answer(*shared, rule.empty() ? VEIL_VERDICT_CLEAN : VEIL_VERDICT_DANGER, rule);
		} catch (...) {
			Answer(*shared, VEIL_VERDICT_ERROR, "scanner-error");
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
	fputs("usage: veilcast-scan --serve <mapping> <event> <pid> | --image <png>... | --windows\n", stderr);
	return 64;
}
