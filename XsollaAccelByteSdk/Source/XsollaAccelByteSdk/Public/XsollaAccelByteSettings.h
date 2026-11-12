// Copyright (c) 2025 Xsolla Inc. All Rights Reserved.
// This is licensed software from Xsolla Inc. Powered by AccelByte.
// For limitation and restriction, contact your company contract manager.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DeveloperSettings.h"

#include "XsollaAccelByteSettings.generated.h"

UCLASS(Config = Engine, DefaultConfig, meta = (DisplayName = "Xsolla AccelByte SDK"))
class XSOLLAACCELBYTESDK_API UXsollaAccelByteSettings : public UDeveloperSettings
{
    GENERATED_BODY()

public:
    UXsollaAccelByteSettings();

    virtual FName GetContainerName() const override;
    virtual FName GetCategoryName() const override;
    virtual FName GetSectionName() const override;

    UPROPERTY(Config, EditAnywhere, Category = "Xsolla AccelByte")
    FString XsollaPlatformId = TEXT("xsolla");

    UPROPERTY(Config, EditAnywhere, Category = "Xsolla AccelByte")
    bool bCreateHeadlessAccount = true;

    /** AGS platform ID that accepts Xsolla ID id_tokens. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdPlatformId = TEXT("xsollaid");

    /** Xsolla ID issuer. The authorization and token endpoints are built from it. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdIssuer = TEXT("https://id.xsolla.com");

    /** Xsolla ID public client ID. Must match the Client ID configured for the game namespace in the AGS Admin Portal. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdClientId;

    /** Space-separated scopes. openid is required for the id_token; profile and email give AGS the player's name, picture and email. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdScope = TEXT("openid profile email");

    /**
     * Host of the redirect URI. Keep 127.0.0.1 (RFC 8252 section 8.3). Use localhost only to match a redirect URI that is
     * registered with localhost, for example during testing. The listener always binds 127.0.0.1.
     */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdRedirectHost = TEXT("127.0.0.1");

    /**
     * Loopback port for the redirect URI http://<host>:<port><path>. Set it to the port of the registered redirect URI:
     * Xsolla ID matches the redirect URI exactly, port included. 0 lets the OS pick a free port.
     */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID", meta = (ClampMin = "0", ClampMax = "65535"))
    int32 XsollaIdRedirectPort = 0;

    /** Path of the loopback redirect URI. Must match the redirect URI registered for the Xsolla ID client. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID")
    FString XsollaIdRedirectPath = TEXT("/callback");

    /** Time the player has to finish the Xsolla ID login in the browser. */
    UPROPERTY(Config, EditAnywhere, Category = "Xsolla ID", meta = (ClampMin = "1"))
    int32 XsollaIdLoginTimeoutSeconds = 300;
};
