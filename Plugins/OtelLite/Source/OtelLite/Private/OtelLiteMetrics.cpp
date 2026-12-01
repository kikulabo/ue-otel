#include "OtelLiteMetrics.h"

#include "OtelLiteClock.h"
#include "OtelLiteJson.h"
#include "OtelLiteSelfStats.h"

#include "Algo/BinarySearch.h"
#include "CoreGlobals.h"
#include "DynamicRHI.h"
#include "HAL/PlatformMemory.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RenderTimer.h"
#include "RHIStats.h"

namespace OtelLiteMetricsPrivate
{
	// Milliseconds. Each common frame budget (120 / 90 / 60 / 30 fps = 8.33 / 11.1 / 16.67 / 33.3 ms) gets a narrow bucket
	// just around it: (8, 8.5], (11, 11.5], (16, 17], (32, 34].
	// - With a frame cap, frame times cluster tightly at the budget; a bound exactly at 16.67 would split them ~50/50.
	// - Narrow buckets keep histogram_quantile()'s linear interpolation close to the real value (a wide (14, 17] bucket
	//   reported p50 = 15.5 ms for frames that were all ~16.7 ms).
	const TArray<double>& FrameBoundsMs()
	{
		static const TArray<double> Bounds = {2.0, 4.0, 6.0, 8.0, 8.5, 11.0, 11.5, 14.0, 16.0, 17.0, 20.0, 25.0, 32.0, 34.0, 50.0, 67.0, 100.0, 250.0, 500.0, 1000.0};
		return Bounds;
	}

	// OTLP AggregationTemporality: 1 = DELTA, 2 = CUMULATIVE
	constexpr double Cumulative = 2.0;

	FOtelAttribute MakeStringAttribute(const TCHAR* Key, const TCHAR* Value)
	{
		FOtelAttribute Attribute;
		Attribute.Key = Key;
		Attribute.Value.Set<FString>(Value);
		return Attribute;
	}

	TSharedRef<FJsonObject> NewMetric(const TCHAR* Name, const TCHAR* Unit, const TCHAR* Description)
	{
		TSharedRef<FJsonObject> Metric = MakeShared<FJsonObject>();
		Metric->SetStringField(TEXT("name"), Name);
		Metric->SetStringField(TEXT("unit"), Unit);
		Metric->SetStringField(TEXT("description"), Description);
		return Metric;
	}

	TSharedPtr<FJsonValue> MakeHistogramPoint(const FOtelHistogram& Histogram, uint64 StartUnixNano, uint64 NowUnixNano, const TArray<FOtelAttribute>& Attributes)
	{
		TSharedRef<FJsonObject> Point = MakeShared<FJsonObject>();
		Point->SetArrayField(TEXT("attributes"), OtelLiteJson::MakeAttributes(Attributes));
		Point->SetStringField(TEXT("startTimeUnixNano"), OtelLiteJson::UInt64ToString(StartUnixNano));
		Point->SetStringField(TEXT("timeUnixNano"), OtelLiteJson::UInt64ToString(NowUnixNano));
		Point->SetStringField(TEXT("count"), OtelLiteJson::UInt64ToString(Histogram.Count));
		Point->SetNumberField(TEXT("sum"), Histogram.Sum);

		TArray<TSharedPtr<FJsonValue>> Buckets;
		for (uint64 BucketCount : Histogram.BucketCounts)
		{
			Buckets.Add(MakeShared<FJsonValueString>(OtelLiteJson::UInt64ToString(BucketCount)));
		}
		Point->SetArrayField(TEXT("bucketCounts"), Buckets);

		TArray<TSharedPtr<FJsonValue>> Bounds;
		for (double Bound : Histogram.Bounds)
		{
			Bounds.Add(MakeShared<FJsonValueNumber>(Bound));
		}
		Point->SetArrayField(TEXT("explicitBounds"), Bounds);
		return MakeShared<FJsonValueObject>(Point);
	}

	TSharedPtr<FJsonValue> MakeHistogramMetric(const TCHAR* Name, const TCHAR* Unit, const TCHAR* Description, const TArray<TSharedPtr<FJsonValue>>& Points)
	{
		TSharedRef<FJsonObject> Histogram = MakeShared<FJsonObject>();
		Histogram->SetNumberField(TEXT("aggregationTemporality"), Cumulative);
		Histogram->SetArrayField(TEXT("dataPoints"), Points);

		TSharedRef<FJsonObject> Metric = NewMetric(Name, Unit, Description);
		Metric->SetObjectField(TEXT("histogram"), Histogram);
		return MakeShared<FJsonValueObject>(Metric);
	}

	TSharedPtr<FJsonValue> MakeIntPoint(uint64 StartUnixNano, uint64 NowUnixNano, int64 Value, const TArray<FOtelAttribute>& Attributes)
	{
		TSharedRef<FJsonObject> Point = MakeShared<FJsonObject>();
		Point->SetArrayField(TEXT("attributes"), OtelLiteJson::MakeAttributes(Attributes));
		if (StartUnixNano != 0)
		{
			Point->SetStringField(TEXT("startTimeUnixNano"), OtelLiteJson::UInt64ToString(StartUnixNano));
		}
		Point->SetStringField(TEXT("timeUnixNano"), OtelLiteJson::UInt64ToString(NowUnixNano));
		Point->SetStringField(TEXT("asInt"), FString::Printf(TEXT("%lld"), Value));
		return MakeShared<FJsonValueObject>(Point);
	}

	TSharedPtr<FJsonValue> MakeCounterMetric(const TCHAR* Name, const TCHAR* Unit, const TCHAR* Description, const TArray<TSharedPtr<FJsonValue>>& Points)
	{
		TSharedRef<FJsonObject> Sum = MakeShared<FJsonObject>();
		Sum->SetNumberField(TEXT("aggregationTemporality"), Cumulative);
		Sum->SetBoolField(TEXT("isMonotonic"), true);
		Sum->SetArrayField(TEXT("dataPoints"), Points);

		TSharedRef<FJsonObject> Metric = NewMetric(Name, Unit, Description);
		Metric->SetObjectField(TEXT("sum"), Sum);
		return MakeShared<FJsonValueObject>(Metric);
	}

	TSharedPtr<FJsonValue> MakeGaugeMetric(const TCHAR* Name, const TCHAR* Unit, const TCHAR* Description, const TArray<TSharedPtr<FJsonValue>>& Points)
	{
		TSharedRef<FJsonObject> Gauge = MakeShared<FJsonObject>();
		Gauge->SetArrayField(TEXT("dataPoints"), Points);

		TSharedRef<FJsonObject> Metric = NewMetric(Name, Unit, Description);
		Metric->SetObjectField(TEXT("gauge"), Gauge);
		return MakeShared<FJsonValueObject>(Metric);
	}
}

// -----------------------------------------------------------------------------

FOtelHistogram::FOtelHistogram(const TArray<double>& InBounds)
	: Bounds(InBounds)
{
	BucketCounts.SetNumZeroed(Bounds.Num() + 1);
}

void FOtelHistogram::Record(double Value)
{
	// First bound >= Value -> bucket (Bounds[i-1], Bounds[i]]. Past the last bound -> overflow bucket.
	const int32 BucketIndex = Algo::LowerBound(Bounds, Value);
	++BucketCounts[BucketIndex];
	++Count;
	Sum += Value;
}

// -----------------------------------------------------------------------------

FOtelMetrics::FOtelMetrics(const FOtelMetricsConfig& InConfig)
	: Config(InConfig)
	, StartUnixNano(OtelLite::Clock::NowUnixNano())
	, FrameDuration(OtelLiteMetricsPrivate::FrameBoundsMs())
	, GameThreadDuration(OtelLiteMetricsPrivate::FrameBoundsMs())
	, RenderThreadDuration(OtelLiteMetricsPrivate::FrameBoundsMs())
	, RHIThreadDuration(OtelLiteMetricsPrivate::FrameBoundsMs())
	, GPUDuration(OtelLiteMetricsPrivate::FrameBoundsMs())
{
}

void FOtelMetrics::RecordFrame()
{
	OtelLite::SelfStats::FScope SelfTime(OtelLite::SelfStats::EOp::RecordFrame);

	const double NowSeconds = FPlatformTime::Seconds();
	const double PreviousSeconds = LastEndFrameSeconds;
	LastEndFrameSeconds = NowSeconds;
	if (PreviousSeconds == 0.0)
	{
		return; // first frame: no interval yet
	}

	if (Config.bSkipUnfocusedEditorFrames && GIsEditor && !FApp::HasFocus())
	{
		return;
	}
	if (IsEngineExitRequested())
	{
		return; // the frame that closes the window/tears down the world is always long; not a user-visible hitch
	}

	// Wall-clock time between the ends of two consecutive frames = what the user actually experiences.
	const double FrameMs = (NowSeconds - PreviousSeconds) * 1000.0;
	FrameDuration.Record(FrameMs);
	if (FrameMs > Config.HitchThresholdMs)
	{
		++HitchCount;
	}

	// Per-stage busy times, the same numbers "stat unit" shows. Updated once per frame (FViewport::Draw);
	// 0 means "not measured this frame" (e.g. no viewport), so skip rather than record a fake 0 ms.
	auto RecordCycles = [](FOtelHistogram& Histogram, uint32 Cycles)
	{
		if (Cycles != 0)
		{
			Histogram.Record(FPlatformTime::ToMilliseconds(Cycles));
		}
	};
	RecordCycles(GameThreadDuration, GGameThreadTime);
	RecordCycles(RenderThreadDuration, GRenderThreadTime);
	RecordCycles(RHIThreadDuration, GRHIThreadTime);
	RecordCycles(GPUDuration, RHIGetGPUFrameCycles(0));
}


FOtelMetricsSnapshot FOtelMetrics::TakeSnapshot() const
{
	// Game thread. Copies ~5 small arrays and reads a few counters: a few microseconds, no allocation-heavy JSON.
	FOtelMetricsSnapshot Snapshot;
	Snapshot.StartUnixNano = StartUnixNano;
	Snapshot.NowUnixNano = OtelLite::Clock::NowUnixNano();
	Snapshot.HitchThresholdMs = Config.HitchThresholdMs;
	Snapshot.FrameDuration = FrameDuration;
	Snapshot.GameThreadDuration = GameThreadDuration;
	Snapshot.RenderThreadDuration = RenderThreadDuration;
	Snapshot.RHIThreadDuration = RHIThreadDuration;
	Snapshot.GPUDuration = GPUDuration;
	Snapshot.HitchCount = HitchCount;

	const FPlatformMemoryStats MemoryStats = FPlatformMemory::GetStats();
	Snapshot.UsedPhysicalBytes = static_cast<int64>(MemoryStats.UsedPhysical);
	Snapshot.UsedVirtualBytes = static_cast<int64>(MemoryStats.UsedVirtual);

	if (GDynamicRHI != nullptr)
	{
		FTextureMemoryStats TextureStats;
		RHIGetTextureMemoryStats(TextureStats);
		Snapshot.bHasTextureStats = true;
		Snapshot.StreamingTextureBytes = static_cast<int64>(TextureStats.StreamingMemorySize);
		Snapshot.NonStreamingTextureBytes = static_cast<int64>(TextureStats.NonStreamingMemorySize);
	}

	Snapshot.Self = OtelLite::SelfStats::GetSnapshot();
	return Snapshot;
}

FString FOtelMetrics::BuildPayload(const FOtelMetricsSnapshot& S, const TArray<FOtelAttribute>& ResourceAttributes)
{
	using namespace OtelLiteMetricsPrivate;
	TRACE_CPUPROFILER_EVENT_SCOPE(OtelLite_BuildMetricsPayload);

	const uint64 Start = S.StartUnixNano;
	const uint64 Now = S.NowUnixNano;
	const TArray<FOtelAttribute> NoAttributes;

	TArray<TSharedPtr<FJsonValue>> Metrics;

	// --- frame timing (cumulative histograms / counter) -------------------------------
	Metrics.Add(MakeHistogramMetric(
		TEXT("ue.frame.duration"), TEXT("ms"),
		TEXT("Wall-clock time between consecutive frame ends."),
		{MakeHistogramPoint(S.FrameDuration, Start, Now, NoAttributes)}));

	{
		TArray<TSharedPtr<FJsonValue>> StagePoints;
		auto AddStage = [&](const FOtelHistogram& Histogram, const TCHAR* Stage)
		{
			if (Histogram.Count > 0)
			{
				StagePoints.Add(MakeHistogramPoint(Histogram, Start, Now, {MakeStringAttribute(TEXT("ue.frame.stage"), Stage)}));
			}
		};
		AddStage(S.GameThreadDuration, TEXT("game"));
		AddStage(S.RenderThreadDuration, TEXT("render"));
		AddStage(S.RHIThreadDuration, TEXT("rhi"));
		AddStage(S.GPUDuration, TEXT("gpu"));
		if (StagePoints.Num() > 0)
		{
			Metrics.Add(MakeHistogramMetric(
				TEXT("ue.frame.stage.duration"), TEXT("ms"),
				TEXT("Busy time per frame for each stage (same source as 'stat unit')."),
				StagePoints));
		}
	}

	Metrics.Add(MakeCounterMetric(
		TEXT("ue.frame.hitches"), TEXT("{frame}"),
		*FString::Printf(TEXT("Frames longer than %.1f ms."), S.HitchThresholdMs),
		{MakeIntPoint(Start, Now, static_cast<int64>(S.HitchCount), NoAttributes)}));

	// --- memory (gauges sampled when the snapshot was taken) ---------------------------
	Metrics.Add(MakeGaugeMetric(
		TEXT("process.memory.usage"), TEXT("By"),
		TEXT("Physical memory used by the process."),
		{MakeIntPoint(0, Now, S.UsedPhysicalBytes, NoAttributes)}));
	Metrics.Add(MakeGaugeMetric(
		TEXT("process.memory.virtual"), TEXT("By"),
		TEXT("Virtual memory used by the process."),
		{MakeIntPoint(0, Now, S.UsedVirtualBytes, NoAttributes)}));

	if (S.bHasTextureStats)
	{
		Metrics.Add(MakeGaugeMetric(
			TEXT("ue.texture.memory.usage"), TEXT("By"),
			TEXT("GPU memory allocated to textures."),
			{
				MakeIntPoint(0, Now, S.StreamingTextureBytes, {MakeStringAttribute(TEXT("ue.texture.pool"), TEXT("streaming"))}),
				MakeIntPoint(0, Now, S.NonStreamingTextureBytes, {MakeStringAttribute(TEXT("ue.texture.pool"), TEXT("non_streaming"))}),
			}));
	}

	// --- OtelLite's own cost (see OtelLiteSelfStats.h) ------------------------------
	{
		TArray<TSharedPtr<FJsonValue>> TimePoints;
		TArray<TSharedPtr<FJsonValue>> CallPoints;
		for (int32 Index = 0; Index < static_cast<int32>(OtelLite::SelfStats::EOp::Count); ++Index)
		{
			const TArray<FOtelAttribute> OpAttributes = {
				MakeStringAttribute(TEXT("otellite.operation"), OtelLite::SelfStats::GetName(static_cast<OtelLite::SelfStats::EOp>(Index)))};
			const int64 Microseconds = static_cast<int64>(FPlatformTime::ToSeconds64(S.Self.Cycles[Index]) * 1.0e6);
			TimePoints.Add(MakeIntPoint(Start, Now, Microseconds, OpAttributes));
			CallPoints.Add(MakeIntPoint(Start, Now, static_cast<int64>(S.Self.Calls[Index]), OpAttributes));
		}
		Metrics.Add(MakeCounterMetric(
			TEXT("otellite.self.time"), TEXT("us"),
			TEXT("Time spent inside OtelLite, per operation (the cost of the instrumentation itself)."),
			TimePoints));
		Metrics.Add(MakeCounterMetric(
			TEXT("otellite.self.calls"), TEXT("{call}"),
			TEXT("Number of calls per OtelLite operation."),
			CallPoints));
	}

	TArray<TSharedPtr<FJsonValue>> ResourceMetrics;
	ResourceMetrics.Add(MakeShared<FJsonValueObject>(
		OtelLiteJson::MakeResourceEnvelope(ResourceAttributes, TEXT("scopeMetrics"), TEXT("metrics"), Metrics)));

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("resourceMetrics"), ResourceMetrics);
	return OtelLiteJson::Serialize(Root);
}