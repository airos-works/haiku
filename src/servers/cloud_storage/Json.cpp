/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Json.h"

#include <stdio.h>

#include <StringList.h>


JsonObject::JsonObject()
{
}


BString
JsonObject::Quote(const char* string)
{
	BString result("\"");
	for (const unsigned char* c = (const unsigned char*)string;
			c != NULL && *c != '\0'; c++) {
		switch (*c) {
			case '"':
				result << "\\\"";
				break;
			case '\\':
				result << "\\\\";
				break;
			case '\n':
				result << "\\n";
				break;
			case '\r':
				result << "\\r";
				break;
			case '\t':
				result << "\\t";
				break;
			default:
				if (*c < 0x20) {
					char escape[8];
					snprintf(escape, sizeof(escape), "\\u%04x", *c);
					result << escape;
				} else
					result.Append((char)*c, 1);
		}
	}
	result << "\"";
	return result;
}


void
JsonObject::_Key(const char* key)
{
	if (!fText.IsEmpty())
		fText << ",";
	fText << Quote(key) << ":";
}


JsonObject&
JsonObject::Add(const char* key, const char* value)
{
	_Key(key);
	fText << Quote(value);
	return *this;
}


JsonObject&
JsonObject::Add(const char* key, const BString& value)
{
	return Add(key, value.String());
}


JsonObject&
JsonObject::Add(const char* key, bool value)
{
	_Key(key);
	fText << (value ? "true" : "false");
	return *this;
}


JsonObject&
JsonObject::Add(const char* key, int64 value)
{
	_Key(key);
	fText << value;
	return *this;
}


JsonObject&
JsonObject::AddObject(const char* key, const JsonObject& object)
{
	_Key(key);
	fText << object.ToString();
	return *this;
}


JsonObject&
JsonObject::AddArray(const char* key, const BStringList& strings)
{
	_Key(key);
	fText << "[";
	for (int32 i = 0; i < strings.CountStrings(); i++) {
		if (i > 0)
			fText << ",";
		fText << Quote(strings.StringAt(i));
	}
	fText << "]";
	return *this;
}


BString
JsonObject::ToString() const
{
	BString result("{");
	result << fText << "}";
	return result;
}


// #pragma mark -


BString
JsonString(const BMessage& message, const char* key)
{
	return message.GetString(key, "");
}


double
JsonDouble(const BMessage& message, const char* key, double fallback)
{
	double value;
	if (message.FindDouble(key, &value) == B_OK)
		return value;
	return fallback;
}


int64
JsonInt(const BMessage& message, const char* key, int64 fallback)
{
	double value;
	if (message.FindDouble(key, &value) == B_OK)
		return (int64)value;
	return fallback;
}


bool
JsonBool(const BMessage& message, const char* key, bool fallback)
{
	return message.GetBool(key, fallback);
}


bool
JsonHas(const BMessage& message, const char* key)
{
	type_code type;
	if (message.GetInfo(key, &type) != B_OK)
		return false;
	// null is a NULL pointer
	return type != B_POINTER_TYPE;
}


int32
JsonCountItems(const BMessage& message, const char* key)
{
	BMessage array;
	if (message.FindMessage(key, &array) != B_OK)
		return 0;
	return array.CountNames(B_ANY_TYPE);
}


bool
JsonItemAt(const BMessage& message, const char* key, int32 index,
	BMessage& item)
{
	BMessage array;
	if (message.FindMessage(key, &array) != B_OK)
		return false;
	BString name;
	name << index;
	return array.FindMessage(name.String(), &item) == B_OK;
}
