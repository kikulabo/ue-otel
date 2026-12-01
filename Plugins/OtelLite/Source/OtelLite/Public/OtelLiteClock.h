#pragma once

#include "CoreMinimal.h"

namespace OtelLite::Clock
{
	/**
	 * Wall-clock time in Unix epoch nanoseconds.
	 * FDateTime::UtcNow() is only ~1 ms resolution on Windows, so it is sampled once as an anchor
	 * and then advanced with FPlatformTime::Seconds() (QueryPerformanceCounter).
	 */
	OTELLITE_API uint64 NowUnixNano();

	/** Converts an FPlatformTime::Seconds() value (e.g. GStartTime) to Unix epoch nanoseconds. */
	OTELLITE_API uint64 PlatformSecondsToUnixNano(double PlatformSeconds);
}
