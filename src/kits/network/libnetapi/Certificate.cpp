/*
 * Copyright 2014 Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


#include "CertificatePrivate.h"


BCertificate::BCertificate(Private* data)
	:
	fPrivate(data)
{
}


BCertificate::BCertificate(const BCertificate& other)
	:
	fPrivate(other.fPrivate != NULL ? other.fPrivate->Clone() : NULL)
{
}


BCertificate::~BCertificate()
{
	delete fPrivate;
}


int
BCertificate::Version() const
{
	return fPrivate != NULL ? fPrivate->Version() : (int)B_NO_INIT;
}


time_t
BCertificate::StartDate() const
{
	return fPrivate != NULL ? fPrivate->StartDate() : (time_t)B_NO_INIT;
}


time_t
BCertificate::ExpirationDate() const
{
	return fPrivate != NULL ? fPrivate->ExpirationDate() : (time_t)B_NO_INIT;
}


bool
BCertificate::IsValidAuthority() const
{
	return fPrivate != NULL ? fPrivate->IsValidAuthority() : false;
}


bool
BCertificate::IsSelfSigned() const
{
	return fPrivate != NULL ? fPrivate->IsSelfSigned() : false;
}


BString
BCertificate::Issuer() const
{
	return fPrivate != NULL ? fPrivate->Issuer() : BString();
}


BString
BCertificate::Subject() const
{
	return fPrivate != NULL ? fPrivate->Subject() : BString();
}


BString
BCertificate::SignatureAlgorithm() const
{
	return fPrivate != NULL ? fPrivate->SignatureAlgorithm() : BString();
}


BString
BCertificate::String() const
{
	return fPrivate != NULL ? fPrivate->String() : BString();
}


bool
BCertificate::operator==(const BCertificate& other) const
{
	return fPrivate != NULL && other.fPrivate != NULL && fPrivate->Equals(*other.fPrivate);
}
