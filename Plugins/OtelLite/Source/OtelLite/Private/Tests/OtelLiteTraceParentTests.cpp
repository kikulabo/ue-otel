#include "OtelLiteTypes.h"

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

// Run: UnrealEditor-Cmd.exe <project> -ExecCmds="Automation RunTests OtelLite; Quit" -unattended -nullrhi -nosplash
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FOtelLiteTraceParentTest, "OtelLite.TraceParent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FOtelLiteTraceParentTest::RunTest(const FString& Parameters)
{
	// Example from the W3C Trace Context spec.
	const FString Valid = TEXT("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01");

	FOtelSpanContext Context;
	TestTrue(TEXT("valid traceparent parses"), FOtelSpanContext::TryParseTraceParent(Valid, Context));
	TestEqual(TEXT("trace-id"), Context.TraceId.ToHex(), FString(TEXT("4bf92f3577b34da6a3ce929d0e0e4736")));
	TestEqual(TEXT("parent-id"), Context.SpanId.ToHex(), FString(TEXT("00f067aa0ba902b7")));
	TestEqual(TEXT("flags"), static_cast<int32>(Context.TraceFlags), 1);
	TestTrue(TEXT("parsed context is remote"), Context.bIsRemote);
	TestEqual(TEXT("round trip"), Context.ToTraceParent(), Valid);

	FOtelSpanContext NotSampled;
	TestTrue(TEXT("flags 00 parses"), FOtelSpanContext::TryParseTraceParent(TEXT("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-00"), NotSampled));
	TestEqual(TEXT("flags 00 kept"), static_cast<int32>(NotSampled.TraceFlags), 0);

	FOtelSpanContext Trimmed;
	TestTrue(TEXT("surrounding whitespace is ignored"), FOtelSpanContext::TryParseTraceParent(TEXT("  ") + Valid + TEXT(" \t"), Trimmed));

	// A future version may append fields after another '-'.
	FOtelSpanContext Future;
	TestTrue(TEXT("future version with extra field"), FOtelSpanContext::TryParseTraceParent(TEXT("cc-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-what-the-future-holds"), Future));

	const TCHAR* Invalid[] = {
		TEXT(""),
		TEXT("garbage"),
		TEXT("00-4BF92F3577B34DA6A3CE929D0E0E4736-00F067AA0BA902B7-01"),  // uppercase hex
		TEXT("00-00000000000000000000000000000000-00f067aa0ba902b7-01"),  // all-zero trace-id
		TEXT("00-4bf92f3577b34da6a3ce929d0e0e4736-0000000000000000-01"),  // all-zero parent-id
		TEXT("ff-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01"),  // version ff is forbidden
		TEXT("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01-x"), // version 00 must be exactly 55 chars
		TEXT("00-4bf92f3577b34da6a3ce929d0e0e473-00f067aa0ba902b7-01"),   // trace-id too short
		TEXT("00_4bf92f3577b34da6a3ce929d0e0e4736_00f067aa0ba902b7_01"),  // wrong separators
		TEXT("00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-0g"),  // non-hex flags
		TEXT("cc-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01x"), // future version: extra data without '-'
	};
	for (const TCHAR* Value : Invalid)
	{
		FOtelSpanContext Rejected;
		TestFalse(FString::Printf(TEXT("rejects '%s'"), Value), FOtelSpanContext::TryParseTraceParent(Value, Rejected));
		TestFalse(FString::Printf(TEXT("rejected context is invalid '%s'"), Value), Rejected.IsValid());
	}

	TestTrue(TEXT("invalid context -> empty traceparent"), FOtelSpanContext().ToTraceParent().IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
