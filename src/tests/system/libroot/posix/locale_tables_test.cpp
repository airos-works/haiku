/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	libroot has tables of its own for what most programs need from a locale, so
	that they run without ICU (see LazyLocaleBackend). This compares its answers
	with those of the ICU backend, which has to give the same ones.

	With --generate it writes the tables instead: UTF8CtypeTables.h and
	LocaleTables.h of src/system/libroot/posix/locale, into the current
	directory. That is to be done when the system gets a new version of ICU and
	this test fails because of it.
*/


#include <ctype.h>
#include <dlfcn.h>
#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <image.h>
#include <OS.h>

#include <unicode/ucol.h>
#include <unicode/uchar.h>
#include <unicode/uloc.h>
#include <unicode/uset.h>
#include <unicode/ustring.h>
#include <unicode/uvernum.h>

#include <LocaleBackend.h>


using BPrivate::Libroot::LocaleBackend;
using BPrivate::Libroot::LocaleDataBridge;


static const uint32 kCharCount = 0x110000;
static const unsigned short kClasses[] = { _ISblank, _IScntrl, _ISpunct,
	_ISalnum, _ISupper, _ISlower, _ISalpha, _ISdigit, _ISxdigit, _ISspace,
	_ISprint, _ISgraph };

static LocaleBackend* sICU;
static LocaleDataBridge* sBridge;
static int sFailures;


#define CHECK(condition, format...) \
	do { \
		if (!(condition)) { \
			if (sFailures++ < 20) { \
				printf("FAILED: "); \
				printf(format); \
				printf("\n"); \
			} \
		} \
	} while (false)


static bool
load_icu_backend()
{
	void* handle = dlopen("libroot-addon-icu.so", RTLD_LAZY);
	if (handle == NULL)
		return false;
	LocaleBackend* (*create)()
		= (LocaleBackend* (*)())dlsym(handle, "CreateInstance");
	if (create == NULL)
		return false;
	sICU = create();
	sBridge = new LocaleDataBridge(false);
	sICU->Initialize(sBridge);
	return true;
}


// #pragma mark - what there is


static std::vector<std::string>
languages()
{
	std::vector<std::string> list;
	for (char a = 'a'; a <= 'z'; a++) {
		for (char b = 'a'; b <= 'z'; b++) {
			const char name[] = { a, b, '\0' };
			if (sICU->SetLocale(LC_MESSAGES, name) != NULL)
				list.push_back(name);
		}
	}
	return list;
}


/*!	The languages, also with a country, ICU has data about. What it says for
	others depends on its default locale, which is that of the environment.
*/
static std::vector<std::string>
locales()
{
	std::vector<std::string> list;
	for (int32_t i = 0; i < uloc_countAvailable(); i++) {
		const char* name = uloc_getAvailable(i);
		if (strlen(name) == 2 || (strlen(name) == 5 && name[2] == '_'))
			list.push_back(name);
	}
	std::sort(list.begin(), list.end());
	return list;
}


/*!	Whether ASCII strings sort in \a language as in ICU's root locale. */
static bool
has_plain_collation(const char* language, UCollator* root)
{
	// ICU doesn't have data for every language it has the name of.
	bool available = false;
	for (int32_t i = 0; i < uloc_countAvailable(); i++) {
		if (strcmp(uloc_getAvailable(i), language) == 0)
			available = true;
	}
	if (!available)
		return false;

	UErrorCode error = U_ZERO_ERROR;
	UCollator* collator = ucol_open(language, &error);
	if (U_FAILURE(error))
		return false;

	static const UColAttribute kAttributes[] = { UCOL_ALTERNATE_HANDLING,
		UCOL_CASE_FIRST, UCOL_CASE_LEVEL, UCOL_STRENGTH,
		UCOL_NUMERIC_COLLATION };
	bool plain = true;
	for (size_t i = 0; i < B_COUNT_OF(kAttributes); i++) {
		plain &= ucol_getAttribute(collator, kAttributes[i], &error)
			== ucol_getAttribute(root, kAttributes[i], &error);
	}

	// Does it say anything about an ASCII character or sequence?
	USet* tailored = ucol_getTailoredSet(collator, &error);
	for (int32_t i = 0; i < uset_getItemCount(tailored); i++) {
		UChar32 start;
		UChar32 end;
		UChar string[64];
		int32_t length = uset_getItem(tailored, i, &start, &end, string, 64,
			&error);
		if (length == 0)
			plain &= start >= 0x80;
		else {
			bool ascii = true;
			for (int32_t j = 0; j < length; j++)
				ascii &= string[j] < 0x80;
			plain &= !ascii;
		}
	}
	uset_close(tailored);

	// It may also have reordered groups of characters.
	for (UChar a = 1; plain && a < 0x80; a++) {
		for (UChar b = 1; b < 0x80; b++) {
			plain &= ucol_strcoll(collator, &a, 1, &b, 1)
				== ucol_strcoll(root, &a, 1, &b, 1);
		}
	}
	ucol_close(collator);
	return plain && U_SUCCESS(error);
}


// #pragma mark - the generator


struct Properties {
	unsigned short	classes;
	int32			toLower;
	int32			toUpper;

	bool operator<(const Properties& other) const
	{
		if (classes != other.classes)
			return classes < other.classes;
		if (toLower != other.toLower)
			return toLower < other.toLower;
		return toUpper < other.toUpper;
	}
};


static Properties
icu_properties(wint_t c)
{
	Properties properties = {};
	for (size_t i = 0; i < B_COUNT_OF(kClasses); i++) {
		if (sICU->IsWCType(c, kClasses[i]))
			properties.classes |= kClasses[i];
	}
	wint_t result = c;
	sICU->ToWCTrans(c, _ISlower, result);
	properties.toLower = (int32)result - (int32)c;
	result = c;
	sICU->ToWCTrans(c, _ISupper, result);
	properties.toUpper = (int32)result - (int32)c;
	return properties;
}


template<typename Container>
static void
write_array(FILE* file, const char* type, const char* name,
	const Container& values)
{
	fprintf(file, "static const %s %s[%zu] = {", type, name, values.size());
	int column = 100;
	for (size_t i = 0; i < values.size(); i++) {
		char text[16];
		int length = snprintf(text, sizeof(text), "%d,", (int)values[i]);
		if (column + length > 74) {
			fprintf(file, "\n\t%s", text);
			column = length;
		} else
			column += fprintf(file, " %s", text);
	}
	fprintf(file, "\n};\n\n\n");
}


/*!	Cuts \a values into blocks, puts the different ones into \a blocks, and
	returns the index of each one's.
*/
static std::vector<int>
make_blocks(const std::vector<int>& values, size_t blockSize,
	std::vector<int>& blocks)
{
	std::map<std::vector<int>, int> known;
	std::vector<int> index;
	for (size_t i = 0; i < values.size(); i += blockSize) {
		std::vector<int> block(values.begin() + i,
			values.begin() + i + blockSize);
		if (known.find(block) == known.end()) {
			known.insert(std::make_pair(block, (int)known.size()));
			blocks.insert(blocks.end(), block.begin(), block.end());
		}
		index.push_back(known[block]);
	}
	return index;
}


static const char* kFileHeader
	= "/*\n"
	" * Copyright 2026, Haiku, Inc. All rights reserved.\n"
	" * Distributed under the terms of the MIT License.\n"
	" *\n"
	" * Generated by locale_tables_test --generate with ICU %s: do not edit.\n"
	" */\n"
	"#ifndef %s\n"
	"#define %s\n\n\n"
	"namespace BPrivate {\n"
	"namespace Libroot {\n\n\n";
static const char* kFileFooter
	= "}\t// namespace Libroot\n"
	"}\t// namespace BPrivate\n\n\n"
	"#endif\t// %s\n";


static void
generate_ctype()
{
	FILE* file = fopen("UTF8CtypeTables.h", "w");
	fprintf(file, kFileHeader, U_ICU_VERSION, "_UTF8_CTYPE_TABLES_H",
		"_UTF8_CTYPE_TABLES_H");

	std::map<Properties, int> known;
	std::vector<Properties> list;
	std::vector<int> chars;

	// the first entry is for what is not a character
	list.push_back(icu_properties(kCharCount));
	known[list[0]] = 0;
	for (uint32 c = 0; c < kCharCount; c++) {
		Properties properties = icu_properties(c);
		if (known.find(properties) == known.end()) {
			known.insert(std::make_pair(properties, (int)list.size()));
			list.push_back(properties);
		}
		chars.push_back(known[properties]);
	}

	fprintf(file, "struct CharProperties {\n"
		"\tunsigned short\tclasses;\n"
		"\t\t// _ISalpha, ...\n"
		"\tint32\t\t\ttoLower;\n"
		"\tint32\t\t\ttoUpper;\n"
		"\t\t// what to add for the other case\n"
		"};\n\n\n");
	fprintf(file, "static const CharProperties kCharProperties[%zu] = {\n",
		list.size());
	for (size_t i = 0; i < list.size(); i++) {
		fprintf(file, "\t{ 0x%04x, %d, %d },\n", list[i].classes,
			(int)list[i].toLower, (int)list[i].toUpper);
	}
	fprintf(file, "};\n\n\n");

	std::vector<int> level3;
	std::vector<int> index = make_blocks(chars, 128, level3);
	std::vector<int> level2;
	std::vector<int> level1 = make_blocks(index, 32, level2);

	fprintf(file, "// The properties of a character: bits 12 and up of it are "
		"the index into the\n// first table, whose value and bits 7 to 11 "
		"are that into the second, and so on.\n");
	write_array(file, "uint8", "kCharIndex1", level1);
	write_array(file, *std::max_element(level2.begin(), level2.end()) > 255
		? "uint16" : "uint8", "kCharIndex2", level2);
	write_array(file, list.size() > 256 ? "uint16" : "uint8", "kCharIndex3",
		level3);

	// the table for single bytes
	sICU->SetLocale(LC_CTYPE, "en_US.UTF-8");
	const unsigned short* classInfo = *sBridge->ctypeDataBridge
		.addrOfClassInfoTable - 128;
	fprintf(file, "// The classes of the bytes -128 to 255: those that aren't "
		"ASCII are not a character.\n"
		"extern const unsigned short gUTF8ClassInfo[384] = {");
	for (int i = 0; i < 384; i++)
		fprintf(file, "%s0x%04x,", i % 8 == 0 ? "\n\t" : " ", classInfo[i]);
	fprintf(file, "\n};\n\n\n");
	for (int i = 0; i < 384; i++) {
		if ((*sBridge->ctypeDataBridge.addrOfToLowerTable)[i - 128]
				!= sBridge->ctypeDataBridge.posixToLowerMap[i]
			|| (*sBridge->ctypeDataBridge.addrOfToUpperTable)[i - 128]
				!= sBridge->ctypeDataBridge.posixToUpperMap[i]) {
			printf("byte %d: case differs from POSIX\n", i - 128);
			exit(1);
		}
	}
	fprintf(file, kFileFooter, "_UTF8_CTYPE_TABLES_H");
	fclose(file);
	printf("%zu kinds of characters, index %zu + %zu + %zu\n", list.size(),
		level1.size(), level2.size(), level3.size());
}


static std::string sStrings;


static int
string_offset(const char* string)
{
	std::string terminated(string, strlen(string) + 1);
	size_t position = sStrings.find(terminated);
	if (position == std::string::npos) {
		position = sStrings.size();
		sStrings += terminated;
	}
	return position;
}


static std::string
row(const int* values, int count)
{
	std::string result = "\t{ ";
	for (int i = 0; i < count; i++) {
		char text[16];
		snprintf(text, sizeof(text), i == 0 ? "%d" : ", %d", values[i]);
		result += text;
	}
	return result;
}


static int
row_index(std::vector<std::string>& rows, const std::string& row)
{
	size_t index = std::find(rows.begin(), rows.end(), row) - rows.begin();
	if (index == rows.size())
		rows.push_back(row);
	return index;
}


static void
write_rows(FILE* file, const char* type, const char* name,
	const std::vector<std::string>& rows)
{
	fprintf(file, "static const %s %s[%zu] = {\n", type, name, rows.size());
	for (size_t i = 0; i < rows.size(); i++)
		fprintf(file, "%s },\n", rows[i].c_str());
	fprintf(file, "};\n\n\n");
}


static void
generate_locales()
{
	FILE* file = fopen("LocaleTables.h", "w");
	fprintf(file, kFileHeader, U_ICU_VERSION, "_LOCALE_TABLES_H",
		"_LOCALE_TABLES_H");

	UErrorCode error = U_ZERO_ERROR;
	UCollator* root = ucol_open("", &error);

	fprintf(file, "struct LanguageEntry {\n"
		"\tchar\tname[2];\n"
		"\tbool\tplainCollation;\n"
		"\t\t// ASCII strings sort as kASCIICollationOrder says\n"
		"};\n\n\n");
	std::vector<std::string> rows;
	std::vector<std::string> names = languages();
	for (size_t i = 0; i < names.size(); i++) {
		rows.push_back(std::string("\t{ { '") + names[i][0] + "', '"
			+ names[i][1] + "' }, "
			+ (has_plain_collation(names[i].c_str(), root)
				? "true" : "false"));
	}
	write_rows(file, "LanguageEntry", "kLanguages", rows);

	// The order of the characters. Those that differ only in case are equal,
	// those that don't count are 0.
	ucol_setStrength(root, UCOL_PRIMARY);
	std::vector<int> order(128, 0);
	const UChar empty = 0;
	for (UChar a = 1; a < 0x80; a++) {
		if (ucol_strcoll(root, &a, 1, &empty, 0) == UCOL_EQUAL)
			continue;
		std::vector<UChar> less;
		for (UChar b = 1; b < 0x80; b++) {
			if (ucol_strcoll(root, &b, 1, &a, 1) == UCOL_LESS
				&& ucol_strcoll(root, &b, 1, &empty, 0) != UCOL_EQUAL
				&& (b < 'A' || b > 'Z')) {
				less.push_back(b);
			}
		}
		order[a] = less.size() + 1;
	}
	ucol_close(root);
	write_array(file, "uint8", "kASCIICollationOrder", order);

	// localeconv()
	std::vector<std::string> numericRows;
	std::vector<std::string> monetaryRows;
	std::vector<std::string> formatRows;
	names = locales();
	string_offset("");
	for (size_t i = 0; i < names.size(); i++) {
		std::string name = names[i] + ".UTF-8";
		sICU->SetLocale(LC_ALL, name.c_str());
		const struct lconv* conv = sICU->LocaleConv();

		int numeric[] = { string_offset(conv->decimal_point),
			string_offset(conv->thousands_sep), string_offset(conv->grouping) };
		int monetary[] = { string_offset(conv->int_curr_symbol),
			string_offset(conv->currency_symbol),
			string_offset(conv->mon_decimal_point),
			string_offset(conv->mon_thousands_sep),
			string_offset(conv->mon_grouping),
			string_offset(conv->positive_sign),
			string_offset(conv->negative_sign) };
		std::string monetaryRow = row(monetary, 7) + ",\n\t";
		int values[14];
		for (int j = 0; j < 14; j++)
			values[j] = (&conv->int_frac_digits)[j];
		monetaryRow += row(values, 14) + " }";

		char text[64];
		snprintf(text, sizeof(text), "\t{ \"%s\", %d, %d", names[i].c_str(),
			row_index(numericRows, row(numeric, 3)),
			row_index(monetaryRows, monetaryRow));
		formatRows.push_back(text);
	}

	fprintf(file, "// What localeconv() returns. The strings are offsets into "
		"kFormatStrings.\nstruct NumericFormat {\n"
		"\tuint16\tdecimalPoint;\n\tuint16\tthousandsSeparator;\n"
		"\tuint16\tgrouping;\n};\n\n\n"
		"struct MonetaryFormat {\n"
		"\tuint16\tintCurrencySymbol;\n\tuint16\tcurrencySymbol;\n"
		"\tuint16\tdecimalPoint;\n\tuint16\tthousandsSeparator;\n"
		"\tuint16\tgrouping;\n\tuint16\tpositiveSign;\n"
		"\tuint16\tnegativeSign;\n"
		"\tchar\tvalues[14];\n\t\t// int_frac_digits to int_n_sign_posn\n"
		"};\n\n\n"
		"struct FormatEntry {\n\tchar\tname[6];\n\tuint8\tnumeric;\n"
		"\tuint16\tmonetary;\n};\n\n\n");
	write_rows(file, "NumericFormat", "kNumericFormats", numericRows);
	write_rows(file, "MonetaryFormat", "kMonetaryFormats", monetaryRows);
	write_rows(file, "FormatEntry", "kFormats", formatRows);

	fprintf(file, "static const char kFormatStrings[] =");
	for (size_t i = 0; i < sStrings.size(); i++) {
		if (i == 0 || sStrings[i - 1] == '\0')
			fprintf(file, "\n\t\"");
		fprintf(file, "\\%03o", (unsigned char)sStrings[i]);
		if (sStrings[i] == '\0')
			fprintf(file, "\"");
	}
	fprintf(file, ";\n\n\n");
	fprintf(file, kFileFooter, "_LOCALE_TABLES_H");
	fclose(file);
	printf("%zu locales, %zu number formats, %zu currency formats, %zu bytes "
		"of strings\n", names.size(), numericRows.size(), monetaryRows.size(),
		sStrings.size());
}


// #pragma mark - the test


static bool
is_icu_loaded()
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		if (strstr(info.name, "libroot-addon-icu") != NULL)
			return true;
	}
	return false;
}


static int
sign(int value)
{
	return value < 0 ? -1 : value > 0 ? 1 : 0;
}


static uint32 sRandom = 1;


static uint32
next_random()
{
	sRandom = sRandom * 1664525u + 1013904223u;
	return sRandom >> 8;
}


/*!	What the frequent uses need has to work without ICU. */
static void
test_without_icu()
{
	CHECK(setlocale(LC_ALL, "en_US.UTF-8") != NULL, "setlocale()");
	CHECK(MB_CUR_MAX == 4, "MB_CUR_MAX is %d", (int)MB_CUR_MAX);
	CHECK(strcmp(nl_langinfo(CODESET), "UTF-8") == 0, "nl_langinfo(CODESET)");
	wchar_t wide[8];
	CHECK(mbstowcs(wide, "a\xc3\xa4\xe2\x82\xac\xf0\x9f\x98\x80", 8) == 4
		&& wide[1] == 0xe4 && wide[2] == 0x20ac && wide[3] == 0x1f600,
		"mbstowcs()");
	CHECK(iswalpha(0xe4) && towupper(0xe4) == 0xc4, "iswalpha(), towupper()");
	CHECK(strcoll("a", "B") < 0 && strcoll("B", "a") > 0, "strcoll()");
	CHECK(strcmp(localeconv()->thousands_sep, ",") == 0, "localeconv()");
	char buffer[16];
	snprintf(buffer, sizeof(buffer), "%.1f", 1.5);
	CHECK(strcmp(buffer, "1.5") == 0, "snprintf(\"%%.1f\")");
	CHECK(setlocale(LC_NUMERIC, "de_DE.UTF-8") != NULL, "LC_NUMERIC");
	snprintf(buffer, sizeof(buffer), "%.1f", 1.5);
	CHECK(strcmp(buffer, "1,5") == 0, "German snprintf(\"%%.1f\")");
	CHECK(!is_icu_loaded(), "ICU was loaded for the above");
	printf("without ICU: done\n");
}


static void*
test_bytes(void*)
{
	for (int i = -128; i < 256; i++) {
		if (i == -1)
			continue;
		CHECK((*__ctype_b_loc())[i]
				== (*sBridge->ctypeDataBridge.addrOfClassInfoTable)[i],
			"class of byte %d", i);
		CHECK(tolower(i) == (*sBridge->ctypeDataBridge.addrOfToLowerTable)[i]
			&& toupper(i) == (*sBridge->ctypeDataBridge.addrOfToUpperTable)[i],
			"case of byte %d", i);
	}
	return NULL;
}


static void
test_chars()
{
	sICU->SetLocale(LC_CTYPE, "en_US.UTF-8");
	setlocale(LC_ALL, "en_US.UTF-8");
	for (int64 i = -2; i < kCharCount + 100; i++) {
		wint_t c = (wint_t)i;
		for (size_t j = 0; j < B_COUNT_OF(kClasses); j++) {
			CHECK((iswctype(c, kClasses[j]) != 0)
					== (sICU->IsWCType(c, kClasses[j]) != 0),
				"iswctype(%#x, %#x)", (unsigned)c, kClasses[j]);
		}
		wint_t lower = c;
		wint_t upper = c;
		sICU->ToWCTrans(c, _ISlower, lower);
		sICU->ToWCTrans(c, _ISupper, upper);
		CHECK(towlower(c) == lower, "towlower(%#x)", (unsigned)c);
		CHECK(towupper(c) == upper, "towupper(%#x)", (unsigned)c);
	}
	// A thread that has used a character function before the first setlocale()
	// keeps the tables of the POSIX locale: look at those of a new one.
	pthread_t thread;
	if (pthread_create(&thread, NULL, &test_bytes, NULL) == 0)
		pthread_join(thread, NULL);
	printf("characters: done\n");
}


static size_t
icu_result(status_t status, size_t length)
{
	return status == B_OK ? length
		: status == B_BAD_INDEX ? (size_t)-2 : (size_t)-1;
}


/*!	ICU's converter to ASCII leaves out characters like the soft hyphen without
	an error. libroot reports them as any other that ASCII doesn't have.
*/
static bool
is_left_out(const char* locale, uint32 c)
{
	return strcmp(locale, "POSIX") == 0
		&& u_hasBinaryProperty(c, UCHAR_DEFAULT_IGNORABLE_CODE_POINT);
}


/*!	Strings of good and bad characters, into buffers of all sizes. */
static void
test_string_conversion(const char* locale)
{
	static mbstate_t ours, icus;
	for (int round = 0; round < 50000; round++) {
		char bytes[16] = {};
		wchar_t chars[8] = {};
		int length = 0;
		int count = 0;
		while (length < 10 && count < 6 && next_random() % 8 != 0) {
			uint32 c = next_random() % 0x120000;
			switch (next_random() % 4) {
				case 0:
					c %= 0x80;
					break;
				case 1:
					c %= 0x900;
					break;
				case 2:
					c %= 0x11000;
					break;
			}
			if (is_left_out(locale, c))
				continue;
			chars[count++] = c;
			if (c < 0x80)
				bytes[length++] = c;
			else if (c < 0x800) {
				bytes[length++] = 0xc0 | (c >> 6);
				bytes[length++] = 0x80 | (c & 0x3f);
			} else {
				if (c < 0x10000)
					bytes[length++] = 0xe0 | (c >> 12);
				else {
					bytes[length++] = 0xf0 | (c >> 18);
					bytes[length++] = 0x80 | ((c >> 12) & 0x3f);
				}
				bytes[length++] = 0x80 | ((c >> 6) & 0x3f);
				bytes[length++] = 0x80 | (c & 0x3f);
			}
			if (next_random() % 16 == 0)
				length--;
		}

		size_t size = next_random() % 8;
		size_t sourceSize = next_random() % 16;
		bool measure = next_random() % 4 == 0;

		wchar_t ourChars[8] = {};
		wchar_t icuChars[8] = {};
		const char* ourSource = bytes;
		const char* icuSource = bytes;
		memset(&ours, 0, sizeof(ours));
		memset(&icus, 0, sizeof(icus));
		size_t ourResult = mbsnrtowcs(measure ? NULL : ourChars, &ourSource,
			sourceSize, size, &ours);
		size_t icuResult = 0;
		status_t status = sICU->MultibyteStringToWchar(
			measure ? NULL : icuChars, size, &icuSource, sourceSize, &icus,
			icuResult);
		icuResult = icu_result(status, icuResult);
		CHECK(ourResult == icuResult && ourSource == icuSource
				&& memcmp(ourChars, icuChars, sizeof(ourChars)) == 0,
			"%s: mbsnrtowcs(\"%s\", %zu, %zu) = %zd (%zd used), not %zd (%zd)",
			locale, bytes, sourceSize, size, ourResult, ourSource - bytes,
			icuResult, icuSource - bytes);

		char ourBytes[8] = {};
		char icuBytes[8] = {};
		const wchar_t* ourWide = chars;
		const wchar_t* icuWide = chars;
		sourceSize %= 8;
		memset(&ours, 0, sizeof(ours));
		memset(&icus, 0, sizeof(icus));
		ourResult = wcsnrtombs(measure ? NULL : ourBytes, &ourWide, sourceSize,
			size, &ours);
		icuResult = 0;
		status = sICU->WcharStringToMultibyte(measure ? NULL : icuBytes, size,
			&icuWide, sourceSize, &icus, icuResult);
		icuResult = icu_result(status, icuResult);
		CHECK(ourResult == icuResult && ourWide == icuWide
				&& (measure || ourResult == (size_t)-1
					|| memcmp(ourBytes, icuBytes, ourResult) == 0),
			"%s: wcsnrtombs(%x %x %x %x %x %x, %zu, %zu) = %zd (%zd used), "
			"not %zd (%zd)", locale, chars[0], chars[1], chars[2], chars[3],
			chars[4], chars[5], sourceSize, size, ourResult, ourWide - chars,
			icuResult, icuWide - chars);
	}
}


static void
test_conversion(const char* locale)
{
	sICU->SetLocale(LC_CTYPE, locale);
	setlocale(LC_ALL, locale);
	static mbstate_t ours, icus;

	for (int round = 0; round < 100000; round++) {
		// lead and continuation bytes, most of them wrong
		char bytes[6] = {};
		int length = 1 + next_random() % 5;
		for (int i = 0; i < length; i++) {
			uint32 kind = next_random() % 4;
			bytes[i] = kind == 0 ? next_random() : kind == 1
				? 0xc0 + next_random() % 64 : 0x80 + next_random() % 64;
		}
		memset(&ours, 0, sizeof(ours));
		memset(&icus, 0, sizeof(icus));
		// in two parts
		int first = 1 + next_random() % length;
		for (int part = 0; part < 2; part++) {
			const char* source = part == 0 ? bytes : bytes + first;
			int size = part == 0 ? first : length - first;
			if (size == 0)
				break;
			wchar_t ourChar = 0;
			wchar_t icuChar = 0;
			size_t icuLength = 0;
			size_t ourLength = mbrtowc(&ourChar, source, size, &ours);
			status_t status = sICU->MultibyteToWchar(&icuChar, source, size,
				&icus, icuLength);
			icuLength = icu_result(status, icuLength);
			CHECK(ourLength == icuLength && ourChar == icuChar,
				"%s: mbrtowc(%02x %02x %02x %02x %02x; %d + %d), part %d, = %zd, "
				"not %zd", locale, (uint8)bytes[0], (uint8)bytes[1], (uint8)bytes[2],
				(uint8)bytes[3], (uint8)bytes[4], first, length - first,
				part + 1, ourLength, icuLength);
			if (ourLength != (size_t)-2)
				break;
		}
	}

	for (uint32 c = 1; c < kCharCount; c += c < 0x10000 ? 1 : 61) {
		if (is_left_out(locale, c))
			continue;
		char ourBytes[8] = {};
		char icuBytes[8] = {};
		size_t icuLength = (size_t)-1;
		size_t ourLength = wcrtomb(ourBytes, c, &ours);
		if (sICU->WcharToMultibyte(icuBytes, c, &icus, icuLength) != B_OK)
			icuLength = (size_t)-1;
		CHECK(ourLength == icuLength && (ourLength == (size_t)-1
				|| memcmp(ourBytes, icuBytes, ourLength) == 0),
			"%s: wcrtomb(%#x)", locale, (unsigned)c);
	}

	test_string_conversion(locale);
	printf("conversion in %s: done\n", locale);
}


static void
test_locales()
{
	static const char* const kWords[] = { "", "a", "A", "b", "ab", "Ab", "aB",
		"ch", "cz", "h", "i", "ij", "y", "z", "ll", "lz", "aa", "az", "ss",
		"co-op", "coop", "co op", "_a", "-a", ".a", " a", "a\x01", "1", "10",
		"2", "\xc3\xa4", "ae", "\xc3\xb1", "n", "o", "\xe6\x97\xa5" };

	std::vector<std::string> names = languages();
	std::vector<std::string> withData = locales();
	names.insert(names.end(), withData.begin(), withData.end());
	for (size_t i = 0; i < names.size(); i++) {
		std::string string = names[i] + ".UTF-8";
		const char* name = string.c_str();
		const char* result = setlocale(LC_ALL, name);
		// (Some names of Assamese are too long for the ICU backend.)
		if (sICU->SetLocale(LC_ALL, name) == NULL)
			continue;
		CHECK(result != NULL, "setlocale(\"%s\")", name);

		const char* const* ours = (const char* const*)localeconv();
		const char* const* icus = (const char* const*)sICU->LocaleConv();
		for (int j = 0; j < 10; j++) {
			CHECK(strcmp(ours[j], icus[j]) == 0,
				"%s: string %d of localeconv(): \"%s\", not \"%s\"", name, j,
				ours[j], icus[j]);
		}
		CHECK(memcmp(&localeconv()->int_frac_digits,
				&sICU->LocaleConv()->int_frac_digits, 14) == 0,
			"%s: values of localeconv()", name);

		for (int item = 0; item < _NL_LANGINFO_LAST; item++) {
			CHECK(strcmp(nl_langinfo(item), sICU->GetLanginfo(item)) == 0,
				"%s: nl_langinfo(%d): \"%s\", not \"%s\"", name, item,
				nl_langinfo(item), sICU->GetLanginfo(item));
		}

		for (size_t j = 0; j < B_COUNT_OF(kWords); j++) {
			for (size_t k = 0; k < B_COUNT_OF(kWords); k++) {
				int result = 0;
				sICU->Strcoll(kWords[j], kWords[k], result);
				CHECK(sign(strcoll(kWords[j], kWords[k])) == sign(result),
					"%s: strcoll(\"%s\", \"%s\")", name, kWords[j], kWords[k]);
			}
		}
		for (int j = 0; j < 500; j++) {
			char a[8] = {};
			char b[8] = {};
			for (int k = next_random() % 7; k > 0; k--)
				a[k - 1] = 1 + next_random() % 127;
			strcpy(b, a);
			b[next_random() % 7] ^= 0x20;
			b[next_random() % 7] = 1 + next_random() % 127;
			int result = 0;
			sICU->Strcoll(a, b, result);
			CHECK(sign(strcoll(a, b)) == sign(result),
				"%s: strcoll() of random strings", name);
		}
	}
	printf("%zu locales: done\n", names.size());
}


int
main(int argc, char** argv)
{
	bool generate = argc > 1 && strcmp(argv[1], "--generate") == 0;
	if (!generate)
		test_without_icu();

	// ICU takes its default locale from the environment, if there is no other.
	setlocale(LC_ALL, "C");
	if (!load_icu_backend()) {
		printf("The ICU backend can't be loaded.\n");
		return 1;
	}

	if (generate) {
		generate_ctype();
		generate_locales();
		return 0;
	}

	test_chars();
	test_conversion("en_US.UTF-8");
	test_conversion("POSIX");
	test_locales();

	if (sFailures > 0) {
		printf("%d checks FAILED (ICU %s)\n", sFailures, U_ICU_VERSION);
		return 1;
	}
	printf("all as ICU %s has it\n", U_ICU_VERSION);
	return 0;
}
