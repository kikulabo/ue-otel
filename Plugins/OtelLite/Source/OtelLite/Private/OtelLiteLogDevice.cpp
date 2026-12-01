#include "OtelLiteLogDevice.h"

#include "OtelLiteClock.h"
#include "OtelLiteExporter.h"
#include "OtelLiteSelfStats.h"
#include "OtelLiteSpan.h"

#include "CoreGlobals.h"
#include "Misc/ScopeExit.h"

namespace OtelLiteLogDevicePrivate
{
	// OTel SeverityNumber: TRACE 1-4, DEBUG 5-8, INFO 9-12, WARN 13-16, ERROR 17-20, FATAL 21-24.
	int32 ToSeverityNumber(ELogVerbosity::Type Verbosity)
	{
		switch (Verbosity)
		{
		case ELogVerbosity::Fatal: return 21;       // FATAL
		case ELogVerbosity::Error: return 17;       // ERROR
		case ELogVerbosity::Warning: return 13;     // WARN
		case ELogVerbosity::Display: return 10;     // INFO2 (Display is "Log that also goes to the console")
		case ELogVerbosity::Log: return 9;          // INFO
		case ELogVerbosity::Verbose: return 5;      // DEBUG
		case ELogVerbosity::VeryVerbose: return 1;  // TRACE
		default: return 0;                          // UNSPECIFIED
		}
	}

	// Guards against re-entry if anything below ever logs (it should not).
	thread_local bool GInsideSerialize = false;
}

FOtelLogDevice::FOtelLogDevice(FOtelExporter& InExporter, ELogVerbosity::Type InMinVerbosity, const TArray<FString>& InExcludedCategories)
	: Exporter(InExporter)
	, MinVerbosity(InMinVerbosity)
{
	ExcludedCategories.Add(TEXT("LogOtelLite"));
	ExcludedCategories.Add(TEXT("LogHttp"));
	for (const FString& Category : InExcludedCategories)
	{
		ExcludedCategories.Add(FName(*Category));
	}
}

void FOtelLogDevice::Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category)
{
	Serialize(Message, Verbosity, Category, -1.0);
}

void FOtelLogDevice::Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category, const double Time)
{
	using namespace OtelLiteLogDevicePrivate;
	OtelLite::SelfStats::FScope SelfTime(OtelLite::SelfStats::EOp::CaptureLog);

	const ELogVerbosity::Type Level = static_cast<ELogVerbosity::Type>(Verbosity & ELogVerbosity::VerbosityMask);
	if (Level == ELogVerbosity::NoLogging || Level > MinVerbosity || Message == nullptr)
	{
		return;
	}
	if (ExcludedCategories.Contains(Category) || GInsideSerialize)
	{
		return;
	}
	GInsideSerialize = true;
	ON_SCOPE_EXIT { GInsideSerialize = false; };

	FOtelLogRecord Record;
	Record.ObservedUnixNano = OtelLite::Clock::NowUnixNano();
	// Time = seconds since GStartTime, or -1 for "now". It is set for lines replayed from the startup backlog
	// (GLog->AddOutputDevice replays everything logged before OtelLite was loaded).
	Record.TimeUnixNano = (Time >= 0.0) ? OtelLite::Clock::PlatformSecondsToUnixNano(GStartTime + Time) : Record.ObservedUnixNano;
	Record.SeverityNumber = ToSeverityNumber(Level);
	Record.SeverityText = ToString(Level);
	Record.Body = Message;
	Record.Category = Category;
	Record.Context = FOtelTracer::GetCurrentContext();

	Exporter.EnqueueLog(MoveTemp(Record));
}
