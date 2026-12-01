#pragma once

#include "CoreMinimal.h"
#include "Misc/TVariant.h"

namespace OtelLite
{
	inline constexpr const TCHAR* Version = TEXT("0.1.0");
}

/** 16-byte trace id. Serialized as 32 lowercase hex chars (OTLP/JSON uses hex here, NOT base64). */
struct OTELLITE_API FOtelTraceId
{
	uint64 High = 0;
	uint64 Low = 0;

	bool IsValid() const { return High != 0 || Low != 0; }
	FString ToHex() const;

	static FOtelTraceId Generate();
};

/** 8-byte span id. Serialized as 16 lowercase hex chars. */
struct OTELLITE_API FOtelSpanId
{
	uint64 Value = 0;

	bool IsValid() const { return Value != 0; }
	FString ToHex() const;

	static FOtelSpanId Generate();
};

struct OTELLITE_API FOtelSpanContext
{
	FOtelTraceId TraceId;
	FOtelSpanId SpanId;

	/** W3C trace-flags. Bit 0 = sampled. OtelLite records everything and just passes the flags on. */
	uint8 TraceFlags = 0x01;

	/** True when this context came from another process (parsed from a traceparent). */
	bool bIsRemote = false;

	bool IsValid() const { return TraceId.IsValid() && SpanId.IsValid(); }

	/** W3C Trace Context "traceparent" header value: 00-<32 hex trace-id>-<16 hex parent-id>-<2 hex flags>. Empty if invalid. */
	FString ToTraceParent() const;

	/**
	 * Parses a W3C "traceparent" value (strictly: lowercase hex, non-zero ids, version != ff).
	 * On success OutContext is valid and marked remote; on failure it is reset and false is returned.
	 */
	static bool TryParseTraceParent(const FString& TraceParent, FOtelSpanContext& OutContext);
};

/** Values match the OTLP protobuf enum (SpanKind). */
enum class EOtelSpanKind : uint8
{
	Internal = 1,
	Server = 2,
	Client = 3,
	Producer = 4,
	Consumer = 5,
};

/** Values match the OTLP protobuf enum (Status.StatusCode). */
enum class EOtelStatusCode : uint8
{
	Unset = 0,
	Ok = 1,
	Error = 2,
};

using FOtelAttributeValue = TVariant<FString, int64, double, bool>;

struct FOtelAttribute
{
	FString Key;
	FOtelAttributeValue Value;
};

/** A finished span, as handed to the exporter. */
struct FOtelSpanData
{
	FString Name;
	FOtelSpanContext Context;
	FOtelSpanId ParentSpanId;
	bool bParentIsRemote = false;
	EOtelSpanKind Kind = EOtelSpanKind::Internal;
	uint64 StartUnixNano = 0;
	uint64 EndUnixNano = 0;
	TArray<FOtelAttribute> Attributes;
	EOtelStatusCode StatusCode = EOtelStatusCode::Unset;
	FString StatusMessage;
};
