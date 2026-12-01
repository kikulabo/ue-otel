#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "HAL/CriticalSection.h"
#include "OtelLiteTypes.h"
#include "Tasks/Task.h"
#include "Templates/Function.h"

#include <atomic>

/** One UE log line, captured by FOtelLogDevice. */
struct FOtelLogRecord
{
	uint64 TimeUnixNano = 0;          // when the line was logged
	uint64 ObservedUnixNano = 0;      // when OtelLite saw it (differs for replayed startup lines)
	int32 SeverityNumber = 0;         // OTel SeverityNumber (WARN = 13, ERROR = 17, ...)
	const TCHAR* SeverityText = TEXT(""); // UE verbosity name; static string from ToString(ELogVerbosity)
	FString Body;
	FName Category;
	FOtelSpanContext Context;         // current span on the logging thread (invalid = not inside a span)
};

struct FOtelExporterConfig
{
	FString TracesUrl;
	FString LogsUrl; // empty = logs disabled
	TMap<FString, FString> Headers;
	TArray<FOtelAttribute> ResourceAttributes;
	float FlushIntervalSeconds = 5.0f;
	int32 MaxExportBatchSize = 512;
	int32 MaxQueueSize = 4096;
	bool bLogPayloads = false;
};

/**
 * Batches finished spans / log records and POSTs them as OTLP/JSON.
 * - Enqueue() / EnqueueLog() are thread-safe and never block on I/O.
 * - Every FlushIntervalSeconds the game thread only drains the queues and hands each batch to a background
 *   task, which builds the JSON and issues the HTTP request (UE's HTTP module accepts requests from any thread).
 *   Like the BatchSpanProcessor of the OTel SDKs: the hot thread never serializes.
 */
class FOtelExporter
{
public:
	explicit FOtelExporter(FOtelExporterConfig InConfig);
	~FOtelExporter();

	FOtelExporter(const FOtelExporter&) = delete;
	FOtelExporter& operator=(const FOtelExporter&) = delete;

	void Enqueue(FOtelSpanData&& Span);

	/** Thread-safe, never blocks on I/O. Dropped (and counted) beyond MaxQueueSize. */
	void EnqueueLog(FOtelLogRecord&& Record);

	/**
	 * Game thread only. Hands queued spans/logs to background export tasks.
	 * bBlocking (shutdown): also waits for those tasks and then for the HTTP requests themselves.
	 */
	void Flush(bool bBlocking);

	/**
	 * Game thread only. Runs BuildPayload on a background task and POSTs the result from there.
	 * BuildPayload must own everything it needs (capture by value; no pointers to game-thread state).
	 */
	void PostJsonAsync(const FString& Url, TUniqueFunction<FString()>&& BuildPayload, const FString& What);

	/** Game thread only. Waits until every background export task has issued its HTTP request. */
	void WaitForBackgroundTasks();

	/** Immutable and shared with background tasks. */
	TSharedRef<const TArray<FOtelAttribute>, ESPMode::ThreadSafe> GetResourceAttributes() const { return ResourceAttributes; }

	// Pure functions, any thread.
	static FString BuildTracesPayload(const TArray<FOtelAttribute>& Resource, TArrayView<const FOtelSpanData> Spans);
	static FString BuildLogsPayload(const TArray<FOtelAttribute>& Resource, TArrayView<const FOtelLogRecord> Records);

private:
	struct FPostSettings
	{
		TMap<FString, FString> Headers;
		bool bLogPayloads = false;
	};

	bool Tick(float DeltaTime);

	/** Any thread. Fire-and-forget POST; failures are logged (LogOtelLite is never exported, so no feedback loop). */
	static void PostJsonNow(const FString& Url, const FString& Payload, const FPostSettings& Settings, const FString& What);

	FOtelExporterConfig Config;
	TSharedRef<const TArray<FOtelAttribute>, ESPMode::ThreadSafe> ResourceAttributes;
	TSharedRef<const FPostSettings, ESPMode::ThreadSafe> PostSettings;

	FCriticalSection QueueLock;
	TArray<FOtelSpanData> Queue;
	TArray<FOtelLogRecord> LogQueue;
	std::atomic<int32> DroppedSinceLastReport{0};
	std::atomic<int32> DroppedLogsSinceLastReport{0};

	TArray<UE::Tasks::FTask> BackgroundTasks; // game thread only

	FTSTicker::FDelegateHandle TickerHandle;
};

namespace OtelLite::Private
{
	/**
	 * The exporter spans are handed to (nullptr = disabled).
	 * Known gap: a span ended on a worker thread while the module shuts down can race with the reset.
	 */
	FOtelExporter* GetActiveExporter();
	void SetActiveExporter(FOtelExporter* Exporter);

	/** Set once at startup from TRACEPARENT / -OtelTraceParent=. See FOtelTracer::GetLaunchContext(). */
	void SetLaunchContext(const FOtelSpanContext& Context);
}
