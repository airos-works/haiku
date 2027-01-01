/*
 * Distributed under the terms of the MIT License.
 */

#include <BufferIO.h>
#include <BufferedDataIO.h>
#include <DataPositionIOWrapper.h>
#include <DateTime.h>

#include <stdio.h>
#include <string.h>


#define CHECK(test) do { \
	if (!(test)) { \
		fprintf(stderr, "FAIL at line %d: %s\n", __LINE__, #test); \
		return 1; \
	} \
} while (0)


class FailingStream : public BMallocIO {
public:
	virtual ssize_t Read(void* buffer, size_t size)
	{
		if (Position() == (off_t)BufferLength())
			return B_IO_ERROR;
		return BMallocIO::Read(buffer, size);
	}

	virtual ssize_t Write(const void* buffer, size_t size)
	{
		return B_IO_ERROR;
	}
};


static int
TestBufferedIO()
{
	char data[1200];
	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (char)i;

	BMallocIO output;
	BBufferedDataIO writer(output, 512, false);
	CHECK(writer.Write(data, 510) == 510);
	CHECK(writer.Write("ABCD", 4) == 4);
	CHECK(writer.Flush() == B_OK);
	CHECK(memcmp((const char*)output.Buffer() + 510, "ABCD", 4) == 0);

	FailingStream failing;
	BBufferedDataIO errors(failing, 512, false);
	CHECK(errors.Write("x", 1) == 1);
	CHECK(errors.Flush() == B_IO_ERROR);

	char buffer[1200];
	BMemoryIO stream(data, sizeof(data));
	BBufferedDataIO io(stream, 512, false);
	CHECK(io.Write("x", 1) == 1);
	CHECK(io.Read(buffer, 1) == 1 && buffer[0] == 1);
	CHECK(data[0] == 'x');
	CHECK(io.Write("", 0) == 0);
	CHECK(io.Read(buffer, 1100) == 1100);
	CHECK(memcmp(buffer, data + 2, 1100) == 0);

	FailingStream input;
	CHECK(input.WriteAt(0, "ab", 2) == 2);
	BBufferedDataIO reader(input, 512, false);
	CHECK(reader.Read(buffer, 1) == 1);
	CHECK(reader.Read(buffer, 2) == 1 && buffer[0] == 'b');
	CHECK(reader.Read(buffer, 1) == B_IO_ERROR);

	BBufferIO absent(NULL, 512, false);
	CHECK(absent.ReadAt(0, buffer, 1) == B_NO_INIT);
	return 0;
}


static int
TestMemoryIO()
{
	char data[8] = {};
	BMemoryIO memory(data, sizeof(data));
	BDataPositionIOWrapper wrapper(&memory);
	CHECK(wrapper.Write("abc", 3) == 3);
	CHECK(wrapper.Seek(0, SEEK_CUR) == 3);
	CHECK(wrapper.Seek(3, SEEK_SET) == 3);
	CHECK(wrapper.Seek(0, SEEK_SET) == B_NOT_SUPPORTED);

	CHECK(memory.SetSize(2) == B_OK);
	CHECK(memory.SetSize(-1) == B_BAD_VALUE);
	CHECK(memory.WriteAt(8, "X", 1) == 0);
	CHECK(memory.Seek(0, SEEK_END) == 2);

	BMallocIO stream;
	CHECK(stream.WriteAt(100, "", 0) == 0);
	CHECK(stream.BufferLength() == 0);
	CHECK(stream.Write("abcdef", 6) == 6);
	CHECK(stream.SetSize(2) == B_OK);
	CHECK(stream.SetSize(6) == B_OK);
	CHECK(memcmp(stream.Buffer(), "ab\0\0\0\0", 6) == 0);
	return 0;
}


static int
TestCalendar()
{
	CHECK(!BTime(1, 60, 0).IsValid());
	CHECK(!BTime::IsValid(1, 2, -1, 0));
	CHECK(!BTime(1, 2, 3, 1000000).IsValid());
	CHECK(BTime(23, 59, 59, 999999).IsValid());
	BDate date(1581, 10, 10);
	date.AddYears(1);
	CHECK(date == BDate(1582, 10, 15));
	date.SetDate(1583, 10, 10);
	date.AddYears(-1);
	CHECK(date == BDate(1582, 10, 4));
	CHECK(BDate::JulianDayToDate(INT32_MAX).DateToJulianDay() == INT32_MAX);
	CHECK(BDateTime(BDate(2026, 1, 1), BTime()).Time_t() == -1);
	return 0;
}


int
main()
{
	CHECK(TestBufferedIO() == 0);
	CHECK(TestMemoryIO() == 0);
	CHECK(TestCalendar() == 0);
	puts("Support checks passed");
	return 0;
}
