/*
 * Copyright 2014 Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */


#ifndef _CERTIFICATE_PRIVATE_H
#define _CERTIFICATE_PRIVATE_H

#include <Certificate.h>

class BCertificate::Private {
public:
	virtual ~Private() {}
	virtual Private* Clone() const = 0;
	virtual int Version() const = 0;
	virtual time_t StartDate() const = 0;
	virtual time_t ExpirationDate() const = 0;
	virtual bool IsValidAuthority() const = 0;
	virtual bool IsSelfSigned() const = 0;
	virtual BString Issuer() const = 0;
	virtual BString Subject() const = 0;
	virtual BString SignatureAlgorithm() const = 0;
	virtual BString String() const = 0;
	virtual bool Equals(const Private& other) const = 0;
};

#endif
