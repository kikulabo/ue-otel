#pragma once

#include "CoreMinimal.h"
#include "HAL/PlatformTime.h"

/**
 * OtelLite measuring its own cost: wall time spent inside its entry points, per operation.
 * Exported as otellite.self.time / otellite.self.calls and summarized in the log at shutdown,
 * so "how much does the instrumentation cost?" is answered by the instrumentation itself.
 */
namespace OtelLite::SelfStats
{
	enum class EOp : uint8
	{
		RecordFrame,      // game thread, every frame (FOtelMetrics::RecordFrame)
		ExportMetrics,    // game thread, every MetricsExportIntervalSeconds (snapshot + hand-off to a background task)
		Flush,            // game thread, every FlushIntervalSeconds (drain span/log queues + hand-off)
		CaptureLog,       // any thread, every UE_LOG line that reaches the log device (filtering included)
		BackgroundExport, // background task: build OTLP/JSON + issue the HTTP request (not on the game thread)
		Count
	};

	const TCHAR* GetName(EOp Op);

	/** Thread-safe. */
	void Add(EOp Op, uint64 Cycles64);

	struct FSnapshot
	{
		uint64 Cycles[static_cast<int32>(EOp::Count)] = {};
		uint64 Calls[static_cast<int32>(EOp::Count)] = {};
	};
	FSnapshot GetSnapshot();

	struct FScope
	{
		explicit FScope(EOp InOp) : Op(InOp), StartCycles(FPlatformTime::Cycles64()) {}
		~FScope() { Add(Op, FPlatformTime::Cycles64() - StartCycles); }

		FScope(const FScope&) = delete;
		FScope& operator=(const FScope&) = delete;

	private:
		EOp Op;
		uint64 StartCycles;
	};
}
