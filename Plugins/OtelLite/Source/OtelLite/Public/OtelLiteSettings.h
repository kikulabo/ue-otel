#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"
#include "OtelLiteSettings.generated.h"

/**
 * Project Settings > Plugins > OtelLite.
 * Stored in Config/DefaultGame.ini under [/Script/OtelLite.OtelLiteSettings].
 *
 * Read once at startup. Overrides, strongest last:
 *   standard OTel env vars: OTEL_SDK_DISABLED=true, OTEL_EXPORTER_OTLP_ENDPOINT, OTEL_SERVICE_NAME
 *   command line:           -NoOtel, -OtelEndpoint=http://127.0.0.1:4318
 */
UCLASS(Config = Game, DefaultConfig, meta = (DisplayName = "OtelLite"))
class OTELLITE_API UOtelLiteSettings : public UDeveloperSettings
{
	GENERATED_BODY()

public:
	virtual FName GetCategoryName() const override { return TEXT("Plugins"); }

	UPROPERTY(Config, EditAnywhere, Category = "General", meta = (ConfigRestartRequired = true))
	bool bEnabled = true;

	/** service.name. Empty = project name. */
	UPROPERTY(Config, EditAnywhere, Category = "General", meta = (ConfigRestartRequired = true))
	FString ServiceName;

	/** service.version. Empty = FApp::GetBuildVersion(). */
	UPROPERTY(Config, EditAnywhere, Category = "General", meta = (ConfigRestartRequired = true))
	FString ServiceVersion;

	/** deployment.environment.name */
	UPROPERTY(Config, EditAnywhere, Category = "General", meta = (ConfigRestartRequired = true))
	FString DeploymentEnvironment = TEXT("local");

	/** OTLP/HTTP base URL; "/v1/traces" and "/v1/metrics" are appended. Prefer 127.0.0.1 over localhost (localhost may try ::1 first). */
	UPROPERTY(Config, EditAnywhere, Category = "Export", meta = (ConfigRestartRequired = true))
	FString Endpoint = TEXT("http://127.0.0.1:4318");

	/** Extra HTTP headers, e.g. auth for a hosted backend. Do not commit secrets to DefaultGame.ini. */
	UPROPERTY(Config, EditAnywhere, Category = "Export", meta = (ConfigRestartRequired = true))
	TMap<FString, FString> Headers;

	UPROPERTY(Config, EditAnywhere, Category = "Export", meta = (ClampMin = "0.5", ConfigRestartRequired = true))
	float FlushIntervalSeconds = 5.0f;

	UPROPERTY(Config, EditAnywhere, Category = "Export", meta = (ClampMin = "1", ConfigRestartRequired = true))
	int32 MaxExportBatchSize = 512;

	/** Spans beyond this are dropped (and counted) instead of growing memory without bound. */
	UPROPERTY(Config, EditAnywhere, Category = "Export", meta = (ClampMin = "1", ConfigRestartRequired = true))
	int32 MaxQueueSize = 4096;

	/** Emits "engine.init" / "editor.startup" from process start to the end of engine init. */
	UPROPERTY(Config, EditAnywhere, Category = "Instrumentation", meta = (ConfigRestartRequired = true))
	bool bTraceEngineInit = true;

	/** Emits a "level.load" span for every LoadMap (not for the initial PIE world). */
	UPROPERTY(Config, EditAnywhere, Category = "Instrumentation", meta = (ConfigRestartRequired = true))
	bool bTraceLevelLoads = true;

	/**
	 * Built-in metrics sent to /v1/metrics: frame time histogram, per-stage (game/render/rhi/gpu) times,
	 * hitch count, process memory and texture memory.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Metrics", meta = (ConfigRestartRequired = true))
	bool bExportMetrics = true;

	UPROPERTY(Config, EditAnywhere, Category = "Metrics", meta = (ClampMin = "1.0", ConfigRestartRequired = true))
	float MetricsExportIntervalSeconds = 10.0f;

	/** Frames longer than this are counted in ue.frame.hitches. */
	UPROPERTY(Config, EditAnywhere, Category = "Metrics", meta = (ClampMin = "1.0", ConfigRestartRequired = true))
	float HitchThresholdMs = 50.0f;

	/** The editor throttles to a few fps while unfocused; skip those frames so they don't look like hitches. */
	UPROPERTY(Config, EditAnywhere, Category = "Metrics", meta = (ConfigRestartRequired = true))
	bool bSkipUnfocusedEditorFrames = true;

	/**
	 * Sends UE log lines to /v1/logs. Lines logged inside a span carry its trace id (log -> trace in Grafana).
	 * Startup lines logged before the plugin loaded are included (UE replays its backlog).
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Logs", meta = (ConfigRestartRequired = true))
	bool bExportLogs = true;

	/** Least severe verbosity sent: Fatal, Error, Warning, Display, Log, Verbose, VeryVerbose. "Log" and below are very chatty. */
	UPROPERTY(Config, EditAnywhere, Category = "Logs", meta = (ConfigRestartRequired = true))
	FString LogMinVerbosity = TEXT("Warning");

	/** Log categories never sent (LogOtelLite and LogHttp are always excluded to avoid feedback loops). */
	UPROPERTY(Config, EditAnywhere, Category = "Logs", meta = (ConfigRestartRequired = true))
	TArray<FString> LogExcludedCategories;

	/** Logs every OTLP payload to the Output Log. Debugging only. */
	UPROPERTY(Config, EditAnywhere, Category = "Debug")
	bool bLogPayloads = false;
};
