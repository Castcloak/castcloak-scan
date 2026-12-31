// Pure detection rules: no OS calls, so they can be tested without a screen.
#pragma once
#include <string>
#include <string_view>
#include <vector>

using TextLine = std::vector<std::wstring>; // words of one line, in reading order

// Returns the name of the matched rule, or an empty string when nothing matched.
std::string DetectInColumns(const std::vector<std::vector<TextLine>> &columns, bool hint);
std::string DetectInWindowName(std::wstring_view title);
// Browser tabs are named after the page, so a video about recovery phrases is not a sign of one. A file opened in a
// browser is.
bool IsWebPageTitle(std::wstring_view process, std::wstring_view title);

// Highest-scoring contiguous run of words. Prose and menus drift down, a seed phrase climbs.
// The words are only for tests with synthetic input. Never log them in service mode.
struct SeedRun {
	double score = 0;
	std::vector<std::string> words;
};
SeedRun FindSeedRun(const std::vector<TextLine> &lines);
