// Copyright (c) 2025 Xsolla Inc. All Rights Reserved.
// This is licensed software from Xsolla Inc. Powered by AccelByte.
// For limitation and restriction, contact your company contract manager.

using UnrealBuildTool;

public class XsollaAccelByteSdk : ModuleRules
{
    public XsollaAccelByteSdk(ReadOnlyTargetRules Target) : base(Target)
    {
        PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

        PublicDependencyModuleNames.AddRange(
            new string[]
            {
                "Core",
                "CoreUObject",
                "Engine",
                "DeveloperSettings",
                "OnlineSubsystem",
                "OnlineSubsystemUtils",
                "AccelByteUe4Sdk",
                "AccelByteNetworkUtilities",
                "OnlineSubsystemAccelByte",
                "OnlineSubsystemSteam",
                "XsollaLogin"
            }
        );

        PrivateDependencyModuleNames.AddRange(
            new string[]
            {
                "HTTP",
                "Json",
                "Sockets",
                "Networking"
            }
        );

        // The Xsolla ID login flow needs a system browser and a loopback listener, so it is desktop only.
        if (Target.Platform == UnrealTargetPlatform.Win64 || Target.Platform == UnrealTargetPlatform.Mac || Target.Platform == UnrealTargetPlatform.Linux)
        {
            PrivateDependencyModuleNames.Add("OpenSSL");
            PrivateDefinitions.Add("XSOLLA_ID_LOOPBACK_SUPPORTED=1");
        }
        else
        {
            PrivateDefinitions.Add("XSOLLA_ID_LOOPBACK_SUPPORTED=0");
        }
    }
}
