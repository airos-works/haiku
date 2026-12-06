// Distributed under the terms of the MIT License.

#include <Application.h>
#include <Bitmap.h>
#include <OS.h>

#include <stdio.h>
#include <string.h>


static bool
touch_bitmap(BBitmap& bitmap)
{
	if (bitmap.InitCheck() != B_OK || bitmap.Bits() == NULL)
		return false;
	memset(bitmap.Bits(), 0x73, bitmap.BitsLength());
	return true;
}


// Bitmap deletion is processed by app_server. Check through the surviving
// client clone, which must see both the discarded pages and the new size.
static bool
wait_for_area(area_id area, size_t maxResident, size_t maxSize)
{
	bigtime_t deadline = system_time() + 2000000;
	do {
		area_info info;
		if (get_area_info(area, &info) != B_OK)
			return false;
		if (info.ram_size <= maxResident && info.size <= maxSize)
			return true;
		snooze(10000);
	} while (system_time() < deadline);
	return false;
}


int
main()
{
	BApplication app("application/x-vnd.Haiku-BitmapReclaimTest");
	BRect smallBounds(0, 0, 63, 63);
	BBitmap* large = new BBitmap(BRect(0, 0, 2047, 2047), B_RGB32);
	BBitmap small(smallBounds, B_RGB32);
	if (!touch_bitmap(*large) || !touch_bitmap(small) || large->Area() == small.Area()) {
		fprintf(stderr, "Large and small bitmaps need separate areas\n");
		return 1;
	}

	area_id largeArea = large->Area();
	delete large;
	area_info info;
	if (get_area_info(largeArea, &info) == B_OK || ((uint8*)small.Bits())[0] != 0x73) {
		fprintf(stderr, "The large client area survived bitmap deletion\n");
		return 1;
	}

	BBitmap* middle = new BBitmap(BRect(0, 0, 255, 255), B_RGB32);
	{
		BBitmap tail(smallBounds, B_RGB32);
		if (!touch_bitmap(*middle) || !touch_bitmap(tail) || middle->Area() != small.Area()
			|| tail.Area() != small.Area()) {
			fprintf(stderr, "Could not construct three adjacent small bitmaps\n");
			delete middle;
			return 1;
		}
		area_info before;
		if (get_area_info(small.Area(), &before) != B_OK)
			return 1;
		size_t size = middle->BitsLength();
		delete middle;
		if (before.ram_size < size
			|| !wait_for_area(small.Area(), before.ram_size - size, before.size)
			|| ((uint8*)tail.Bits())[0] != 0x73) {
			fprintf(stderr, "Freeing an interior bitmap did not release its pages\n");
			return 1;
		}
	}
	if (!wait_for_area(small.Area(), small.BitsLength(), small.BitsLength())
		|| ((uint8*)small.Bits())[0] != 0x73) {
		fprintf(stderr, "The client did not see the trimmed tail\n");
		return 1;
	}
	return 0;
}
