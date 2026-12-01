#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Modules/ModuleInterface.h"
#include "OtelLiteSpan.h"

class FOtelExporter;
class FOtelLogDevice;
class FOtelMetrics;
class UWorld;
struct FWorldContext;

class FOtelLiteModule : public IModuleInterface
{
public:
	FOtelLiteModule();
	virtual ~FOtelLiteModule() override;

	virtual void StartupModule() override;
	virtual void ShutdownModule() override;

private:
	void HandleEngineLoopInitComplete();
	void HandlePreLoadMap(const FWorldContext& WorldContext, const FString& MapName);
	void HandlePostLoadMap(UWorld* World);
	void HandleEnginePreExit();
	void HandleEndFrame();
	bool TickMetricsExport(float DeltaTime);
	void ExportMetrics();
	void LogSelfStats() const;

	/** Idempotent: unbinds delegates, ends open spans, exports metrics and flushes (blocking). */
	void ShutdownTelemetry();

	TUniquePtr<FOtelExporter> Exporter;
	TUniquePtr<FOtelMetrics> Metrics;
	TUniquePtr<FOtelLogDevice> LogDevice;
	FString MetricsUrl;
	FOtelSpan LevelLoadSpan;

	FDelegateHandle EndFrameHandle;
	FTSTicker::FDelegateHandle MetricsTickerHandle;

	FDelegateHandle EngineInitCompleteHandle;
	FDelegateHandle PreLoadMapHandle;
	FDelegateHandle PostLoadMapHandle;
	FDelegateHandle EnginePreExitHandle;
};
