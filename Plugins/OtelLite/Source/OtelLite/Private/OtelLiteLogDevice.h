#pragma once

#include "CoreMinimal.h"
#include "Misc/OutputDevice.h"

class FOtelExporter;

/**
 * Forwards UE log lines (UE_LOG) to the exporter as OTLP log records.
 * - Called from any thread; only filters, copies and enqueues (no I/O).
 * - Lines logged inside an OTEL_SCOPED_SPAN carry that span's trace/span id.
 * - LogOtelLite and LogHttp are never captured: OtelLite's own export warnings (and HTTP errors while the
 *   collector is down) would otherwise produce more logs to export, forever.
 */
class FOtelLogDevice : public FOutputDevice
{
public:
	FOtelLogDevice(FOtelExporter& InExporter, ELogVerbosity::Type InMinVerbosity, const TArray<FString>& InExcludedCategories);

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override;
	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category, const double Time) override;
	virtual bool CanBeUsedOnAnyThread() const override { return true; }
	virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

private:
	FOtelExporter& Exporter; // the module removes this device from GLog before destroying the exporter
	ELogVerbosity::Type MinVerbosity;
	TSet<FName> ExcludedCategories; // read-only after construction
};
