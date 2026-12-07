// Copyright 2026 Sulley. All Rights Reserved.

using UnrealBuildTool;

public class ComposableCameraSystem : ModuleRules
{
	public ComposableCameraSystem(ReadOnlyTargetRules Target) : base(Target)
	{		
		PublicDependencyModuleNames.AddRange(
			new string[] {
                "Core",
                "CoreUObject",
                "Engine",
                "InputCore",
                "RenderCore",
                "CinematicCamera",
                "EngineCameras",
                "EnhancedInput",
                "LevelSequence",
                "MovieScene",
                "GameplayTags",
                "MovieSceneTracks",
                "DeveloperSettings"
            }
			);

		PrivateDependencyModuleNames.Add("PhysicsCore");

		if (Target.Configuration != UnrealTargetConfiguration.Shipping)
		{
			// Non-shipping debug HUD mouse hover (Slate/SlateCore) and CCS.Dump.* clipboard copy (ApplicationCore).
			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"Slate",
					"SlateCore",
					"ApplicationCore"
				});
		}

		if (Target.bBuildEditor)
		{
			// Editor-only Rewind Debugger trace emission. Non-editor runtime /
			// packaged targets compile the trace writers out and do not need TraceLog.
			PublicDependencyModuleNames.Add("TraceLog");
			PrivateDependencyModuleNames.Add("UnrealEd");
			// Read-only native asset validation checks soft references without loading packages.
			PrivateDependencyModuleNames.Add("AssetRegistry");
		}
	}
}
