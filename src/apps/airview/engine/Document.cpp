/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Document.h"

#include <set>


static const size_t kMaxSteps = 100;


RasterRef
DocumentState::Flattened() const
{
	if (image == NULL)
		return RasterRef();
	if (IsPlain())
		return image->Base();
	MutableRasterRef result = image->Base()->Clone();
	if (result == NULL)
		return result;
	if (adjustments.sharpness > 0 && !sharpen_area(*result, result->Bounds(),
			adjustments.sharpness * 1.5, 2))
		return RasterRef();
	if (adjustments.HasColorChange())
		Adjuster(adjustments).Apply(*result, result->Bounds());
	AnnotationTarget target = { *result, result->Bounds(), Viewport() };
	for (const AnnotationRef& annotation : annotations)
		annotation->Draw(target);
	return result;
}


Document::Document()
	:
	fNextSerial(1),
	fSavedSerial(0),
	fMergeKey(0),
	fUndoLimit((size_t)1 << 30)
{
	fCurrent.serial = 0;
}


void
Document::SetTo(const PyramidRef& image)
{
	fUndo.clear();
	fRedo.clear();
	fMergeKey = 0;
	fCurrent = Step();
	fCurrent.state.image = image;
	fCurrent.serial = fNextSerial++;
	fSavedSerial = fCurrent.serial;
}


int
Document::Width() const
{
	return HasImage() ? fCurrent.state.image->Width() : 0;
}


int
Document::Height() const
{
	return HasImage() ? fCurrent.state.image->Height() : 0;
}


void
Document::Change(const DocumentState& state, const std::string& action,
	int mergeKey)
{
	if (mergeKey == 0 || mergeKey != fMergeKey || fUndo.empty())
		fUndo.push_back(fCurrent);
	fMergeKey = mergeKey;
	fRedo.clear();
	fCurrent.state = state;
	fCurrent.action = action;
	fCurrent.serial = fNextSerial++;
	_Trim();
}


const std::string&
Document::UndoAction() const
{
	return fCurrent.action;
}


const std::string&
Document::RedoAction() const
{
	static const std::string kNone;
	return fRedo.empty() ? kNone : fRedo.back().action;
}


void
Document::Undo()
{
	if (fUndo.empty())
		return;
	fRedo.push_back(fCurrent);
	fCurrent = fUndo.back();
	fUndo.pop_back();
	fMergeKey = 0;
}


void
Document::Redo()
{
	if (fRedo.empty())
		return;
	fUndo.push_back(fCurrent);
	fCurrent = fRedo.back();
	fRedo.pop_back();
	fMergeKey = 0;
}


// Drops the oldest steps when they hold too much. The last one is always
// kept.
void
Document::_Trim()
{
	std::set<const Pyramid*> seen;
	seen.insert(fCurrent.state.image.get());
	size_t bytes = 0;
	size_t keep = 0;
	for (size_t i = fUndo.size(); i-- > 0;) {
		const Pyramid* image = fUndo[i].state.image.get();
		if (seen.insert(image).second) {
			// the levels are a third of it
			bytes += image->Base()->Bytes() / 3 * 4;
		}
		if (keep > 0 && (bytes > fUndoLimit || keep >= kMaxSteps))
			break;
		keep++;
	}
	fUndo.erase(fUndo.begin(), fUndo.end() - keep);
}
