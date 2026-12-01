#include "OtelLiteSpan.h"

#include "OtelLiteClock.h"
#include "OtelLiteExporter.h"

namespace OtelLiteSpanPrivate
{
	// Per-thread stack of FOtelScopedSpan contexts (fixed size, no allocation).
	struct FContextStack
	{
		static constexpr int32 MaxDepth = 64;
		FOtelSpanContext Items[MaxDepth];
		int32 Num = 0;
	};

	thread_local FContextStack GContextStack;

	FOtelAttributeValue& FindOrAddAttribute(TArray<FOtelAttribute>& Attributes, const FString& Key)
	{
		for (FOtelAttribute& Attribute : Attributes)
		{
			// FString::operator== is case-insensitive; attribute keys are not.
			if (Attribute.Key.Equals(Key, ESearchCase::CaseSensitive))
			{
				return Attribute.Value;
			}
		}
		FOtelAttribute& Added = Attributes.AddDefaulted_GetRef();
		Added.Key = Key;
		return Added.Value;
	}

	FOtelSpanOptions MakeScopedOptions(EOtelSpanKind Kind)
	{
		FOtelSpanOptions Options;
		Options.Kind = Kind;
		return Options;
	}
}

// --- FOtelSpan -------------------------------------------------------------------

FOtelSpan::FOtelSpan() = default;

FOtelSpan::FOtelSpan(TUniquePtr<FOtelSpanData> InData)
	: Data(MoveTemp(InData))
{
}

FOtelSpan::~FOtelSpan()
{
	End();
}

FOtelSpan::FOtelSpan(FOtelSpan&& Other)
	: Data(MoveTemp(Other.Data))
{
}

FOtelSpan& FOtelSpan::operator=(FOtelSpan&& Other)
{
	if (this != &Other)
	{
		End();
		Data = MoveTemp(Other.Data);
	}
	return *this;
}

FOtelSpanContext FOtelSpan::GetContext() const
{
	return Data.IsValid() ? Data->Context : FOtelSpanContext();
}

FOtelSpan& FOtelSpan::SetStringAttribute(const FString& Key, const FString& Value)
{
	if (Data.IsValid())
	{
		OtelLiteSpanPrivate::FindOrAddAttribute(Data->Attributes, Key).Set<FString>(Value);
	}
	return *this;
}

FOtelSpan& FOtelSpan::SetIntAttribute(const FString& Key, int64 Value)
{
	if (Data.IsValid())
	{
		OtelLiteSpanPrivate::FindOrAddAttribute(Data->Attributes, Key).Set<int64>(Value);
	}
	return *this;
}

FOtelSpan& FOtelSpan::SetDoubleAttribute(const FString& Key, double Value)
{
	if (Data.IsValid())
	{
		OtelLiteSpanPrivate::FindOrAddAttribute(Data->Attributes, Key).Set<double>(Value);
	}
	return *this;
}

FOtelSpan& FOtelSpan::SetBoolAttribute(const FString& Key, bool Value)
{
	if (Data.IsValid())
	{
		OtelLiteSpanPrivate::FindOrAddAttribute(Data->Attributes, Key).Set<bool>(Value);
	}
	return *this;
}

FOtelSpan& FOtelSpan::SetStatus(EOtelStatusCode Code, const FString& Message)
{
	if (Data.IsValid())
	{
		Data->StatusCode = Code;
		// The spec only allows a description for Error.
		Data->StatusMessage = (Code == EOtelStatusCode::Error) ? Message : FString();
	}
	return *this;
}

void FOtelSpan::End(uint64 EndUnixNano)
{
	if (!Data.IsValid())
	{
		return;
	}

	Data->EndUnixNano = (EndUnixNano != 0) ? EndUnixNano : OtelLite::Clock::NowUnixNano();
	if (FOtelExporter* ActiveExporter = OtelLite::Private::GetActiveExporter())
	{
		ActiveExporter->Enqueue(MoveTemp(*Data));
	}
	Data.Reset();
}

// --- FOtelTracer -----------------------------------------------------------------

FOtelSpan FOtelTracer::StartSpan(const FString& Name, const FOtelSpanOptions& Options)
{
	if (!IsEnabled())
	{
		return FOtelSpan();
	}

	FOtelSpanContext Parent = Options.Parent;
	if (!Parent.IsValid() && Options.bUseCurrentContext)
	{
		Parent = GetCurrentContext();
	}

	TUniquePtr<FOtelSpanData> NewData = MakeUnique<FOtelSpanData>();
	NewData->Name = Name;
	NewData->Kind = Options.Kind;
	NewData->StartUnixNano = (Options.StartUnixNano != 0) ? Options.StartUnixNano : OtelLite::Clock::NowUnixNano();
	NewData->Context.TraceId = Parent.IsValid() ? Parent.TraceId : FOtelTraceId::Generate();
	NewData->Context.SpanId = FOtelSpanId::Generate();
	NewData->Context.TraceFlags = Parent.IsValid() ? Parent.TraceFlags : 0x01;
	NewData->ParentSpanId = Parent.IsValid() ? Parent.SpanId : FOtelSpanId();
	NewData->bParentIsRemote = Parent.IsValid() && Parent.bIsRemote;

	return FOtelSpan(MoveTemp(NewData));
}

namespace OtelLiteSpanPrivate
{
	// Written once in StartupModule (game thread, before other telemetry), read-only afterwards.
	FOtelSpanContext GLaunchContext;
}

void OtelLite::Private::SetLaunchContext(const FOtelSpanContext& Context)
{
	OtelLiteSpanPrivate::GLaunchContext = Context;
}

FOtelSpanContext FOtelTracer::GetLaunchContext()
{
	return OtelLiteSpanPrivate::GLaunchContext;
}

FOtelSpanContext FOtelTracer::GetCurrentContext()
{
	const OtelLiteSpanPrivate::FContextStack& Stack = OtelLiteSpanPrivate::GContextStack;
	return (Stack.Num > 0) ? Stack.Items[Stack.Num - 1] : FOtelSpanContext();
}

void FOtelTracer::Flush()
{
	if (FOtelExporter* ActiveExporter = OtelLite::Private::GetActiveExporter())
	{
		ActiveExporter->Flush(/*bBlocking*/ false);
	}
}

bool FOtelTracer::IsEnabled()
{
	return OtelLite::Private::GetActiveExporter() != nullptr;
}

// --- FOtelScopedSpan -------------------------------------------------------------

FOtelScopedSpan::FOtelScopedSpan(const FString& Name, EOtelSpanKind Kind)
	: InnerSpan(FOtelTracer::StartSpan(Name, OtelLiteSpanPrivate::MakeScopedOptions(Kind)))
{
	if (InnerSpan.IsActive())
	{
		OtelLiteSpanPrivate::FContextStack& Stack = OtelLiteSpanPrivate::GContextStack;
		if (Stack.Num < OtelLiteSpanPrivate::FContextStack::MaxDepth)
		{
			Stack.Items[Stack.Num++] = InnerSpan.GetContext();
			bPushedContext = true;
		}
	}
}

FOtelScopedSpan::~FOtelScopedSpan()
{
	if (bPushedContext)
	{
		--OtelLiteSpanPrivate::GContextStack.Num;
	}
	InnerSpan.End();
}
