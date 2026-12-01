#include "OtelLiteModule.h"

#include "OtelLiteClock.h"
#include "OtelLiteExporter.h"
#include "OtelLiteLog.h"
#include "OtelLiteLogDevice.h"
#include "OtelLiteMetrics.h"
#include "OtelLiteSelfStats.h"
#include "OtelLiteSettings.h"

#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/EngineVersion.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "UObject/UObjectGlobals.h"

DEFINE_LOG_CATEGORY(LogOtelLite);

namespace OtelLiteModulePrivate
{
	const TCHAR* GetBuildConfigurationName()
	{
#if UE_BUILD_SHIPPING
		return TEXT("Shipping");
#elif UE_BUILD_TEST
		return TEXT("Test");
#elif UE_BUILD_DEVELOPMENT
		return TEXT("Development");
#elif UE_BUILD_DEBUG
		return TEXT("Debug");
#else
		return TEXT("Unknown");
#endif
	}

	const TCHAR* WorldTypeToString(EWorldType::Type WorldType)
	{
		switch (WorldType)
		{
		case EWorldType::Game: return TEXT("Game");
		case EWorldType::PIE: return TEXT("PIE");
		case EWorldType::Editor: return TEXT("Editor");
		case EWorldType::EditorPreview: return TEXT("EditorPreview");
		case EWorldType::GamePreview: return TEXT("GamePreview");
		default: return TEXT("Other");
		}
	}

	bool IsTruthy(const FString& Value)
	{
		return Value.Equals(TEXT("true"), ESearchCase::IgnoreCase) || Value == TEXT("1");
	}

	void AddString(TArray<FOtelAttribute>& Attributes, const TCHAR* Key, const FString& Value)
	{
		const FString Trimmed = Value.TrimStartAndEnd(); // CPU brand strings come padded with spaces
		if (!Trimmed.IsEmpty())
		{
			FOtelAttribute& Attribute = Attributes.AddDefaulted_GetRef();
			Attribute.Key = Key;
			Attribute.Value.Set<FString>(Trimmed);
		}
	}

	void AddBool(TArray<FOtelAttribute>& Attributes, const TCHAR* Key, bool Value)
	{
		FOtelAttribute& Attribute = Attributes.AddDefaulted_GetRef();
		Attribute.Key = Key;
		Attribute.Value.Set<bool>(Value);
	}

	// Deliberately no host.name / user names: screenshots of this end up in blog posts.
	TArray<FOtelAttribute> BuildResourceAttributes(const UOtelLiteSettings& Settings, const FString& ServiceName)
	{
		TArray<FOtelAttribute> Attributes;
		AddString(Attributes, TEXT("service.name"), ServiceName);
		AddString(Attributes, TEXT("service.version"),
			Settings.ServiceVersion.IsEmpty() ? FString(FApp::GetBuildVersion()) : Settings.ServiceVersion);
		AddString(Attributes, TEXT("service.instance.id"), FApp::GetInstanceId().ToString(EGuidFormats::DigitsWithHyphens).ToLower());
		AddString(Attributes, TEXT("deployment.environment.name"), Settings.DeploymentEnvironment);
		AddString(Attributes, TEXT("telemetry.sdk.name"), TEXT("otellite"));
		AddString(Attributes, TEXT("telemetry.sdk.language"), TEXT("cpp"));
		AddString(Attributes, TEXT("telemetry.sdk.version"), OtelLite::Version);
		AddString(Attributes, TEXT("os.description"), FPlatformMisc::GetOSVersion());
		AddString(Attributes, TEXT("host.cpu.model.name"), FPlatformMisc::GetCPUBrand());
		AddString(Attributes, TEXT("ue.gpu.brand"), FPlatformMisc::GetPrimaryGPUBrand());
		AddString(Attributes, TEXT("ue.engine.version"), FEngineVersion::Current().ToString());
		AddString(Attributes, TEXT("ue.platform"), UGameplayStatics::GetPlatformName());
		AddString(Attributes, TEXT("ue.build.configuration"), GetBuildConfigurationName());
		AddBool(Attributes, TEXT("ue.is_editor"), GIsEditor);
		return Attributes;
	}

	// --- console commands ------------------------------------------------------

	void RunTestSpanCommand()
	{
		if (!FOtelTracer::IsEnabled())
		{
			UE_LOG(LogOtelLite, Warning, TEXT("OtelLite is disabled; nothing sent."));
			return;
		}

		FOtelTraceId TraceId;
		{
			FOtelScopedSpan Root(TEXT("otel.test"));
			Root.GetSpan().SetStringAttribute(TEXT("otel.test.source"), TEXT("console"));
			TraceId = Root.GetSpan().GetContext().TraceId;
			{
				OTEL_SCOPED_SPAN(TEXT("otel.test.child_a"));
				FPlatformProcess::Sleep(0.010f);
			}
			{
				FOtelScopedSpan ChildB(TEXT("otel.test.child_b"));
				FPlatformProcess::Sleep(0.020f);
				// Logged inside the span -> the OTLP log record carries child_b's trace/span id.
				UE_LOG(LogTemp, Warning, TEXT("otel.TestSpan: simulated failure in child_b"));
				ChildB.GetSpan().SetStatus(EOtelStatusCode::Error, TEXT("Intentional error for testing"));
			}
		}
		FOtelTracer::Flush();
		UE_LOG(LogOtelLite, Log, TEXT("otel.TestSpan sent. traceId=%s"), *TraceId.ToHex());
	}

	FAutoConsoleCommand TestSpanCommand(
		TEXT("otel.TestSpan"),
		TEXT("OtelLite: emits a small nested test trace (sleeps ~30 ms on the calling thread)."),
		FConsoleCommandDelegate::CreateStatic(&RunTestSpanCommand));

	// otel.TestRemoteSpan <traceparent>
	// Pretends a request carrying a W3C traceparent arrived from another service (the way game code would handle a
	// message from a backend): a SERVER span whose parent is the remote span, with one internal child.
	void RunTestRemoteSpanCommand(const TArray<FString>& Args)
	{
		if (!FOtelTracer::IsEnabled())
		{
			UE_LOG(LogOtelLite, Warning, TEXT("OtelLite is disabled; nothing sent."));
			return;
		}

		FOtelSpanContext RemoteParent;
		if (Args.Num() < 1 || !FOtelSpanContext::TryParseTraceParent(Args[0], RemoteParent))
		{
			UE_LOG(LogOtelLite, Warning, TEXT("Usage: otel.TestRemoteSpan 00-<32 hex trace-id>-<16 hex span-id>-01 (got '%s')"),
				Args.Num() > 0 ? *Args[0] : TEXT(""));
			return;
		}

		FOtelSpanOptions Options;
		Options.Kind = EOtelSpanKind::Server;
		Options.Parent = RemoteParent;
		FOtelSpan Server = FOtelTracer::StartSpan(TEXT("otel.remote_request"), Options);
		Server.SetStringAttribute(TEXT("otel.test.source"), TEXT("console"));
		{
			FOtelSpanOptions ChildOptions;
			ChildOptions.Parent = Server.GetContext();
			FOtelSpan Work = FOtelTracer::StartSpan(TEXT("otel.remote_request.work"), ChildOptions);
			FPlatformProcess::Sleep(0.005f);
		}
		const FOtelSpanContext ServerContext = Server.GetContext(); // GetContext() is invalid after End()
		Server.End();
		FOtelTracer::Flush();

		UE_LOG(LogOtelLite, Log, TEXT("otel.TestRemoteSpan sent as a child of trace %s (outgoing traceparent would be %s)"),
			*RemoteParent.TraceId.ToHex(), *ServerContext.ToTraceParent());
	}

	FAutoConsoleCommand TestRemoteSpanCommand(
		TEXT("otel.TestRemoteSpan"),
		TEXT("OtelLite: emits a SERVER span continuing the given W3C traceparent. Arg: 00-<trace-id>-<span-id>-01"),
		FConsoleCommandWithArgsDelegate::CreateStatic(&RunTestRemoteSpanCommand));

	// otel.SimulateHitch [Ms=100] [Count=1] [IntervalSeconds=5]
	void RunSimulateHitchCommand(const TArray<FString>& Args)
	{
		const float HitchMs = Args.Num() > 0 ? FMath::Clamp(FCString::Atof(*Args[0]), 1.0f, 5000.0f) : 100.0f;
		const int32 Count = Args.Num() > 1 ? FMath::Max(1, FCString::Atoi(*Args[1])) : 1;
		const float IntervalSeconds = Args.Num() > 2 ? FMath::Max(0.1f, FCString::Atof(*Args[2])) : 5.0f;

		UE_LOG(LogOtelLite, Log, TEXT("otel.SimulateHitch: %d x %.0f ms, every %.1f s"), Count, HitchMs, IntervalSeconds);

		TSharedRef<int32> Remaining = MakeShared<int32>(Count);
		FTSTicker::GetCoreTicker().AddTicker(TEXT("OtelLite.SimulateHitch"), IntervalSeconds,
			[Remaining, HitchMs](float)
			{
				// Runs on the game thread, so this stalls the frame: shows up in ue.frame.hitches and as a span.
				FOtelSpanOptions Options;
				Options.bUseCurrentContext = false;
				FOtelSpan Span = FOtelTracer::StartSpan(TEXT("otel.simulated_hitch"), Options);
				Span.SetDoubleAttribute(TEXT("otel.hitch.requested_ms"), HitchMs);
				FPlatformProcess::Sleep(HitchMs / 1000.0f);
				Span.End();

				--(*Remaining);
				return *Remaining > 0;
			});
	}

	FAutoConsoleCommand SimulateHitchCommand(
		TEXT("otel.SimulateHitch"),
		TEXT("OtelLite: stalls the game thread on purpose. Args: [Ms=100] [Count=1] [IntervalSeconds=5]"),
		FConsoleCommandWithArgsDelegate::CreateStatic(&RunSimulateHitchCommand));

	FAutoConsoleCommand FlushCommand(
		TEXT("otel.Flush"),
		TEXT("OtelLite: sends all queued spans now."),
		FConsoleCommandDelegate::CreateStatic(&FOtelTracer::Flush));
}

FOtelLiteModule::FOtelLiteModule() = default;
FOtelLiteModule::~FOtelLiteModule() = default;

void FOtelLiteModule::StartupModule()
{
	using namespace OtelLiteModulePrivate;

	const UOtelLiteSettings* Settings = GetDefault<UOtelLiteSettings>();

	// --- enabled? -----------------------------------------------------------------
	const TCHAR* DisabledReason = nullptr;
	if (!Settings->bEnabled)
	{
		DisabledReason = TEXT("bEnabled=false in settings");
	}
	else if (IsRunningCommandlet())
	{
		DisabledReason = TEXT("running a commandlet");
	}
	else if (IsTruthy(FPlatformMisc::GetEnvironmentVariable(TEXT("OTEL_SDK_DISABLED"))))
	{
		DisabledReason = TEXT("OTEL_SDK_DISABLED");
	}
	else if (FParse::Param(FCommandLine::Get(), TEXT("NoOtel")))
	{
		DisabledReason = TEXT("-NoOtel");
	}

	if (DisabledReason != nullptr)
	{
		UE_LOG(LogOtelLite, Log, TEXT("OtelLite disabled (%s)."), DisabledReason);
		return;
	}

	// --- endpoint / service name: settings < env var < command line ---------------
	FString Endpoint = Settings->Endpoint;
	const FString EnvEndpoint = FPlatformMisc::GetEnvironmentVariable(TEXT("OTEL_EXPORTER_OTLP_ENDPOINT"));
	if (!EnvEndpoint.IsEmpty())
	{
		Endpoint = EnvEndpoint;
	}
	FParse::Value(FCommandLine::Get(), TEXT("OtelEndpoint="), Endpoint);
	Endpoint.RemoveFromEnd(TEXT("/"));

	FString ServiceName = Settings->ServiceName;
	const FString EnvServiceName = FPlatformMisc::GetEnvironmentVariable(TEXT("OTEL_SERVICE_NAME"));
	if (!EnvServiceName.IsEmpty())
	{
		ServiceName = EnvServiceName;
	}
	if (ServiceName.IsEmpty())
	{
		ServiceName = FApp::GetProjectName();
	}

	// --- exporter ---------------------------------------------------------------
	FOtelExporterConfig Config;
	Config.TracesUrl = Endpoint + TEXT("/v1/traces");
	Config.LogsUrl = Settings->bExportLogs ? Endpoint + TEXT("/v1/logs") : FString();
	Config.Headers = Settings->Headers;
	Config.ResourceAttributes = BuildResourceAttributes(*Settings, ServiceName);
	Config.FlushIntervalSeconds = Settings->FlushIntervalSeconds;
	Config.MaxExportBatchSize = Settings->MaxExportBatchSize;
	Config.MaxQueueSize = Settings->MaxQueueSize;
	Config.bLogPayloads = Settings->bLogPayloads;

	UE_LOG(LogOtelLite, Log, TEXT("OtelLite %s enabled: service.name=%s, traces -> %s"), OtelLite::Version, *ServiceName, *Config.TracesUrl);

	// --- launch trace context: TRACEPARENT env var < -OtelTraceParent= ----------------
	// (Environment variables as context carriers is part of the OTel spec; a launcher/orchestrator sets it.)
	{
		FString TraceParent = FPlatformMisc::GetEnvironmentVariable(TEXT("TRACEPARENT"));
		const TCHAR* Source = TEXT("TRACEPARENT");
		if (FParse::Value(FCommandLine::Get(), TEXT("OtelTraceParent="), TraceParent))
		{
			Source = TEXT("-OtelTraceParent");
		}
		if (!TraceParent.IsEmpty())
		{
			FOtelSpanContext LaunchContext;
			if (FOtelSpanContext::TryParseTraceParent(TraceParent, LaunchContext))
			{
				OtelLite::Private::SetLaunchContext(LaunchContext);
				UE_LOG(LogOtelLite, Log, TEXT("Continuing trace %s from %s (parent span %s)."),
					*LaunchContext.TraceId.ToHex(), Source, *LaunchContext.SpanId.ToHex());
			}
			else
			{
				UE_LOG(LogOtelLite, Warning, TEXT("Ignoring malformed %s: '%s'"), Source, *TraceParent);
			}
		}
	}

	Exporter = MakeUnique<FOtelExporter>(MoveTemp(Config));
	OtelLite::Private::SetActiveExporter(Exporter.Get());

	// --- logs ------------------------------------------------------------------------
	if (Settings->bExportLogs && GLog != nullptr)
	{
		ELogVerbosity::Type MinVerbosity = ParseLogVerbosityFromString(Settings->LogMinVerbosity);
		if (MinVerbosity == ELogVerbosity::NoLogging)
		{
			MinVerbosity = ELogVerbosity::Warning;
		}
		LogDevice = MakeUnique<FOtelLogDevice>(*Exporter, MinVerbosity, Settings->LogExcludedCategories);
		UE_LOG(LogOtelLite, Log, TEXT("OtelLite logs -> %s/v1/logs (%s and more severe)"), *Endpoint, ToString(MinVerbosity));
		GLog->AddOutputDevice(LogDevice.Get()); // also replays the lines logged before this point
	}

	// --- metrics -------------------------------------------------------------------
	if (Settings->bExportMetrics)
	{
		FOtelMetricsConfig MetricsConfig;
		MetricsConfig.HitchThresholdMs = Settings->HitchThresholdMs;
		MetricsConfig.bSkipUnfocusedEditorFrames = Settings->bSkipUnfocusedEditorFrames;
		Metrics = MakeUnique<FOtelMetrics>(MetricsConfig);
		MetricsUrl = Endpoint + TEXT("/v1/metrics");

		EndFrameHandle = FCoreDelegates::OnEndFrame.AddRaw(this, &FOtelLiteModule::HandleEndFrame);
		MetricsTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateRaw(this, &FOtelLiteModule::TickMetricsExport),
			FMath::Max(Settings->MetricsExportIntervalSeconds, 1.0f));

		UE_LOG(LogOtelLite, Log, TEXT("OtelLite metrics -> %s every %.0f s (hitch > %.1f ms)"),
			*MetricsUrl, Settings->MetricsExportIntervalSeconds, Settings->HitchThresholdMs);
	}

	// --- automatic instrumentation ------------------------------------------------
	if (Settings->bTraceEngineInit)
	{
		EngineInitCompleteHandle = FCoreDelegates::OnFEngineLoopInitComplete.AddRaw(this, &FOtelLiteModule::HandleEngineLoopInitComplete);
	}
	if (Settings->bTraceLevelLoads)
	{
		PreLoadMapHandle = FCoreUObjectDelegates::PreLoadMapWithContext.AddRaw(this, &FOtelLiteModule::HandlePreLoadMap);
		PostLoadMapHandle = FCoreUObjectDelegates::PostLoadMapWithWorld.AddRaw(this, &FOtelLiteModule::HandlePostLoadMap);
	}

	// Flush before core modules (HTTP included) start shutting down.
	EnginePreExitHandle = FCoreDelegates::OnEnginePreExit.AddRaw(this, &FOtelLiteModule::HandleEnginePreExit);
}

void FOtelLiteModule::ShutdownModule()
{
	ShutdownTelemetry();
}

void FOtelLiteModule::HandleEngineLoopInitComplete()
{
	FOtelSpanOptions Options;
	Options.bUseCurrentContext = false;
	Options.Parent = FOtelTracer::GetLaunchContext(); // invalid (= new trace) unless launched with a traceparent
	Options.StartUnixNano = OtelLite::Clock::PlatformSecondsToUnixNano(GStartTime);

	FOtelSpan Span = FOtelTracer::StartSpan(GIsEditor ? TEXT("editor.startup") : TEXT("engine.init"), Options);
	Span.SetDoubleAttribute(TEXT("ue.startup.seconds"), FPlatformTime::Seconds() - GStartTime);
	Span.End();

	FOtelTracer::Flush();
}

void FOtelLiteModule::HandlePreLoadMap(const FWorldContext& WorldContext, const FString& MapName)
{
	if (LevelLoadSpan.IsActive())
	{
		LevelLoadSpan.SetStatus(EOtelStatusCode::Error, TEXT("Superseded by another map load"));
		LevelLoadSpan.End();
	}

	FOtelSpanOptions Options;
	Options.bUseCurrentContext = false;

	LevelLoadSpan = FOtelTracer::StartSpan(TEXT("level.load"), Options);
	LevelLoadSpan.SetStringAttribute(TEXT("ue.map.requested"), MapName);
	LevelLoadSpan.SetStringAttribute(TEXT("ue.world.type"), OtelLiteModulePrivate::WorldTypeToString(WorldContext.WorldType));
}

void FOtelLiteModule::HandlePostLoadMap(UWorld* World)
{
	if (!LevelLoadSpan.IsActive())
	{
		return;
	}

	if (World != nullptr)
	{
		LevelLoadSpan.SetStringAttribute(TEXT("ue.map.name"), World->GetMapName());
		LevelLoadSpan.SetIntAttribute(TEXT("ue.map.streaming_level_count"), World->GetStreamingLevels().Num());
	}
	else
	{
		LevelLoadSpan.SetStatus(EOtelStatusCode::Error, TEXT("LoadMap finished without a world"));
	}
	LevelLoadSpan.End();
}

void FOtelLiteModule::HandleEnginePreExit()
{
	ShutdownTelemetry();
}

void FOtelLiteModule::HandleEndFrame()
{
	if (Metrics.IsValid())
	{
		Metrics->RecordFrame();
	}
}

bool FOtelLiteModule::TickMetricsExport(float DeltaTime)
{
	ExportMetrics();
	return true; // keep ticking
}

void FOtelLiteModule::ExportMetrics()
{
	if (!Metrics.IsValid() || !Exporter.IsValid() || !IsInGameThread())
	{
		return;
	}
	// Game thread: snapshot only. The JSON is built on a background task (it used to cost ~0.5 ms here).
	OtelLite::SelfStats::FScope SelfTime(OtelLite::SelfStats::EOp::ExportMetrics);
	Exporter->PostJsonAsync(MetricsUrl,
		[Snapshot = Metrics->TakeSnapshot(), Resource = Exporter->GetResourceAttributes()]()
		{
			return FOtelMetrics::BuildPayload(Snapshot, *Resource);
		},
		TEXT("metrics"));
}

void FOtelLiteModule::LogSelfStats() const
{
	using namespace OtelLite::SelfStats;

	const FSnapshot Self = GetSnapshot();
	const uint64 Frames = Metrics.IsValid() ? Metrics->GetRecordedFrames() : 0;

	double GameThreadMs = 0.0; // CaptureLog (any thread) and BackgroundExport (worker) are not game-thread time
	for (int32 Index = 0; Index < static_cast<int32>(EOp::Count); ++Index)
	{
		const double TotalMs = FPlatformTime::ToSeconds64(Self.Cycles[Index]) * 1000.0;
		const double AvgUs = Self.Calls[Index] > 0 ? TotalMs * 1000.0 / static_cast<double>(Self.Calls[Index]) : 0.0;
		UE_LOG(LogOtelLite, Log, TEXT("OtelLite self time: %-14s %9.2f ms total, %8llu calls, %8.2f us/call"),
			GetName(static_cast<EOp>(Index)), TotalMs, Self.Calls[Index], AvgUs);
		if (static_cast<EOp>(Index) != EOp::CaptureLog && static_cast<EOp>(Index) != EOp::BackgroundExport)
		{
			GameThreadMs += TotalMs;
		}
	}
	if (Frames > 0)
	{
		UE_LOG(LogOtelLite, Log, TEXT("OtelLite self time on the game thread: %.2f ms over %llu frames = %.2f us/frame"),
			GameThreadMs, Frames, GameThreadMs * 1000.0 / static_cast<double>(Frames));
	}
}

void FOtelLiteModule::ShutdownTelemetry()
{
	if (!Exporter.IsValid())
	{
		return;
	}

	FCoreDelegates::OnFEngineLoopInitComplete.Remove(EngineInitCompleteHandle);
	FCoreUObjectDelegates::PreLoadMapWithContext.Remove(PreLoadMapHandle);
	FCoreUObjectDelegates::PostLoadMapWithWorld.Remove(PostLoadMapHandle);
	FCoreDelegates::OnEnginePreExit.Remove(EnginePreExitHandle);
	FCoreDelegates::OnEndFrame.Remove(EndFrameHandle);
	FTSTicker::GetCoreTicker().RemoveTicker(MetricsTickerHandle);

	if (LevelLoadSpan.IsActive())
	{
		LevelLoadSpan.SetStatus(EOtelStatusCode::Error, TEXT("Engine exited during map load"));
		LevelLoadSpan.End();
	}

	if (LogDevice.IsValid() && GLog != nullptr)
	{
		GLog->RemoveOutputDevice(LogDevice.Get()); // before the exporter it points to goes away
	}

	ExportMetrics(); // last cumulative values; the blocking flush below waits for this request too
	Exporter->Flush(/*bBlocking*/ true);
	LogSelfStats();

	OtelLite::Private::SetActiveExporter(nullptr);
	LogDevice.Reset();
	Metrics.Reset();
	Exporter.Reset();
}

IMPLEMENT_MODULE(FOtelLiteModule, OtelLite)
