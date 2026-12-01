#include "OtelLiteTypes.h"

#include "Misc/Guid.h"

namespace OtelLiteTypesPrivate
{
	// FGuid::NewGuid() is CoCreateGuid (random UUIDv4) on Windows. A and D carry no version/variant bits.
	uint64 RandomNonZero64()
	{
		uint64 Result = 0;
		while (Result == 0)
		{
			const FGuid Guid = FGuid::NewGuid();
			Result = (static_cast<uint64>(Guid.A) << 32) | static_cast<uint64>(Guid.D);
		}
		return Result;
	}
}

FString FOtelTraceId::ToHex() const
{
	return FString::Printf(TEXT("%016llx%016llx"), High, Low);
}

FOtelTraceId FOtelTraceId::Generate()
{
	FOtelTraceId Id;
	Id.High = OtelLiteTypesPrivate::RandomNonZero64();
	Id.Low = OtelLiteTypesPrivate::RandomNonZero64();
	return Id;
}

FString FOtelSpanId::ToHex() const
{
	return FString::Printf(TEXT("%016llx"), Value);
}

FOtelSpanId FOtelSpanId::Generate()
{
	FOtelSpanId Id;
	Id.Value = OtelLiteTypesPrivate::RandomNonZero64();
	return Id;
}

namespace OtelLiteTypesPrivate
{
	// W3C Trace Context requires lowercase hex (HEXDIGLC). Uppercase is invalid, not "normalized".
	bool ParseLowerHex(const TCHAR* Chars, int32 Count, uint64& OutValue)
	{
		check(Count <= 16);
		uint64 Value = 0;
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const TCHAR C = Chars[Index];
			uint64 Nibble;
			if (C >= TEXT('0') && C <= TEXT('9'))
			{
				Nibble = C - TEXT('0');
			}
			else if (C >= TEXT('a') && C <= TEXT('f'))
			{
				Nibble = 10 + (C - TEXT('a'));
			}
			else
			{
				return false;
			}
			Value = (Value << 4) | Nibble;
		}
		OutValue = Value;
		return true;
	}
}

FString FOtelSpanContext::ToTraceParent() const
{
	if (!IsValid())
	{
		return FString();
	}
	return FString::Printf(TEXT("00-%s-%s-%02x"), *TraceId.ToHex(), *SpanId.ToHex(), TraceFlags);
}

bool FOtelSpanContext::TryParseTraceParent(const FString& TraceParent, FOtelSpanContext& OutContext)
{
	using namespace OtelLiteTypesPrivate;

	OutContext = FOtelSpanContext();

	// version "-" trace-id "-" parent-id "-" trace-flags  =  2+1+32+1+16+1+2 = 55 chars
	const FString Value = TraceParent.TrimStartAndEnd();
	if (Value.Len() < 55)
	{
		return false;
	}
	const TCHAR* S = *Value;
	if (S[2] != TEXT('-') || S[35] != TEXT('-') || S[52] != TEXT('-'))
	{
		return false;
	}

	uint64 Version = 0;
	if (!ParseLowerHex(S, 2, Version) || Version == 0xff)
	{
		return false;
	}
	// Version 00 is exactly 55 chars. Future versions may append fields, but only after another '-'.
	if (Version == 0 ? Value.Len() != 55 : (Value.Len() > 55 && S[55] != TEXT('-')))
	{
		return false;
	}

	FOtelSpanContext Parsed;
	uint64 Flags = 0;
	if (!ParseLowerHex(S + 3, 16, Parsed.TraceId.High) || !ParseLowerHex(S + 19, 16, Parsed.TraceId.Low)
		|| !ParseLowerHex(S + 36, 16, Parsed.SpanId.Value) || !ParseLowerHex(S + 53, 2, Flags))
	{
		return false;
	}
	if (!Parsed.IsValid()) // all-zero trace-id or parent-id is invalid
	{
		return false;
	}

	Parsed.TraceFlags = static_cast<uint8>(Flags);
	Parsed.bIsRemote = true;
	OutContext = Parsed;
	return true;
}
