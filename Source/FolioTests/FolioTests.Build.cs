using UnrealBuildTool;

public class FolioTests : ModuleRules
{
	public FolioTests(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"FieldNotification",
			"Folio",
			"InputCore",
			"Slate",
			"SlateCore",
			"UMG",
		});
	}
}
