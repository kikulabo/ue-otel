#include "OtelLiteSelfStats.h"

#include <atomic>

namespace OtelLite::SelfStats
{
	namespace
	{
		constexpr int32 NumOps = static_cast<int32>(EOp::Count);
		std::atomic<uint64> GCycles[NumOps];
		std::atomic<uint64> GCalls[NumOps];
	}

	const TCHAR* GetName(EOp Op)
	{
		switch (Op)
		{
		case EOp::RecordFrame: return TEXT("record_frame");
		case EOp::ExportMetrics: return TEXT("export_metrics");
		case EOp::Flush: return TEXT("flush");
		case EOp::CaptureLog: return TEXT("capture_log");
		case EOp::BackgroundExport: return TEXT("background_export");
		default: return TEXT("unknown");
		}
	}

	void Add(EOp Op, uint64 Cycles64)
	{
		const int32 Index = static_cast<int32>(Op);
		GCycles[Index].fetch_add(Cycles64, std::memory_order_relaxed);
		GCalls[Index].fetch_add(1, std::memory_order_relaxed);
	}

	FSnapshot GetSnapshot()
	{
		FSnapshot Snapshot;
		for (int32 Index = 0; Index < NumOps; ++Index)
		{
			Snapshot.Cycles[Index] = GCycles[Index].load(std::memory_order_relaxed);
			Snapshot.Calls[Index] = GCalls[Index].load(std::memory_order_relaxed);
		}
		return Snapshot;
	}
}
