using UnrealBuildTool;

public class OtelLite : ModuleRules
{
	public OtelLite(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;

		PublicDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
		});

		// No third-party libraries on purpose: OTLP/HTTP + JSON only needs the engine's own HTTP and Json modules.
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"HTTP",
			"Json",
			"RenderCore", // GGameThreadTime / GRenderThreadTime / GRHIThreadTime
			"RHI",        // GPU frame time, texture memory stats
		});
	}
}
