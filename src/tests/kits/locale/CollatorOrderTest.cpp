/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	BCollator::Compare() reads UTF-8 directly. This checks that the order is
	that of the strings converted to UTF-16: for file names, for random text in
	several scripts, and for bytes that are not valid UTF-8, with all strengths,
	with and without numeric sorting. Then it measures.

	Exit status 0 when the results were the same, 1 otherwise.
*/


#include <unicode/uversion.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include <Collator.h>
#include <OS.h>
#include <String.h>

#include <unicode/coll.h>
#include <unicode/unistr.h>


static status_t
watchdog(void*)
{
	snooze(120000000);
	printf("FAIL: still running after two minutes\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


static void
append_char(BString& string, uint32 c)
{
	if (c < 0x80)
		string << (char)c;
	else if (c < 0x800) {
		string << (char)(0xc0 | (c >> 6)) << (char)(0x80 | (c & 0x3f));
	} else if (c < 0x10000) {
		string << (char)(0xe0 | (c >> 12)) << (char)(0x80 | ((c >> 6) & 0x3f))
			<< (char)(0x80 | (c & 0x3f));
	} else {
		string << (char)(0xf0 | (c >> 18)) << (char)(0x80 | ((c >> 12) & 0x3f))
			<< (char)(0x80 | ((c >> 6) & 0x3f)) << (char)(0x80 | (c & 0x3f));
	}
}


static BString
random_string()
{
	static const uint32 kStarts[] = { ' ', '0', 'A', 'a', 'a', 0xc0, 0xe0,
		0x300, 0x3b1, 0x430, 0x5d0, 0x627, 0xe01, 0x1100, 0x3042, 0x4e00,
		0xac00, 0xd7f0, 0xe000, 0xff01, 0x1f600, 0x2f800, 0x10fff0 };
	static const char* const kParts[] = { "File", "file ", "10", "9", "007",
		".txt", "-", "_", " copy", "\xc3\xa9", "e\xcc\x81", "ss", "\xc3\x9f",
		"ae", "\xc3\xa6" };

	BString string;
	int32 length = rand() % 8;
	int32 mode = rand() % 4;
	for (int32 i = 0; i < length; i++) {
		switch (mode) {
			case 0:
				string << kParts[rand() % B_COUNT_OF(kParts)];
				break;
			case 1:
			case 2:
				append_char(string, kStarts[rand() % B_COUNT_OF(kStarts)]
					+ rand() % 16);
				break;
			case 3:
				// any bytes at all, or a character with its end cut off
				if (rand() % 2 == 0)
					string << (char)(1 + rand() % 255);
				else {
					append_char(string, kStarts[rand() % B_COUNT_OF(kStarts)]);
					if (string.Length() > 1)
						string.Truncate(string.Length() - 1, false);
				}
				break;
		}
	}
	return string;
}


static int
sign(int value)
{
	return value < 0 ? -1 : (value > 0 ? 1 : 0);
}


static void
print_bytes(const BString& string)
{
	for (int32 i = 0; i < string.Length(); i++)
		printf(" %02x", (uint8)string.ByteAt(i));
}


struct CollatorLess {
	CollatorLess(const BCollator& collator)
		:
		fCollator(collator)
	{
	}

	bool operator()(const BString& a, const BString& b) const
	{
		return fCollator.Compare(a.String(), b.String()) < 0;
	}

	const BCollator& fCollator;
};


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));
	srand(4711);

	static const struct {
		int8							ours;
		icu::Collator::ECollationStrength icus;
	} kStrengths[] = {
		{ B_COLLATE_PRIMARY, icu::Collator::PRIMARY },
		{ B_COLLATE_SECONDARY, icu::Collator::SECONDARY },
		{ B_COLLATE_TERTIARY, icu::Collator::TERTIARY },
		{ B_COLLATE_QUATERNARY, icu::Collator::QUATERNARY },
		{ B_COLLATE_IDENTICAL, icu::Collator::IDENTICAL }
	};
	static const char* const kLocales[] = { "en", "de", "sv", "ja", "fr_CA" };

	int32 checks = 0;
	int32 failures = 0;
	for (size_t l = 0; l < B_COUNT_OF(kLocales); l++) {
		for (size_t s = 0; s < B_COUNT_OF(kStrengths); s++) {
			for (int numeric = 0; numeric < 2; numeric++) {
				BCollator collator(kLocales[l], kStrengths[s].ours, false);
				collator.SetNumericSorting(numeric != 0);
				UErrorCode error = U_ZERO_ERROR;
				icu::Collator* reference
					= icu::Collator::createInstance(kLocales[l], error);
				reference->setStrength(kStrengths[s].icus);
				reference->setAttribute(UCOL_NUMERIC_COLLATION,
					numeric != 0 ? UCOL_ON : UCOL_OFF, error);

				for (int32 i = 0; i < 6000; i++) {
					BString a = random_string();
					BString b = rand() % 4 == 0 ? a : random_string();
					if (rand() % 3 == 0)
						b << random_string();
					int result = collator.Compare(a.String(), b.String());
					error = U_ZERO_ERROR;
					int wanted = reference->compare(
						icu::UnicodeString(a.String()),
						icu::UnicodeString(b.String()), error);
					checks++;
					if (sign(result) != sign(wanted) && ++failures <= 10) {
						printf("FAIL: %s, strength %d, numeric %d: %d instead "
							"of %d for", kLocales[l], kStrengths[s].ours,
							numeric, result, wanted);
						print_bytes(a);
						printf(" |");
						print_bytes(b);
						printf("\n");
					}
				}
				delete reference;
			}
		}
	}
	printf("%" B_PRId32 " comparisons, %" B_PRId32 " different\n", checks,
		failures);

	std::vector<BString> names;
	for (int32 i = 0; i < 10000; i++) {
		BString name;
		name.SetToFormat("%s file %d.%s", i % 3 == 0 ? "Some" : "another",
			rand() % 100000, i % 2 == 0 ? "txt" : "jpeg");
		names.push_back(name);
	}
	BCollator collator("en", B_COLLATE_TERTIARY, false);
	collator.SetNumericSorting(true);
	bigtime_t start = system_time();
	std::stable_sort(names.begin(), names.end(), CollatorLess(collator));
	printf("sorting 10000 names: %.1f ms\n", (system_time() - start) / 1000.0);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return failures == 0 ? 0 : 1;
}
