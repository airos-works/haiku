/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The GPU firmware's power tables hold IEEE 754 singles, computed from the
 * device tree's values with a few additions, multiplications and divisions.
 * They are computed here as the Asahi Linux driver and m1n1 compute them,
 * with the same small software float that is not quite IEEE: its results
 * differ from the FPU's in the last bit now and then, and m1n1's blobs
 * (which the driver compares its own with) are made by it.
 *
 * Transcribed from float.rs of the Asahi Linux GPU driver
 * (drivers/gpu/drm/asahi/float.rs, github.com/AsahiLinux/linux commit
 * 201be96df565; the same file is m1n1's rust/src/float.rs),
 * "GPL-2.0-only OR MIT", used here under the MIT license:
 *
 *   Copyright The Asahi Linux Contributors
 *
 *   Permission is hereby granted, free of charge, to any person obtaining a
 *   copy of this software and associated documentation files (the
 *   "Software"), to deal in the Software without restriction, including
 *   without limitation the rights to use, copy, modify, merge, publish,
 *   distribute, sublicense, and/or sell copies of the Software, and to
 *   permit persons to whom the Software is furnished to do so, subject to
 *   the following conditions:
 *
 *   The above copyright notice and this permission notice shall be included
 *   in all copies or substantial portions of the Software.
 *
 *   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 *   OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 *   MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 *   IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 *   CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 *   TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 *   SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 *
 * No floating point instruction is used: constants are converted by the
 * compiler (AGX_F32()), everything else is integer arithmetic.
 */
#ifndef AGX_FLOAT_H
#define AGX_FLOAT_H


#include <SupportDefs.h>


namespace agx {


// The bits of a float constant, made by the compiler.
template<uint32 Bits>
struct F32Constant {
	static constexpr uint32 kBits = Bits;
};

#define AGX_F32(value) \
	(agx::F32::FromBits(agx::F32Constant< \
		__builtin_bit_cast(uint32, (float)(value))>::kBits))


class F32 {
public:
	constexpr				F32() : fBits(0) {}

	static constexpr F32	FromBits(uint32 bits)
								{ F32 f; f.fBits = bits; return f; }
	static F32				FromInt(int64 value)
								{ return Unpacked::FromInt(value).Pack(); }
	static F32				FromUInt(uint64 value)
								{ return Unpacked::FromUInt(value).Pack(); }

	constexpr uint32		Bits() const { return fBits; }

	F32						operator-() const
								{ return FromBits(fBits ^ (1u << 31)); }
	F32						operator+(F32 other) const
								{ return Unpack().Add(other.Unpack()).Pack(); }
	F32						operator-(F32 other) const
								{ return Unpack().Add((-other).Unpack())
									.Pack(); }
	F32						operator*(F32 other) const
								{ return Unpack().Mul(other.Unpack()).Pack(); }
	F32						operator/(F32 other) const
								{ return Unpack().Div(other.Unpack()).Pack(); }

private:
	struct Unpacked {
		bool	sign;
		int32	exp;
		int64	frac;

		static Unpacked FromInt(int64 value)
		{
			Unpacked u = { value < 0, 32, value < 0 ? -value : value };
			return u.Norm();
		}

		static Unpacked FromUInt(uint64 value)
		{
			int32 exp = 32;
			if (value >= (1ULL << 63)) {
				exp = 31;
				value >>= 1;
			}
			Unpacked u = { false, exp, (int64)value };
			return u.Norm();
		}

		static Unpacked Infinity(bool negative)
		{
			// what f32::INFINITY unpacks to
			Unpacked u = { negative, 128, 1LL << 32 };
			return u;
		}

		void ShiftRight(int32 shift)
		{
			if (shift > 63) {
				exp = 0;
				frac = 0;
			} else
				frac >>= shift;
		}

		static void Align(Unpacked& a, Unpacked& b)
		{
			if (a.exp > b.exp) {
				b.ShiftRight(a.exp - b.exp);
				b.exp = a.exp;
			} else {
				a.ShiftRight(b.exp - a.exp);
				a.exp = b.exp;
			}
		}

		Unpacked Mul(Unpacked other) const
		{
			Unpacked u = { sign != other.sign, exp + other.exp,
				((frac >> 8) * (other.frac >> 8)) >> 16 };
			return u;
		}

		Unpacked Div(Unpacked other) const
		{
			if (other.frac == 0 || IsInfinite())
				return Infinity(sign);
			Unpacked u = { sign != other.sign, exp - other.exp,
				(frac << 24) / (other.frac >> 8) };
			return u;
		}

		Unpacked Add(Unpacked other) const
		{
			Unpacked self = *this;
			Align(self, other);
			if (self.sign == other.sign)
				self.frac += other.frac;
			else
				self.frac -= other.frac;
			if (self.frac < 0) {
				self.sign = !self.sign;
				self.frac = -self.frac;
			}
			return self;
		}

		Unpacked Norm() const
		{
			Unpacked u = *this;
			int32 lz = u.frac == 0 ? 64 : __builtin_clzll((uint64)u.frac);
			if (lz > 31) {
				u.frac <<= lz - 31;
				u.exp -= lz - 31;
			} else if (lz < 31) {
				u.frac >>= 31 - lz;
				u.exp += 31 - lz;
			}
			if (u.IsZero()) {
				Unpacked zero = { u.sign, 0, 0 };
				return zero;
			}
			return u;
		}

		bool IsZero() const { return frac == 0 || exp < -126; }
		bool IsInfinite() const { return exp > 127; }

		F32 Pack() const
		{
			Unpacked u = Norm();
			if (!u.IsZero()) {
				u.frac += 0x100;
				u = u.Norm();
			}
			if (u.IsInfinite())
				return FromBits(u.sign ? 0xff800000 : 0x7f800000);
			if (u.IsZero())
				return FromBits(u.sign ? 0x80000000 : 0);
			return FromBits((u.sign ? 1u << 31 : 0)
				| (uint32)(u.exp + 127) << 23
				| (uint32)((u.frac >> 9) & 0x7fffff));
		}
	};

	Unpacked				Unpack() const
							{
								Unpacked u = { (fBits & (1u << 31)) != 0,
									(int32)((fBits >> 23) & 0xff) - 127,
									(int64)((fBits & 0x7fffff) | 0x800000)
										<< 9 };
								return u.Norm();
							}

	uint32					fBits;
};


}	// namespace agx


#endif	// AGX_FLOAT_H
