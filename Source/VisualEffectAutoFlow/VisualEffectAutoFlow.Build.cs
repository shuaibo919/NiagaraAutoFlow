using UnrealBuildTool;

public class VisualEffectAutoFlow : ModuleRules
{
	public VisualEffectAutoFlow(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;
		bWarningsAsErrors = true;
		CppCompileWarningSettings.ShadowVariableWarningLevel = WarningLevel.Error;

		if (Target.bBuildEditor)
		{
			OptimizeCode = CodeOptimization.InShippingBuildsOnly;
		}

		// Cascade particle types moved out of Engine in 5.9. Asset preview still uses the editor subsystem.
		if (Target.Version.MajorVersion > 5 || (Target.Version.MajorVersion == 5 && Target.Version.MinorVersion >= 9))
		{
			PrivateDependencyModuleNames.Add("CascadeRuntime");
		}

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"DeveloperSettings",
			"Json",
			"JsonUtilities",
			"AssetRegistry",
			"UnrealEd",
			"PropertyEditor",
			"ContentBrowser",
			"InputCore",
			"ImageCore",
			"Slate",
			"SlateCore",
			"ToolMenus",
			"DesktopPlatform",
			"RHI",
			"RenderCore",
			"Renderer",
			"Niagara",
			"NiagaraCore",
			"NiagaraShader",
			"NiagaraEditor",
		});
	}
}
