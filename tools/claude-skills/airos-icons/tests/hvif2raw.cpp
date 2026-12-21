#include <sys/types.h>
#include <SupportDefs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <Bitmap.h>
#include <IconUtils.h>
// hvif2raw file size... : BGRA rows to stdout for every size
int main(int argc, char** argv) {
	FILE* f = fopen(argv[1], "rb"); static uint8 b[1<<20]; size_t n = fread(b,1,sizeof b,f);
	for (int i = 2; i < argc; i++) { int s = atoi(argv[i]);
		BBitmap bm(BRect(0,0,s-1,s-1), (uint32)0, B_RGBA32); memset(bm.Bits(),0,bm.BitsLength());
		if (BIconUtils::GetVectorIcon(b,n,&bm)!=B_OK) { fprintf(stderr,"bad\n"); return 1; }
		for (int y=0;y<s;y++) fwrite((uint8*)bm.Bits()+y*bm.BytesPerRow(),4,s,stdout); }
	return 0; }
