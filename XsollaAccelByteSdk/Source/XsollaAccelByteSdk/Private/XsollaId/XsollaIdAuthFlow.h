// Copyright (c) 2026 Xsolla Inc. All Rights Reserved.
// This is licensed software from Xsolla Inc. Powered by AccelByte.
// For limitation and restriction, contact your company contract manager.

#pragma once

#include "CoreMinimal.h"
#include "Containers/Ticker.h"
#include "Interfaces/IHttpRequest.h"

class FSocket;

struct FXsollaIdConfig
{
    FString Issuer;
    FString ClientId;
    FString Scope;
    FString RedirectHost = TEXT("127.0.0.1");
    int32 RedirectPort = 0;
    FString RedirectPath;
    int32 TimeoutSeconds = 300;
};

struct FXsollaIdTokens
{
    FString IdToken;
    FString AccessToken;
    FString RefreshToken;
    int64 ExpiresAt = 0;
};

/**
 * Runs the Xsolla ID OpenID Connect authorization code flow with PKCE for a desktop game (RFC 7636, RFC 8252).
 *
 * Opens the system browser on the Xsolla ID login page, receives the authorization code on a loopback listener
 * at http://127.0.0.1:<port><path> (the redirect URI may name the host localhost), exchanges it for tokens,
 * and checks the id_token claims. The id_token signature
 * is not verified here: the token comes straight from the token endpoint over TLS, and AGS IAM verifies the signature.
 *
 * One instance runs one login. All callbacks run on the game thread.
 */
class FXsollaIdAuthFlow final : public TSharedFromThis<FXsollaIdAuthFlow, ESPMode::ThreadSafe>
{
public:
    using FOnSuccess = TFunction<void(const FXsollaIdTokens&)>;
    using FOnFailed = TFunction<void(const FString& Code, const FString& Description)>;
    using FOnCancelled = TFunction<void()>;

    ~FXsollaIdAuthFlow();

    void Start(const FXsollaIdConfig& InConfig, FOnSuccess InOnSuccess, FOnFailed InOnFailed, FOnCancelled InOnCancelled);

    /** Stops the flow and calls OnCancelled. The flow cannot detect a closed browser tab, so the game calls this instead. */
    void Cancel();

    bool IsRunning() const;

    static FString Base64UrlEncode(const TArray<uint8>& Bytes);
    static bool Base64UrlDecode(const FString& Encoded, TArray<uint8>& OutBytes);

    /** BASE64URL(SHA256(ASCII(CodeVerifier))), the S256 method of RFC 7636 section 4.2. */
    static FString CreateCodeChallenge(const FString& InCodeVerifier);

    /** Checks iss, aud, azp, exp and nonce of an id_token, as in OpenID Connect Core section 3.1.3.7. */
    static bool ValidateIdTokenClaims(const FString& IdToken, const FXsollaIdConfig& Config, const FString& ExpectedNonce, int64 NowUnixSeconds, FString& OutError);

private:
    struct FPendingConnection
    {
        FSocket* Socket = nullptr;
        TArray<uint8> Buffer;
        double AcceptedAt = 0.0;
    };

    enum class EStage : uint8
    {
        Idle,
        WaitingForCallback,
        ExchangingCode,
        Finished
    };

    bool StartListener(FString& OutError);
    void StopListener();
    bool Tick(float DeltaTime);
    bool ReadConnection(FPendingConnection& Connection);
    void HandleCallbackRequest(FPendingConnection& Connection, const FString& RequestTarget);
    void ExchangeCode(const FString& Code);
    void HandleTokenResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully);

    void Succeed(const FXsollaIdTokens& Tokens);
    void Fail(const FString& Code, const FString& Description);
    void Stop();

    FString GetIssuer() const;
    FString GetRedirectUri() const;

    FXsollaIdConfig Config;
    EStage Stage = EStage::Idle;

    FString CodeVerifier;
    FString State;
    FString Nonce;

    FSocket* ListenSocket = nullptr;
    int32 ListenPort = 0;
    TArray<FPendingConnection> Connections;
    FTSTicker::FDelegateHandle TickerHandle;
    double StartedAt = 0.0;

    TSharedPtr<IHttpRequest, ESPMode::ThreadSafe> TokenRequest;

    FOnSuccess OnSuccess;
    FOnFailed OnFailed;
    FOnCancelled OnCancelled;
};
