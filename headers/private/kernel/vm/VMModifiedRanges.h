/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_VM_VM_MODIFIED_RANGES_H
#define _KERNEL_VM_VM_MODIFIED_RANGES_H


#include <SupportDefs.h>


/*!	Remembers in which parts of a file's cache pages may have changes that are
	not on disk, so that fsync() and sync() need not look at every cached page
	to find them.

	The file is divided into kRangeCount ranges of equal size, a power of two
	number of pages that grows with the file. (It takes no memory that might
	not be there when a page is modified, and finds one modified page in 1 GiB
	by looking at 1/128 of it.)

	A range is \e modified from when one of its pages is, until someone goes
	through all of it to write its pages back. Being written is not being on
	disk, though: another fsync() may only skip the range once that is done.
	So the range is \e "being written" until everyone who was writing pages
	back when it entered that state is done. (They are counted in two groups,
	so that a file someone always has an fsync() running for gets there, too:
	one group fills while the other, which gets nobody new, runs empty.)

	Erring is only possible to one side: a range that is neither has no page
	with unwritten changes; one that is may have none either.

	There is no locking here: the cache has to be locked.
*/
class VMModifiedRanges {
public:
	typedef uint64				page_number;

	static	const uint32		kRangeCount = 128;
	static	const uint32		kMinRangeShift = 4;

public:
	inline						VMModifiedRanges();

	inline	bool				IsClean() const;

	inline	void				SetModified(page_number page);
	inline	void				SetAllModified(page_number endPage);

	inline	uint32				StartWriting();
	inline	void				WritingDone(uint32 group);

	inline	page_number			RangeEnd(page_number page) const;
	inline	bool				FindRange(page_number& _page,
									page_number& _endPage) const;
	inline	void				SetBeingWritten(page_number firstPage,
									page_number endPage, uint32 group);

private:
			static const uint32	kBitsPerWord = 64;
			static const uint32	kWordCount = kRangeCount / kBitsPerWord;

			struct Ranges {
				uint64			words[kWordCount];

				bool IsEmpty() const
					{ return (words[0] | words[1]) == 0; }
				bool Has(uint32 range) const
				{
					return (words[range / kBitsPerWord]
						& ((uint64)1 << (range % kBitsPerWord))) != 0;
				}
				void Add(uint32 range)
				{
					words[range / kBitsPerWord]
						|= (uint64)1 << (range % kBitsPerWord);
				}
				void Remove(uint32 range)
				{
					words[range / kBitsPerWord]
						&= ~((uint64)1 << (range % kBitsPerWord));
				}
				void SetTo(uint64 value)
					{ words[0] = words[1] = value; }
				inline void MergeNeighbors();
			};

private:
	static	inline uint64		_MergeNeighbors(uint64 word);

private:
			Ranges				fModified;
			Ranges				fBeingWritten[2];
			int32				fWriterCount[2];
			uint8				fCurrentGroup;
			uint8				fRangeShift;
};


VMModifiedRanges::VMModifiedRanges()
	:
	fCurrentGroup(0),
	fRangeShift(kMinRangeShift)
{
	fModified.SetTo(0);
	fBeingWritten[0].SetTo(0);
	fBeingWritten[1].SetTo(0);
	fWriterCount[0] = fWriterCount[1] = 0;
}


bool
VMModifiedRanges::IsClean() const
{
	return fModified.IsEmpty() && fBeingWritten[0].IsEmpty()
		&& fBeingWritten[1].IsEmpty();
}


void
VMModifiedRanges::SetModified(page_number page)
{
	while ((page >> fRangeShift) >= kRangeCount) {
		fModified.MergeNeighbors();
		fBeingWritten[0].MergeNeighbors();
		fBeingWritten[1].MergeNeighbors();
		fRangeShift++;
	}

	fModified.Add(page >> fRangeShift);
}


/*!	Any page before \a endPage may be modified (and there are none after it).
*/
void
VMModifiedRanges::SetAllModified(page_number endPage)
{
	if (endPage > 0)
		SetModified(endPage - 1);
	fModified.SetTo(~(uint64)0);
}


/*!	To be called before looking for pages to write back.
	\return What to pass to SetBeingWritten() and WritingDone().
*/
uint32
VMModifiedRanges::StartWriting()
{
	const uint32 otherGroup = fCurrentGroup ^ 1;
	if (fWriterCount[otherGroup] == 0) {
		// all of that group are done: it is our turn to be the new ones there
		fCurrentGroup = otherGroup;
	}

	fWriterCount[fCurrentGroup]++;
	return fCurrentGroup;
}


/*!	To be called when all pages one has written back are on disk, or have been
	set modified again.
*/
void
VMModifiedRanges::WritingDone(uint32 group)
{
	if (--fWriterCount[group] == 0)
		fBeingWritten[group].SetTo(0);

	if (IsClean())
		fRangeShift = kMinRangeShift;
}


/*!	Returns the end of the range \a page is in.
*/
VMModifiedRanges::page_number
VMModifiedRanges::RangeEnd(page_number page) const
{
	return ((page >> fRangeShift) + 1) << fRangeShift;
}


/*!	Finds the next pages that may have changes which are not on disk.
	\param _page Where to start; set to the first page that may be modified.
	\param _endPage Set to the end of the successive pages that may be, too.
	\return \c false when there are none from \a _page on.
*/
bool
VMModifiedRanges::FindRange(page_number& _page, page_number& _endPage) const
{
	page_number range = _page >> fRangeShift;
	bool found = false;
	for (; range < kRangeCount; range++) {
		const bool set = fModified.Has(range) || fBeingWritten[0].Has(range)
			|| fBeingWritten[1].Has(range);
		if (set && !found) {
			found = true;
			if ((range << fRangeShift) > _page)
				_page = range << fRangeShift;
		} else if (!set && found)
			break;
	}

	_endPage = range << fRangeShift;
	return found;
}


/*!	The caller is about to look at all pages from \a firstPage to \a endPage
	(not included), and to write back those that are modified. Ranges that are
	only partly in there stay modified. A page the caller leaves behind it has
	to set modified again.
*/
void
VMModifiedRanges::SetBeingWritten(page_number firstPage, page_number endPage,
	uint32 group)
{
	page_number range = (firstPage + ((page_number)1 << fRangeShift) - 1)
		>> fRangeShift;
	page_number endRange = endPage >> fRangeShift;
	if (endRange > kRangeCount)
		endRange = kRangeCount;

	for (; range < endRange; range++) {
		if (fModified.Has(range)) {
			fModified.Remove(range);
			fBeingWritten[group].Add(range);
		}
	}
}


void
VMModifiedRanges::Ranges::MergeNeighbors()
{
	words[0] = _MergeNeighbors(words[0]) | (_MergeNeighbors(words[1]) << 32);
	words[1] = 0;
}


/*!	Returns a word whose lower half has a bit set for each pair of bits in
	\a word of which one is set.
*/
/*static*/ uint64
VMModifiedRanges::_MergeNeighbors(uint64 word)
{
	word = (word | (word >> 1)) & 0x5555555555555555ULL;
	word = (word | (word >> 1)) & 0x3333333333333333ULL;
	word = (word | (word >> 2)) & 0x0f0f0f0f0f0f0f0fULL;
	word = (word | (word >> 4)) & 0x00ff00ff00ff00ffULL;
	word = (word | (word >> 8)) & 0x0000ffff0000ffffULL;
	word = (word | (word >> 16)) & 0x00000000ffffffffULL;
	return word;
}


#endif	// _KERNEL_VM_VM_MODIFIED_RANGES_H
