/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef DOCUMENT_H
#define DOCUMENT_H


#include <string>
#include <vector>

#include "Annotation.h"
#include "Filters.h"
#include "Raster.h"


// Everything that makes up an image that is edited. Pixels and annotations
// are never changed in place, so that states can share them.
struct DocumentState {
	PyramidRef					image;
	std::vector<AnnotationRef>	annotations;
	Adjustments					adjustments;

	// The image as it is saved: with adjustments and annotations in its
	// pixels. NULL when there is not enough memory.
	RasterRef					Flattened() const;
	bool						IsPlain() const
									{ return annotations.empty()
										&& adjustments.IsNeutral(); }
};


class Document {
public:
								Document();

			void				SetTo(const PyramidRef& image);
									// forgets all changes; NULL for none
			bool				HasImage() const
									{ return fCurrent.state.image != NULL; }
			const DocumentState& State() const { return fCurrent.state; }
			int					Width() const;
			int					Height() const;

			void				Change(const DocumentState& state,
									const std::string& action,
									int mergeKey = 0);
									// Changes in a row with the same key are
									// one, like all of a slider's movement.
			void				EndMerging() { fMergeKey = 0; }

			bool				CanUndo() const { return !fUndo.empty(); }
			bool				CanRedo() const { return !fRedo.empty(); }
			const std::string&	UndoAction() const;
			const std::string&	RedoAction() const;
			void				Undo();
			void				Redo();

			bool				IsModified() const
									{ return fCurrent.serial != fSavedSerial; }
			void				MarkSaved() { fSavedSerial = fCurrent.serial; }
			int64_t				Serial() const { return fCurrent.serial; }
			void				MarkSaved(int64_t serial)
									{ fSavedSerial = serial; }

			void				SetUndoLimit(size_t bytes)
									{ fUndoLimit = bytes; }

private:
	struct Step {
		DocumentState	state;
		std::string		action;
			// that led to the state
		int64_t			serial;
	};

			void				_Trim();

			Step				fCurrent;
			std::vector<Step>	fUndo;
			std::vector<Step>	fRedo;
			int64_t				fNextSerial;
			int64_t				fSavedSerial;
			int					fMergeKey;
			size_t				fUndoLimit;
};


#endif	// DOCUMENT_H
