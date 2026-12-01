#pragma once

#include "CoreMinimal.h"
#include "OtelLiteSelfStats.h"
#include "OtelLiteTypes.h"

/**
 * Explicit-bucket histogram with OTLP semantics: bucket i counts values in (Bounds[i-1], Bounds[i]],
 * and the last bucket counts values above the last bound.
 */
struct FOtelHistogram
{
	FOtelHistogram() = default;
	explicit FOtelHistogram(const TArray<double>& InBounds);

	void Record(double Value);

	TArray<double> Bounds;
	TArray<uint64> BucketCounts; // Bounds.Num() + 1
	uint64 Count = 0;
	double Sum = 0.0;
};

struct FOtelMetricsConfig
{
	/** Frames longer than this count as hitches. */
	double HitchThresholdMs = 50.0;

	/**
	 * The editor throttles itself (~3 fps) when it loses focus, which would show up as a flood of hitches.
	 * When true, unfocused editor frames are not recorded.
	 */
	bool bSkipUnfocusedEditorFrames = true;
};

/** Everything one metrics export needs, copied on the game thread so the JSON can be built anywhere. */
struct FOtelMetricsSnapshot
{
	uint64 StartUnixNano = 0;
	uint64 NowUnixNano = 0;
	double HitchThresholdMs = 0.0;

	FOtelHistogram FrameDuration;
	FOtelHistogram GameThreadDuration;
	FOtelHistogram RenderThreadDuration;
	FOtelHistogram RHIThreadDuration;
	FOtelHistogram GPUDuration;
	uint64 HitchCount = 0;

	int64 UsedPhysicalBytes = 0;
	int64 UsedVirtualBytes = 0;
	bool bHasTextureStats = false;
	int64 StreamingTextureBytes = 0;
	int64 NonStreamingTextureBytes = 0;

	OtelLite::SelfStats::FSnapshot Self;
};

/**
 * Built-in frame and memory metrics.
 * Recording (once per frame) and snapshots run on the game thread, so the live state needs no locking;
 * the JSON is built from a snapshot on a background task.
 * Values are cumulative since StartUnixNano, which is what Prometheus expects from OTLP.
 */
class FOtelMetrics
{
public:
	explicit FOtelMetrics(const FOtelMetricsConfig& InConfig);

	/** Game thread, once per frame (FCoreDelegates::OnEndFrame). */
	void RecordFrame();

	/** Game thread. Cheap copy of the cumulative values plus gauges sampled now. */
	FOtelMetricsSnapshot TakeSnapshot() const;

	/** Any thread. An OTLP/JSON ExportMetricsServiceRequest for the snapshot. */
	static FString BuildPayload(const FOtelMetricsSnapshot& Snapshot, const TArray<FOtelAttribute>& ResourceAttributes);

	uint64 GetRecordedFrames() const { return FrameDuration.Count; }

private:
	FOtelMetricsConfig Config;
	uint64 StartUnixNano = 0;
	double LastEndFrameSeconds = 0.0;

	FOtelHistogram FrameDuration;
	FOtelHistogram GameThreadDuration;
	FOtelHistogram RenderThreadDuration;
	FOtelHistogram RHIThreadDuration;
	FOtelHistogram GPUDuration;
	uint64 HitchCount = 0;
};
