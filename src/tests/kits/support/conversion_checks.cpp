/*
 * Distributed under the terms of the MIT License.
 */

#include <arpa/inet.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <ByteOrder.h>
#include <ExpressionParser.h>
#include <mail_encoding.h>
#include <NetworkAddress.h>
#include <Path.h>
#include <StringForSize.h>
#include <StringList.h>
#include <TimeCode.h>
#include <Url.h>


#define CHECK(test) do { \
	if (!(test)) { \
		fprintf(stderr, "FAIL at line %d: %s\n", __LINE__, #test); \
		return 1; \
	} \
} while (0)


static int
TestUrls()
{
	BUrl base("https://example.org/a?old", false);
	BUrl emptyQuery(base, BString("?"));
	CHECK(emptyQuery.UrlString() == "https://example.org/a?");
	CHECK(BUrl(emptyQuery, BString("#b")).UrlString() == "https://example.org/a?#b");
	CHECK(BUrl(base, BString("b")).UrlString() == "https://example.org/b");

	BUrl url("file://user:pass@host/tmp", false);
	url.UrlString();
	url.SetAuthority("");
	CHECK(url.UserInfo().IsEmpty());
	CHECK(url.UrlString() == "file:///tmp");

	BUrl idn("https://xn--bcher-kva.example/", false);
	idn.UrlString();
	CHECK(idn.IDNAToUnicode() == B_OK);
	CHECK(idn.UrlString() == "https://bücher.example/");
	CHECK(idn.IDNAToAscii() == B_OK);
	CHECK(idn.Authority() == "xn--bcher-kva.example");

	BUrl local(BPath("/tmp/a b#c?d"));
	CHECK(local.Path() == "/tmp/a%20b%23c%3Fd");
	CHECK(!local.HasFragment() && !local.HasRequest());
	return 0;
}


static int
TestData()
{
	BStringList list;
	list.Add("a");
	list.Add("b");
	list.Add("c");
	CHECK(!list.Remove(3, 1));
	CHECK(!list.Remove(0, -1));
	CHECK(list.Remove(list) && list.IsEmpty());

	time_t stamp = 1;
	CHECK(swap_data(B_TIME_TYPE, &stamp, sizeof(stamp), B_SWAP_ALWAYS) == B_OK);
	CHECK((uint64)stamp == (uint64)1 << (8 * (sizeof(stamp) - 1)));

	CHECK(BNetworkAddress(inet_addr("224.0.0.1")).IsMulticast());
	CHECK(!BNetworkAddress(inet_addr("192.0.2.224")).IsMulticast());
	CHECK(BNetworkAddress(inet_addr("169.254.1.1")).IsLinkLocal());
	CHECK(!BNetworkAddress(inet_addr("169.253.1.1")).IsLinkLocal());
	return 0;
}


static int
TestMail()
{
	char output[128];
	const char uu[] = "begin 644 test\n#86)C\n`\nend\n";
	CHECK(uu_decode(output, uu, sizeof(uu) - 1) == 3);
	CHECK(memcmp(output, "abc", 3) == 0);
	CHECK(encoding_for_cte("X-UUEncode") == uuencode);
	const char shortPart[] = "begin 644 x\r\n!80";
	CHECK(decode(encoding_for_cte("x-uuencode"), output, shortPart,
		sizeof(shortPart) - 1, false) == 1 && output[0] == 'a');
	CHECK(uu_decode(output, "no data", 7) == 0);
	CHECK(encode_qp(output, "a\tb", 3, true) == 5);
	CHECK(memcmp(output, "a=09b", 5) == 0);
	CHECK(decode_qp(output, "abc=\ndef", 8, false) == 6);
	CHECK(memcmp(output, "abcdef", 6) == 0);
	CHECK(encode_qp(output, "a \r\nb\t", 6, false) == 10);
	CHECK(memcmp(output, "a=20\r\nb=09", 10) == 0);
	const char lines[] = "YWJj\r\nYmFk!\r\nZGVm";
	CHECK(decode_base64(output, lines, sizeof(lines) - 1) == 6);
	CHECK(memcmp(output, "abcdef", 6) == 0);
	CHECK(decode_base64(output, "YQ==", 4) == 1 && output[0] == 'a');
	return 0;
}


static int
TestTimeCodes()
{
	BTimeCode code;
	CHECK(code.Type() == B_TIMECODE_DEFAULT && code.LinearFrames() == 0);
	int h, m, s, f;
	code.SetData(1, 2, 3, 4);
	code.GetData(&h, &m, &s, &f);
	CHECK(h == 1 && m == 2 && s == 3 && f == 4);
	code.SetType(B_TIMECODE_25);
	code.SetData(0, 2, 0, 0);
	CHECK(code.Microseconds() == 120000000);
	code.SetType(B_TIMECODE_30_DROP_2);
	code.SetLinearFrames(100000);
	CHECK(code.Microseconds() == 3336670003LL);
	code.SetMicroseconds(code.Microseconds());
	CHECK(code.LinearFrames() == 100000);
	code.SetType(B_TIMECODE_30_DROP_4);
	for (int32 frame = 0; frame < 20000; frame += 17) {
		code.SetLinearFrames(frame);
		code.SetMicroseconds(code.Microseconds());
		CHECK(code.LinearFrames() == frame);
	}
	timecode_info info;
	get_timecode_description(B_TIMECODE_30_DROP_2, &info);
	CHECK(info.drop_frames == 2);
	get_timecode_description(B_TIMECODE_24, &info);
	CHECK(info.drop_frames == 0);
	return 0;
}


static int
TestExpressions()
{
	ExpressionParser parser;
	parser.SetDegreeMode(true);
	CHECK(fabs(parser.EvaluateToDouble("asin(1)") - 90) < 0.000001);
	CHECK(fabs(parser.EvaluateToDouble("atan(1)") - 45) < 0.000001);
	CHECK(fabs(parser.EvaluateToDouble("acos(0)") - 90) < 0.000001);
	CHECK(parser.Evaluate("asin(1)") == "90");
	try {
		parser.Evaluate("acos(2)");
		return 1;
	} catch (const ParseException&) {
	}
	parser.SetDegreeMode(false);
	CHECK(fabs(parser.EvaluateToDouble("atan(1)") - M_PI / 4) < 0.000001);
	CHECK(parser.Evaluate("5!") == "120");
	try {
		parser.Evaluate("(-3)!");
		return 1;
	} catch (const ParseException&) {
	}

	CHECK(parse_size("2G") == 2147483648LL);
	CHECK(parse_size("18014398509481984K") == -1);
	CHECK(parse_size("9223372036854775808") == -1);
	return 0;
}


int
main()
{
	CHECK(TestUrls() == 0);
	CHECK(TestData() == 0);
	CHECK(TestMail() == 0);
	CHECK(TestTimeCodes() == 0);
	CHECK(TestExpressions() == 0);
	puts("Conversion checks passed");
	return 0;
}
