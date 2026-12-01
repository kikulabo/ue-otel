#pragma once

#include "CoreMinimal.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "OtelLiteTypes.h"

/** OTLP/JSON encoding helpers shared by the trace and metric exporters. */
namespace OtelLiteJson
{
	/** OTLP/JSON: 64-bit integers go out as strings (JSON numbers are doubles and lose precision around 1.7e18). */
	FString UInt64ToString(uint64 Value);

	TArray<TSharedPtr<FJsonValue>> MakeAttributes(const TArray<FOtelAttribute>& Attributes);

	/** {"resource":{"attributes":[...]}, "<ScopeArrayField>":[{"scope":{name,version}, "<ItemsField>":Items}]} */
	TSharedRef<FJsonObject> MakeResourceEnvelope(
		const TArray<FOtelAttribute>& ResourceAttributes,
		const TCHAR* ScopeArrayField,
		const TCHAR* ItemsField,
		const TArray<TSharedPtr<FJsonValue>>& Items);

	/** Condensed (single-line) JSON. */
	FString Serialize(const TSharedRef<FJsonObject>& Root);
}
