#include "OtelLiteExporter.h"

#include "OtelLiteJson.h"
#include "OtelLiteLog.h"
#include "OtelLiteSelfStats.h"

#include "HttpManager.h"
#include "HttpModule.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Modules/ModuleManager.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

namespace OtelLite::Private
{
	static std::atomic<FOtelExporter*> GActiveExporter{nullptr};

	FOtelExporter* GetActiveExporter()
	{
		return GActiveExporter.load(std::memory_order_acquire);
	}

	void SetActiveExporter(FOtelExporter* Exporter)
	{
		GActiveExporter.store(Exporter, std::memory_order_release);
	}
}

namespace OtelLiteJson
{
	FString UInt64ToString(uint64 Value)
	{
		return FString::Printf(TEXT("%llu"), Value);
	}

	// OTLP/JSON: enums are plain integers.
	template <typename EnumType>
	static double EnumToNumber(EnumType Value)
	{
		return static_cast<double>(static_cast<int32>(Value));
	}

	static TSharedRef<FJsonObject> MakeAnyValue(const FOtelAttributeValue& Value)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		if (Value.IsType<FString>())
		{
			Object->SetStringField(TEXT("stringValue"), Value.Get<FString>());
		}
		else if (Value.IsType<int64>())
		{
			Object->SetStringField(TEXT("intValue"), FString::Printf(TEXT("%lld"), Value.Get<int64>()));
		}
		else if (Value.IsType<double>())
		{
			Object->SetNumberField(TEXT("doubleValue"), Value.Get<double>());
		}
		else if (Value.IsType<bool>())
		{
			Object->SetBoolField(TEXT("boolValue"), Value.Get<bool>());
		}
		return Object;
	}

	TArray<TSharedPtr<FJsonValue>> MakeAttributes(const TArray<FOtelAttribute>& Attributes)
	{
		TArray<TSharedPtr<FJsonValue>> Result;
		Result.Reserve(Attributes.Num());
		for (const FOtelAttribute& Attribute : Attributes)
		{
			TSharedRef<FJsonObject> KeyValue = MakeShared<FJsonObject>();
			KeyValue->SetStringField(TEXT("key"), Attribute.Key);
			KeyValue->SetObjectField(TEXT("value"), MakeAnyValue(Attribute.Value));
			Result.Add(MakeShared<FJsonValueObject>(KeyValue));
		}
		return Result;
	}

	TSharedRef<FJsonObject> MakeResourceEnvelope(
		const TArray<FOtelAttribute>& ResourceAttributes,
		const TCHAR* ScopeArrayField,
		const TCHAR* ItemsField,
		const TArray<TSharedPtr<FJsonValue>>& Items)
	{
		TSharedRef<FJsonObject> Scope = MakeShared<FJsonObject>();
		Scope->SetStringField(TEXT("name"), TEXT("OtelLite"));
		Scope->SetStringField(TEXT("version"), OtelLite::Version);

		TSharedRef<FJsonObject> ScopeItems = MakeShared<FJsonObject>();
		ScopeItems->SetObjectField(TEXT("scope"), Scope);
		ScopeItems->SetArrayField(ItemsField, Items);

		TArray<TSharedPtr<FJsonValue>> ScopeArray;
		ScopeArray.Add(MakeShared<FJsonValueObject>(ScopeItems));

		TSharedRef<FJsonObject> Resource = MakeShared<FJsonObject>();
		Resource->SetArrayField(TEXT("attributes"), MakeAttributes(ResourceAttributes));

		TSharedRef<FJsonObject> Envelope = MakeShared<FJsonObject>();
		Envelope->SetObjectField(TEXT("resource"), Resource);
		Envelope->SetArrayField(ScopeArrayField, ScopeArray);
		return Envelope;
	}

	FString Serialize(const TSharedRef<FJsonObject>& Root)
	{
		FString Output;
		TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
			TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Output);
		FJsonSerializer::Serialize(Root, Writer);
		return Output;
	}

	static TSharedRef<FJsonObject> MakeSpan(const FOtelSpanData& Span)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("traceId"), Span.Context.TraceId.ToHex());
		Object->SetStringField(TEXT("spanId"), Span.Context.SpanId.ToHex());
		if (Span.ParentSpanId.IsValid())
		{
			Object->SetStringField(TEXT("parentSpanId"), Span.ParentSpanId.ToHex());
		}
		Object->SetStringField(TEXT("name"), Span.Name);
		Object->SetNumberField(TEXT("kind"), EnumToNumber(Span.Kind));

		// OTLP Span.flags: bits 0-7 = W3C trace-flags, bit 8 = "has is_remote info", bit 9 = parent is remote.
		uint32 Flags = Span.Context.TraceFlags | 0x100u;
		if (Span.bParentIsRemote)
		{
			Flags |= 0x200u;
		}
		Object->SetNumberField(TEXT("flags"), static_cast<double>(Flags));
		Object->SetStringField(TEXT("startTimeUnixNano"), UInt64ToString(Span.StartUnixNano));
		Object->SetStringField(TEXT("endTimeUnixNano"), UInt64ToString(Span.EndUnixNano));
		Object->SetArrayField(TEXT("attributes"), MakeAttributes(Span.Attributes));

		if (Span.StatusCode != EOtelStatusCode::Unset)
		{
			TSharedRef<FJsonObject> Status = MakeShared<FJsonObject>();
			Status->SetNumberField(TEXT("code"), EnumToNumber(Span.StatusCode));
			if (!Span.StatusMessage.IsEmpty())
			{
				Status->SetStringField(TEXT("message"), Span.StatusMessage);
			}
			Object->SetObjectField(TEXT("status"), Status);
		}
		return Object;
	}
}


FOtelExporter::FOtelExporter(FOtelExporterConfig InConfig)
	: Config(MoveTemp(InConfig))
	, ResourceAttributes(MakeShared<const TArray<FOtelAttribute>, ESPMode::ThreadSafe>(Config.ResourceAttributes))
	, PostSettings(MakeShared<const FPostSettings, ESPMode::ThreadSafe>(FPostSettings{Config.Headers, Config.bLogPayloads}))
{
	TickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateRaw(this, &FOtelExporter::Tick),
		FMath::Max(Config.FlushIntervalSeconds, 0.5f));
}

FOtelExporter::~FOtelExporter()
{
	FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
	// Background tasks own copies of everything they use, but they still call into the HTTP module:
	// do not let them outlive the exporter (the module shuts down after it).
	UE::Tasks::Wait(BackgroundTasks);
}

void FOtelExporter::Enqueue(FOtelSpanData&& Span)
{
	FScopeLock Lock(&QueueLock);
	if (Queue.Num() >= Config.MaxQueueSize)
	{
		DroppedSinceLastReport.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	Queue.Add(MoveTemp(Span));
}

void FOtelExporter::EnqueueLog(FOtelLogRecord&& Record)
{
	FScopeLock Lock(&QueueLock);
	if (LogQueue.Num() >= Config.MaxQueueSize)
	{
		DroppedLogsSinceLastReport.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	LogQueue.Add(MoveTemp(Record));
}

bool FOtelExporter::Tick(float DeltaTime)
{
	Flush(/*bBlocking*/ false);
	return true; // keep ticking
}

void FOtelExporter::Flush(bool bBlocking)
{
	if (!IsInGameThread())
	{
		// Background tasks are tracked on the game thread; the periodic tick will pick the queue up.
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(OtelLite_Flush);

	// Self-cost = the game-thread part only (drain + hand-off). The JSON work is counted as background_export.
	TOptional<OtelLite::SelfStats::FScope> SelfTime;
	SelfTime.Emplace(OtelLite::SelfStats::EOp::Flush);

	TArray<FOtelSpanData> Drained;
	TArray<FOtelLogRecord> DrainedLogs;
	{
		FScopeLock Lock(&QueueLock);
		Drained = MoveTemp(Queue);
		DrainedLogs = MoveTemp(LogQueue);
	}

	const int32 BatchSize = FMath::Max(1, Config.MaxExportBatchSize);
	for (int32 Start = 0; Start < Drained.Num(); Start += BatchSize)
	{
		const int32 Count = FMath::Min(BatchSize, Drained.Num() - Start);
		TArray<FOtelSpanData> Batch;
		Batch.Reserve(Count);
		for (int32 Index = Start; Index < Start + Count; ++Index)
		{
			Batch.Add(MoveTemp(Drained[Index]));
		}
		PostJsonAsync(Config.TracesUrl,
			[Resource = ResourceAttributes, Batch = MoveTemp(Batch)]() { return BuildTracesPayload(*Resource, Batch); },
			FString::Printf(TEXT("%d spans"), Count));
	}

	if (!Config.LogsUrl.IsEmpty())
	{
		for (int32 Start = 0; Start < DrainedLogs.Num(); Start += BatchSize)
		{
			const int32 Count = FMath::Min(BatchSize, DrainedLogs.Num() - Start);
			TArray<FOtelLogRecord> Batch;
			Batch.Reserve(Count);
			for (int32 Index = Start; Index < Start + Count; ++Index)
			{
				Batch.Add(MoveTemp(DrainedLogs[Index]));
			}
			PostJsonAsync(Config.LogsUrl,
				[Resource = ResourceAttributes, Batch = MoveTemp(Batch)]() { return BuildLogsPayload(*Resource, Batch); },
				FString::Printf(TEXT("%d log records"), Count));
		}
	}

	// (LogOtelLite itself is never captured by the log exporter, so these warnings cannot feed back into it.)
	const int32 Dropped = DroppedSinceLastReport.exchange(0);
	if (Dropped > 0)
	{
		UE_LOG(LogOtelLite, Warning, TEXT("Dropped %d spans because the queue was full (MaxQueueSize=%d)."), Dropped, Config.MaxQueueSize);
	}
	const int32 DroppedLogs = DroppedLogsSinceLastReport.exchange(0);
	if (DroppedLogs > 0)
	{
		UE_LOG(LogOtelLite, Warning, TEXT("Dropped %d log records because the queue was full (MaxQueueSize=%d)."), DroppedLogs, Config.MaxQueueSize);
	}

	SelfTime.Reset();

	if (bBlocking)
	{
		// First let every background task issue its request, then wait for the requests themselves.
		WaitForBackgroundTasks();
		if (FHttpModule* Http = FModuleManager::GetModulePtr<FHttpModule>(TEXT("HTTP")))
		{
			// Not EHttpFlushReason::Shutdown: that one asserts "Use Shutdown() instead of Flush(EHttpFlushReason::Shutdown)
			// directly" whenever other code still has HTTP delegates bound, which is the case at OnEnginePreExit in -game.
			// Default is still bounded ([HTTP] FlushSoftTimeLimitDefault / FlushHardTimeLimitDefault, 2 s / 4 s unless configured).
			Http->GetHttpManager().Flush(EHttpFlushReason::Default);
		}
	}
}

void FOtelExporter::PostJsonAsync(const FString& Url, TUniqueFunction<FString()>&& BuildPayload, const FString& What)
{
	check(IsInGameThread());

	BackgroundTasks.RemoveAll([](const UE::Tasks::FTask& Task) { return Task.IsCompleted(); });

	BackgroundTasks.Add(UE::Tasks::Launch(UE_SOURCE_LOCATION,
		[Url, What, Settings = PostSettings, BuildPayload = MoveTemp(BuildPayload)]()
		{
			OtelLite::SelfStats::FScope SelfTime(OtelLite::SelfStats::EOp::BackgroundExport);
			const FString Payload = BuildPayload();
			PostJsonNow(Url, Payload, *Settings, What);
		},
		UE::Tasks::ETaskPriority::BackgroundNormal));
}

void FOtelExporter::WaitForBackgroundTasks()
{
	check(IsInGameThread());
	UE::Tasks::Wait(BackgroundTasks);
	BackgroundTasks.Reset();
}

void FOtelExporter::PostJsonNow(const FString& Url, const FString& Payload, const FPostSettings& Settings, const FString& What)
{
	FHttpModule* Http = FModuleManager::GetModulePtr<FHttpModule>(TEXT("HTTP"));
	if (Http == nullptr)
	{
		return;
	}

	if (Settings.bLogPayloads)
	{
		UE_LOG(LogOtelLite, Log, TEXT("POST %s (%s): %s"), *Url, *What, *Payload);
	}

	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = Http->CreateRequest();
	Request->SetURL(Url);
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	for (const TPair<FString, FString>& Header : Settings.Headers)
	{
		Request->SetHeader(Header.Key, Header.Value);
	}
	Request->SetContentAsString(Payload);
	Request->SetTimeout(10.0f);

	// The completion callback only logs; it runs on the game thread (the default delegate thread policy).
	Request->OnProcessRequestComplete().BindLambda(
		[What](FHttpRequestPtr HttpRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			if (!bConnectedSuccessfully || !HttpResponse.IsValid())
			{
				UE_LOG(LogOtelLite, Warning, TEXT("Export of %s failed: could not reach %s"),
					*What, HttpRequest.IsValid() ? *HttpRequest->GetURL() : TEXT("(unknown)"));
				return;
			}
			if (!EHttpResponseCodes::IsOk(HttpResponse->GetResponseCode()))
			{
				UE_LOG(LogOtelLite, Warning, TEXT("Export of %s failed: HTTP %d %s"),
					*What, HttpResponse->GetResponseCode(), *HttpResponse->GetContentAsString());
				return;
			}
			UE_LOG(LogOtelLite, Verbose, TEXT("Exported %s."), *What);
		});
	Request->ProcessRequest();
}

FString FOtelExporter::BuildTracesPayload(const TArray<FOtelAttribute>& Resource, TArrayView<const FOtelSpanData> Spans)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(OtelLite_BuildTracesPayload);

	TArray<TSharedPtr<FJsonValue>> JsonSpans;
	JsonSpans.Reserve(Spans.Num());
	for (const FOtelSpanData& Span : Spans)
	{
		JsonSpans.Add(MakeShared<FJsonValueObject>(OtelLiteJson::MakeSpan(Span)));
	}

	TArray<TSharedPtr<FJsonValue>> ResourceSpansArray;
	ResourceSpansArray.Add(MakeShared<FJsonValueObject>(
		OtelLiteJson::MakeResourceEnvelope(Resource, TEXT("scopeSpans"), TEXT("spans"), JsonSpans)));

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("resourceSpans"), ResourceSpansArray);
	return OtelLiteJson::Serialize(Root);
}

FString FOtelExporter::BuildLogsPayload(const TArray<FOtelAttribute>& Resource, TArrayView<const FOtelLogRecord> Records)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(OtelLite_BuildLogsPayload);

	TArray<TSharedPtr<FJsonValue>> JsonRecords;
	JsonRecords.Reserve(Records.Num());
	for (const FOtelLogRecord& Record : Records)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("timeUnixNano"), OtelLiteJson::UInt64ToString(Record.TimeUnixNano));
		Object->SetStringField(TEXT("observedTimeUnixNano"), OtelLiteJson::UInt64ToString(Record.ObservedUnixNano));
		Object->SetNumberField(TEXT("severityNumber"), Record.SeverityNumber);
		Object->SetStringField(TEXT("severityText"), Record.SeverityText);

		TSharedRef<FJsonObject> Body = MakeShared<FJsonObject>();
		Body->SetStringField(TEXT("stringValue"), Record.Body);
		Object->SetObjectField(TEXT("body"), Body);

		TArray<FOtelAttribute> Attributes;
		FOtelAttribute& CategoryAttribute = Attributes.AddDefaulted_GetRef();
		CategoryAttribute.Key = TEXT("ue.log.category");
		CategoryAttribute.Value.Set<FString>(Record.Category.ToString());
		Object->SetArrayField(TEXT("attributes"), OtelLiteJson::MakeAttributes(Attributes));

		// Logs written inside a span carry its ids -> Grafana can jump from the log line to the trace.
		if (Record.Context.IsValid())
		{
			Object->SetStringField(TEXT("traceId"), Record.Context.TraceId.ToHex());
			Object->SetStringField(TEXT("spanId"), Record.Context.SpanId.ToHex());
			Object->SetNumberField(TEXT("flags"), Record.Context.TraceFlags);
		}
		JsonRecords.Add(MakeShared<FJsonValueObject>(Object));
	}

	TArray<TSharedPtr<FJsonValue>> ResourceLogsArray;
	ResourceLogsArray.Add(MakeShared<FJsonValueObject>(
		OtelLiteJson::MakeResourceEnvelope(Resource, TEXT("scopeLogs"), TEXT("logRecords"), JsonRecords)));

	TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
	Root->SetArrayField(TEXT("resourceLogs"), ResourceLogsArray);
	return OtelLiteJson::Serialize(Root);
}