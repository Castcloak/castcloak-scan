#include "detect.hpp"
#include "bip39_words.hpp"

#include <algorithm>
#include <array>
#include <cwctype>
#include <set>

namespace {

// BIP39 words that trading screens, menus and prose use all the time. They count for little on their own.
constexpr std::string_view kCommon[] = {
	"about",  "all",    "amount",  "asset", "all",    "always", "buyer",  "can",    "cancel", "coin",   "cross",
	"crypto", "day",    "deposit", "end",   "exchange", "file",  "find",   "first",  "follow", "from",   "fund",
	"gas",    "half",   "have",    "help",  "high",   "hold",   "home",   "hour",   "into",   "just",   "key",
	"know",   "leader", "like",    "limit", "live",   "long",   "margin", "market", "make",   "minute", "more",
	"much",   "must",   "network", "news",  "next",   "note",   "now",    "one",    "only",   "open",   "option",
	"order",  "other",  "price",   "profit", "public", "rate",  "ready",  "side",   "stock",  "swap",   "that",
	"then",   "there",  "they",    "this",  "time",   "token",  "top",    "total",  "trade",  "type",   "update",
	"use",    "view",   "volume",  "wallet", "week",  "what",   "when",   "will",   "with",   "you",    "code",
	"window", "video",  "you",     "very",  "way",    "above",  "add",    "also",   "any",    "before", "between",
	"both",   "change", "chat",    "each",  "example", "good",  "list",   "need",   "number", "set",    "such",
	"system", "than",   "tool",    "under", "used",   "user",   "want",   "where",  "work",   "main",   "display",
	"sell", "square", "transfer", "trigger", "earn", "cart", "media", "member", "void", "left", "leave", "state",
	"color", "custom", "icon", "mouse", "true", "pause", "play", "process", "filter", "space", "width", "begin",
	"alert",  "sort",   "spot",    "stay",  "risk",   "report", "over",   "source", "scene",  "audio",  "control"};

// Glue words of ordinary sentences. None of them is in the BIP39 list.
constexpr std::string_view kFunctionWords[] = {"the", "of",  "to",  "and", "in",  "is",   "it",   "as",  "be",    "by",
					       "for", "an",  "or",  "are", "was", "if",   "on",   "at",  "which", "not",
					       "has", "had", "its", "we",  "he",  "she",  "your", "our", "been",  "were",
					       "no",  "so",  "but", "do",  "does", "their", "these", "may", "would", "my"};

constexpr double kExact = 1.0, kNear = 0.4, kCommonHit = 0.1, kOther = -0.8, kFunctionWord = -2.0, kNonLatin = -0.3;
constexpr double kThreshold = 4.6, kThresholdWithContext = 3.0;
constexpr size_t kMinDistinct = 4;

bool Within1Edit(std::string_view a, std::string_view b)
{
	if (a.size() > b.size())
		std::swap(a, b);
	if (b.size() - a.size() > 1)
		return false;
	size_t i = 0;
	while (i < a.size() && a[i] == b[i])
		i++;
	return a.size() == b.size() ? a.substr(std::min(i + 1, a.size())) == b.substr(std::min(i + 1, b.size()))
				    : a.substr(i) == b.substr(i + 1);
}

const std::string_view *FindWord(std::string_view word, bool &exact)
{
	auto it = std::lower_bound(std::begin(kBip39), std::end(kBip39), word);
	exact = it != std::end(kBip39) && *it == word;
	if (exact)
		return it;
	if (word.size() < 4)
		return nullptr;
	// Plurals and past tenses of listed words are ordinary English, not misread seed words.
	for (std::string_view suffix : {"s", "d", "ed", "es", "ing", "er", "ly"})
		if (word.size() > suffix.size() + 2 && word.ends_with(suffix) &&
		    std::binary_search(std::begin(kBip39), std::end(kBip39), word.substr(0, word.size() - suffix.size())))
			return nullptr;
	for (const auto &candidate : kBip39)
		if (candidate.size() >= 4 && Within1Edit(word, candidate))
			return &candidate;
	return nullptr;
}

bool IsCommon(std::string_view word)
{
	return std::find(std::begin(kCommon), std::end(kCommon), word) != std::end(kCommon);
}

// Lowercase with every separator removed, so "Recovery-Key", "recovery key" and "복 구 키" compare equal.
std::wstring Squash(std::wstring_view text)
{
	std::wstring out;
	for (wchar_t c : text)
		if (iswalnum(c))
			out += static_cast<wchar_t>(towlower(c));
	return out;
}

template<size_t N> bool ContainsAny(const std::wstring &text, const std::array<std::wstring_view, N> &needles)
{
	return std::any_of(needles.begin(), needles.end(),
			   [&](std::wstring_view n) { return text.find(n) != std::wstring::npos; });
}

constexpr std::array<std::wstring_view, 27> kSecretNames = {
	L"recoverykey", L"recoveryphrase", L"recoverycode", L"seedphrase", L"seedkey",    L"seedword",   L"mnemonic",
	L"privatekey",  L"backupphrase",   L"backupcode",   L"secretkey",  L"secretphrase", L"walletbackup", L"apisecret",
	L"복구키",      L"복구구문",       L"복구문구",     L"복구코드",   L"복구단어",   L"시드문구",   L"시드구문",
	L"시드키",      L"니모닉",         L"개인키",       L"비밀키",     L"프라이빗키", L"백업코드"};

constexpr std::array<std::wstring_view, 8> kKeyContext = {L"privatekey", L"secretkey", L"apisecret", L"apikey",
							  L"개인키",     L"비밀키",    L"시크릿키",  L"프라이빗키"};

// OCR often splits one long key into pieces, so neighbouring pieces on a line are tried joined as well.
std::string DetectKeys(const std::vector<TextLine> &lines, bool keyContext)
{
	for (const auto &line : lines) {
		for (size_t first = 0; first < line.size(); first++) {
			std::wstring token;
			for (size_t last = first; last < line.size() && last < first + 4; last++) {
				for (wchar_t c : line[last])
					if (c < 128 && (iswalnum(c) || c == L'_' || c == L'-'))
						token += c;
				if (token.size() >= 100 && (token.rfind(L"xprv", 0) == 0 || token.rfind(L"zprv", 0) == 0))
					return "wallet-private-key";
				bool digit = std::any_of(token.begin(), token.end(), iswdigit);
				bool alpha = std::any_of(token.begin(), token.end(), iswalpha);
				bool mixed = digit && std::any_of(token.begin(), token.end(), iswupper) &&
					     std::any_of(token.begin(), token.end(), iswlower);
				// WIF keys have 51 or 52 characters; a little slack covers characters lost by recognition.
				// Hex strings such as transaction hashes never have this many letters past F.
				const auto pastHex = std::count_if(token.begin(), token.end(), [](wchar_t c) {
					return iswalpha(c) && towlower(c) > L'f';
				});
				if (mixed && pastHex >= 12 && token.size() >= 47 && token.size() <= 54 && wcschr(L"5KL", token[0]))
					return "wallet-private-key";
				if (keyContext && token.size() >= 32 && digit && alpha)
					return "private-or-api-key";
			}
		}
	}
	return {};
}

} // namespace

SeedRun FindSeedRun(const std::vector<TextLine> &lines)
{
	SeedRun best;
	double score = 0;
	std::set<std::string_view> seen;
	auto step = [&](double delta, const std::string_view *word) {
		score += delta;
		if (score <= 0) {
			score = 0;
			seen.clear();
			return;
		}
		if (word)
			seen.insert(*word);
		if (seen.size() >= kMinDistinct && score > best.score)
			best = {score, {seen.begin(), seen.end()}};
	};
	for (const auto &line : lines) {
		for (const auto &raw : line) {
			std::string word;
			bool latin = true;
			auto flush = [&] {
				if (word.size() >= 2) {
					bool exact;
					const auto *match = FindWord(word, exact);
					if (std::find(std::begin(kFunctionWords), std::end(kFunctionWords), word) !=
					    std::end(kFunctionWords))
						step(kFunctionWord, nullptr);
					else if (!match)
						step(kOther, nullptr);
					else if (IsCommon(*match))
						step(kCommonHit, nullptr);
					else if (seen.count(*match))
						step(0, nullptr);
					else
						step(exact ? kExact : kNear, match);
				}
				word.clear();
			};
			for (wchar_t c : raw) {
				if (c < 128 && iswalpha(c)) {
					word += static_cast<char>(towlower(c));
				} else {
					latin = latin && c < 128;
					flush();
				}
			}
			flush();
			if (!latin)
				step(kNonLatin, nullptr);
		}
	}
	return best;
}

std::string DetectInColumns(const std::vector<std::vector<TextLine>> &columns, bool hint)
{
	std::wstring page;
	for (const auto &column : columns)
		for (const auto &line : column)
			for (const auto &word : line)
				page += Squash(word);
	const double threshold = hint || ContainsAny(page, kSecretNames) ? kThresholdWithContext : kThreshold;
	const bool keyContext = ContainsAny(page, kKeyContext);

	for (const auto &column : columns) {
		if (FindSeedRun(column).score >= threshold)
			return "seed-phrase";
		std::string key = DetectKeys(column, keyContext);
		if (!key.empty())
			return key;
	}
	return {};
}

std::string DetectInWindowName(std::wstring_view title)
{
	return ContainsAny(Squash(title), kSecretNames) ? "window-name" : std::string();
}

bool IsWebPageTitle(std::wstring_view process, std::wstring_view title)
{
	auto lower = [](std::wstring_view in) {
		std::wstring out(in);
		std::transform(out.begin(), out.end(), out.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
		return out;
	};
	static constexpr std::wstring_view browsers[] = {L"chrome.exe", L"msedge.exe",  L"whale.exe",   L"firefox.exe",
							 L"brave.exe",  L"vivaldi.exe", L"opera.exe", L"arc.exe"};
	static constexpr std::wstring_view files[] = {L".txt", L".pdf", L".png",  L".jpg", L".jpeg", L".webp", L".md",
						      L".csv", L".json", L".html", L".doc", L".docx", L".heic", L".rtf"};
	const std::wstring name = lower(process), text = lower(title);
	if (std::find(std::begin(browsers), std::end(browsers), name) == std::end(browsers))
		return false;
	return std::none_of(std::begin(files), std::end(files),
			    [&](std::wstring_view ext) { return text.find(ext) != std::wstring::npos; });
}
