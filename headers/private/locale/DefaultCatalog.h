/*
 * Copyright 2009, Adrien Destugues, pulkomandy@gmail.com.
 * Distributed under the terms of the MIT License.
 */
#ifndef _DEFAULT_CATALOG_H_
#define _DEFAULT_CATALOG_H_


#include <DataIO.h>
#include <HashMapCatalog.h>
#include <String.h>


class BFile;

namespace BPrivate {


/*
 * The implementation of the Locale Kit's standard catalog-type.
 * Currently it only maps CatKey to a BString (the translated string),
 * but the value-type might change to add support for shortcuts and/or
 * graphical data (button-images and the like).
 */
class DefaultCatalog : public HashMapCatalog {
	public:
		DefaultCatalog(const entry_ref &catalogOwner, const char *language,
			uint32 fingerprint);
				// constructor for normal use
		DefaultCatalog(entry_ref *appOrAddOnRef);
				// constructor for embedded catalog
		DefaultCatalog(const char *path, const char *signature,
			const char *language);
				// constructor for editor-app

		~DefaultCatalog();

		// implementation for editor-interface:
		status_t ReadFromFile(const char *path = NULL);
		status_t ReadFromResource(const entry_ref &appOrAddOnRef);
		status_t WriteToFile(const char *path = NULL);
		status_t WriteToResource(const entry_ref &appOrAddOnRef);

		status_t WriteFlatFile(const char *path = NULL);
			// in the format all programs can share, see FlatCatalog.h

		status_t ReadFromStandardLocations();

		status_t SetRawString(const CatKey& key, const char *translated);
		void SetSignature(const entry_ref &catalogOwner);

		static BCatalogData *Instantiate(const entry_ref& catalogOwner,
			const char *language, uint32 fingerprint);
		static BCatalogData *LoadFromStandardLocations(const char *signature,
			const char *language);
			// These two return a FlatCatalog for a file in that format.
		static BCatalogData *Create(const char *signature,
			const char *language);

		static const uint8 kDefaultCatalogAddOnPriority;
		static const char *kCatMimeType;

	private:
		status_t Flatten(BDataIO *dataIO);
		status_t Unflatten(BDataIO *dataIO);
		void UpdateAttributes(BFile& catalogFile);

		status_t _WriteFile(const char *path, bool flat);
		status_t _ReadData(const void *data, size_t size);
		status_t _ReadFlat(const void *data, size_t size);
		static status_t _MakeCatalog(const void *data, size_t dataSize,
			size_t size, const char *path, BFile *file, const char *signature,
			const char *language, uint32 fingerprint,
			BCatalogData *&_catalog);
		static status_t _LoadFile(const char *path, const char *signature,
			const char *language, uint32 fingerprint,
			BCatalogData *&_catalog);
		static status_t _LoadResource(const entry_ref &appOrAddOnRef,
			const char *signature, const char *language, uint32 fingerprint,
			BCatalogData *&_catalog);
		static BCatalogData *_LoadFromStandardLocations(const char *signature,
			const char *language, uint32 fingerprint);

		mutable BString		fPath;
};


extern "C" status_t
default_catalog_get_available_languages(BMessage* availableLanguages,
	const char* sigPattern, const char* langPattern = NULL,
	int32 fingerprint = 0);


}	// namespace BPrivate


#endif	/* _DEFAULT_CATALOG_H_ */
