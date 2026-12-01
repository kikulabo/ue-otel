#pragma once

#include "CoreMinimal.h"
#include "OtelLiteTypes.h"
#include "Templates/UniquePtr.h"

struct FOtelSpanOptions
{
	EOtelSpanKind Kind = EOtelSpanKind::Internal;

	/**
	 * Explicit parent. If invalid and bUseCurrentContext is true, the innermost
	 * FOtelScopedSpan on the calling thread becomes the parent.
	 */
	FOtelSpanContext Parent;

	/** false = start a new trace (root span) unless Parent is set. */
	bool bUseCurrentContext = true;

	/** 0 = now. Use OtelLite::Clock::PlatformSecondsToUnixNano() for FPlatformTime::Seconds() values. */
	uint64 StartUnixNano = 0;
};

/**
 * A span in progress. Move-only; ends automatically when destroyed if End() was not called.
 * When OtelLite is disabled the span is inactive and every call is a cheap no-op.
 */
class OTELLITE_API FOtelSpan
{
public:
	FOtelSpan();
	~FOtelSpan();
	FOtelSpan(FOtelSpan&& Other);
	FOtelSpan& operator=(FOtelSpan&& Other);
	FOtelSpan(const FOtelSpan&) = delete;
	FOtelSpan& operator=(const FOtelSpan&) = delete;

	bool IsActive() const { return Data.IsValid(); }

	/** Invalid context when inactive. */
	FOtelSpanContext GetContext() const;

	// Distinct names on purpose: overloading one SetAttribute() on FString/int64/double/bool gets
	// hijacked by implicit conversions (TEXT("x") -> bool wins over FString, int32 is ambiguous).
	FOtelSpan& SetStringAttribute(const FString& Key, const FString& Value);
	FOtelSpan& SetIntAttribute(const FString& Key, int64 Value);
	FOtelSpan& SetDoubleAttribute(const FString& Key, double Value);
	FOtelSpan& SetBoolAttribute(const FString& Key, bool Value);

	FOtelSpan& SetStatus(EOtelStatusCode Code, const FString& Message = FString());

	/** Ends the span and queues it for export. EndUnixNano 0 = now. Safe to call more than once. */
	void End(uint64 EndUnixNano = 0);

private:
	friend class FOtelTracer;
	explicit FOtelSpan(TUniquePtr<FOtelSpanData> InData);

	TUniquePtr<FOtelSpanData> Data;
};

class OTELLITE_API FOtelTracer
{
public:
	/** Starts a span. Returns an inactive span when OtelLite is disabled. */
	static FOtelSpan StartSpan(const FString& Name, const FOtelSpanOptions& Options = FOtelSpanOptions());

	/** Innermost FOtelScopedSpan on the calling thread (invalid if none). */
	static FOtelSpanContext GetCurrentContext();

	/**
	 * Trace context this process was launched under: the TRACEPARENT environment variable or
	 * -OtelTraceParent=<traceparent> on the command line (invalid if neither / malformed).
	 * The engine.init / editor.startup span uses it as its parent, so a launcher's trace continues into UE.
	 */
	static FOtelSpanContext GetLaunchContext();

	/** Sends queued spans now (game thread only; elsewhere this is left to the periodic flush). */
	static void Flush();

	static bool IsEnabled();
};

/**
 * RAII span that is also the "current" span of this thread while in scope, so spans started
 * inside it on the same thread become its children.
 */
class OTELLITE_API FOtelScopedSpan
{
public:
	explicit FOtelScopedSpan(const FString& Name, EOtelSpanKind Kind = EOtelSpanKind::Internal);
	~FOtelScopedSpan();

	FOtelScopedSpan(const FOtelScopedSpan&) = delete;
	FOtelScopedSpan& operator=(const FOtelScopedSpan&) = delete;

	FOtelSpan& GetSpan() { return InnerSpan; }

private:
	FOtelSpan InnerSpan;
	bool bPushedContext = false;
};

/** OTEL_SCOPED_SPAN(TEXT("inventory.open")); */
#define OTEL_SCOPED_SPAN(Name) FOtelScopedSpan UE_JOIN(OtelScopedSpan_, __LINE__)(Name)
