/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_JSON_H
#define CLOUD_STORAGE_JSON_H


#include <Message.h>
#include <String.h>


/*!	Builds the JSON object of an rclone remote control call. Replies are read
	with BJson into a BMessage: objects and arrays become messages (an array's
	fields are named "0", "1", ...), numbers are doubles.
*/
class JsonObject {
public:
								JsonObject();

			JsonObject&			Add(const char* key, const char* value);
			JsonObject&			Add(const char* key, const BString& value);
			JsonObject&			Add(const char* key, bool value);
			JsonObject&			Add(const char* key, int64 value);
			JsonObject&			AddObject(const char* key,
									const JsonObject& object);
			JsonObject&			AddArray(const char* key,
									const BStringList& strings);

			BString				ToString() const;

	static	BString				Quote(const char* string);

private:
			void				_Key(const char* key);

			BString				fText;
};


// Readers for the messages BJson makes
BString		JsonString(const BMessage& message, const char* key);
int64		JsonInt(const BMessage& message, const char* key,
				int64 fallback = 0);
double		JsonDouble(const BMessage& message, const char* key,
				double fallback = 0);
bool		JsonBool(const BMessage& message, const char* key,
				bool fallback = false);
bool		JsonHas(const BMessage& message, const char* key);
// The elements of the array KEY that are objects
int32		JsonCountItems(const BMessage& message, const char* key);
bool		JsonItemAt(const BMessage& message, const char* key, int32 index,
				BMessage& item);


#endif	// CLOUD_STORAGE_JSON_H
