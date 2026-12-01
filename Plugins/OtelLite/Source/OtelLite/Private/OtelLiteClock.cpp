#include "OtelLiteClock.h"

#include "HAL/PlatformTime.h"
#include "Misc/DateTime.h"

namespace OtelLiteClockPrivate
{
	struct FClockAnchor
	{
		double PlatformSeconds = 0.0;
		int64 UnixNano = 0;

		FClockAnchor()
		{
			const FDateTime UtcNow = FDateTime::UtcNow();
			PlatformSeconds = FPlatformTime::Seconds();
			// FDateTime ticks are 100 ns units.
			UnixNano = (UtcNow.GetTicks() - FDateTime(1970, 1, 1).GetTicks()) * 100;
		}
	};

	const FClockAnchor& GetAnchor()
	{
		static const FClockAnchor Anchor;
		return Anchor;
	}
}

namespace OtelLite::Clock
{
	uint64 PlatformSecondsToUnixNano(double PlatformSeconds)
	{
		const OtelLiteClockPrivate::FClockAnchor& Anchor = OtelLiteClockPrivate::GetAnchor();
		const int64 DeltaNano = static_cast<int64>((PlatformSeconds - Anchor.PlatformSeconds) * 1e9);
		return static_cast<uint64>(Anchor.UnixNano + DeltaNano);
	}

	uint64 NowUnixNano()
	{
		return PlatformSecondsToUnixNano(FPlatformTime::Seconds());
	}
}
