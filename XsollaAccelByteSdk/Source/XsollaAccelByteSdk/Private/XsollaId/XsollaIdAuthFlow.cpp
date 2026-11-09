// Copyright (c) 2026 Xsolla Inc. All Rights Reserved.
// This is licensed software from Xsolla Inc. Powered by AccelByte.
// For limitation and restriction, contact your company contract manager.

#include "XsollaId/XsollaIdAuthFlow.h"

#include "Common/TcpSocketBuilder.h"
#include "Dom/JsonObject.h"
#include "GenericPlatform/GenericPlatformHttp.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Interfaces/IPv4/IPv4Address.h"
#include "Interfaces/IPv4/IPv4Endpoint.h"
#include "Misc/Base64.h"
#include "Misc/DateTime.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

#if XSOLLA_ID_LOOPBACK_SUPPORTED
#if PLATFORM_WINDOWS
#include "Windows/AllowWindowsPlatformTypes.h"
#endif
// OpenSSL declares a global UI type that clashes with the UI namespace of Unreal Engine.
#define UI XSOLLA_ID_OPENSSL_UI
THIRD_PARTY_INCLUDES_START
#include <openssl/evp.h>
#include <openssl/rand.h>
THIRD_PARTY_INCLUDES_END
#undef UI
#if PLATFORM_WINDOWS
#include "Windows/HideWindowsPlatformTypes.h"
#endif
#endif

DEFINE_LOG_CATEGORY_STATIC(LogXsollaIdAuthFlow, Log, All);

namespace
{
    // 32 random bytes give a 43-character code_verifier, the minimum length of RFC 7636 section 4.1.
    constexpr int32 RandomValueByteCount = 32;
    constexpr float TickIntervalSeconds = 0.1f;
    constexpr double ConnectionTimeoutSeconds = 10.0;
    constexpr int32 MaxRequestBytes = 16 * 1024;
    // Allowance for a wrong clock on the player's machine. AGS IAM checks exp again with its own clock.
    constexpr int64 ExpiryLeewaySeconds = 300;
    // The token request is not retried: the authorization code works only once (RFC 6749 section 4.1.2).
    constexpr float TokenRequestTimeoutSeconds = 30.0f;

    const TCHAR* PlatformUnsupportedCode = TEXT("xsolla-id-platform-unsupported");
    const TCHAR* ConfigInvalidCode = TEXT("xsolla-id-config-invalid");
    const TCHAR* ListenerFailedCode = TEXT("xsolla-id-listener-failed");
    const TCHAR* BrowserFailedCode = TEXT("xsolla-id-browser-failed");
    const TCHAR* TimeoutCode = TEXT("xsolla-id-login-timeout");
    const TCHAR* AuthorizationFailedCode = TEXT("xsolla-id-authorization-failed");
    const TCHAR* TokenExchangeFailedCode = TEXT("xsolla-id-token-exchange-failed");
    const TCHAR* TokenInvalidCode = TEXT("xsolla-id-token-invalid");
    const TCHAR* InternalErrorCode = TEXT("xsolla-id-internal-error");

    const TCHAR* SuccessPage = TEXT("<!doctype html><html><head><meta charset=\"utf-8\"><title>Xsolla ID</title></head>"
        "<body style=\"font-family:sans-serif;text-align:center;margin-top:4em\"><h2>Login complete</h2>"
        "<p>You can close this window and return to the game.</p></body></html>");
    const TCHAR* FailurePage = TEXT("<!doctype html><html><head><meta charset=\"utf-8\"><title>Xsolla ID</title></head>"
        "<body style=\"font-family:sans-serif;text-align:center;margin-top:4em\"><h2>Login failed</h2>"
        "<p>Close this window and try again in the game.</p></body></html>");

    bool GenerateRandomBytes(int32 Count, TArray<uint8>& OutBytes)
    {
#if XSOLLA_ID_LOOPBACK_SUPPORTED
        OutBytes.SetNumUninitialized(Count);
        return RAND_bytes(OutBytes.GetData(), Count) == 1;
#else
        return false;
#endif
    }

    bool CreateRandomValue(FString& OutValue)
    {
        TArray<uint8> Bytes;
        if (!GenerateRandomBytes(RandomValueByteCount, Bytes))
        {
            return false;
        }
        OutValue = FXsollaIdAuthFlow::Base64UrlEncode(Bytes);
        return true;
    }

    void AppendQueryParam(FString& Query, const FString& Key, const FString& Value)
    {
        if (!Query.IsEmpty())
        {
            Query += TEXT("&");
        }
        Query += FGenericPlatformHttp::UrlEncode(Key) + TEXT("=") + FGenericPlatformHttp::UrlEncode(Value);
    }

    TMap<FString, FString> ParseQuery(const FString& Query)
    {
        TMap<FString, FString> Params;
        TArray<FString> Pairs;
        Query.ParseIntoArray(Pairs, TEXT("&"), true);
        for (const FString& Pair : Pairs)
        {
            FString Key;
            FString Value;
            if (!Pair.Split(TEXT("="), &Key, &Value))
            {
                Key = Pair;
            }
            Params.Add(FGenericPlatformHttp::UrlDecode(Key.Replace(TEXT("+"), TEXT(" "))), FGenericPlatformHttp::UrlDecode(Value.Replace(TEXT("+"), TEXT(" "))));
        }
        return Params;
    }

    void SendHttpResponse(FSocket* Socket, int32 StatusCode, const TCHAR* StatusText, const TCHAR* Body)
    {
        const FTCHARToUTF8 BodyUtf8(Body);
        const FString Header = FString::Printf(TEXT("HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %d\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n"),
            StatusCode, StatusText, BodyUtf8.Length());
        const FTCHARToUTF8 HeaderUtf8(*Header);

        TArray<uint8> Payload;
        Payload.Append(reinterpret_cast<const uint8*>(HeaderUtf8.Get()), HeaderUtf8.Length());
        Payload.Append(reinterpret_cast<const uint8*>(BodyUtf8.Get()), BodyUtf8.Length());

        int32 Offset = 0;
        int32 Attempts = 0;
        while (Offset < Payload.Num() && Attempts++ < 50)
        {
            int32 BytesSent = 0;
            if (!Socket->Send(Payload.GetData() + Offset, Payload.Num() - Offset, BytesSent))
            {
                break;
            }
            Offset += BytesSent;
        }
    }

    void CloseSocket(FSocket*& Socket)
    {
        if (Socket)
        {
            Socket->Close();
            ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->DestroySocket(Socket);
            Socket = nullptr;
        }
    }
}

FXsollaIdAuthFlow::~FXsollaIdAuthFlow()
{
    OnSuccess = nullptr;
    OnFailed = nullptr;
    OnCancelled = nullptr;
    Stop();
}

void FXsollaIdAuthFlow::Start(const FXsollaIdConfig& InConfig, FOnSuccess InOnSuccess, FOnFailed InOnFailed, FOnCancelled InOnCancelled)
{
    Config = InConfig;
    OnSuccess = MoveTemp(InOnSuccess);
    OnFailed = MoveTemp(InOnFailed);
    OnCancelled = MoveTemp(InOnCancelled);

#if !XSOLLA_ID_LOOPBACK_SUPPORTED
    Fail(PlatformUnsupportedCode, TEXT("Xsolla ID browser login is only supported on Windows, Mac and Linux. Use LoginWithXsollaIdToken instead."));
    return;
#else
    if (Config.ClientId.IsEmpty() || GetIssuer().IsEmpty())
    {
        Fail(ConfigInvalidCode, TEXT("Set XsollaIdClientId and XsollaIdIssuer in the Xsolla AccelByte SDK settings."));
        return;
    }
    // The token request carries the PKCE code_verifier and returns the tokens, so it must not go over plain HTTP.
    if (!GetIssuer().StartsWith(TEXT("https://"), ESearchCase::IgnoreCase))
    {
        Fail(ConfigInvalidCode, TEXT("XsollaIdIssuer must be an https:// URL."));
        return;
    }
    if (!Config.Scope.Contains(TEXT("openid")))
    {
        Fail(ConfigInvalidCode, TEXT("XsollaIdScope must contain openid, otherwise Xsolla ID does not return an id_token."));
        return;
    }
    if (Config.RedirectHost.IsEmpty())
    {
        Config.RedirectHost = TEXT("127.0.0.1");
    }
    // The listener binds the IPv4 loopback address, so the redirect must resolve to it.
    if (Config.RedirectHost != TEXT("127.0.0.1") && Config.RedirectHost != TEXT("localhost"))
    {
        Fail(ConfigInvalidCode, TEXT("XsollaIdRedirectHost must be 127.0.0.1 or localhost."));
        return;
    }
    if (Config.RedirectPort < 0 || Config.RedirectPort > 65535)
    {
        Fail(ConfigInvalidCode, TEXT("XsollaIdRedirectPort must be between 0 and 65535."));
        return;
    }
    if (!Config.RedirectPath.StartsWith(TEXT("/")))
    {
        Config.RedirectPath = TEXT("/") + Config.RedirectPath;
    }

    if (!CreateRandomValue(CodeVerifier) || !CreateRandomValue(State) || !CreateRandomValue(Nonce))
    {
        Fail(InternalErrorCode, TEXT("Failed to generate random values for the login request."));
        return;
    }

    FString ListenerError;
    if (!StartListener(ListenerError))
    {
        Fail(ListenerFailedCode, ListenerError);
        return;
    }

    FString Query;
    AppendQueryParam(Query, TEXT("response_type"), TEXT("code"));
    AppendQueryParam(Query, TEXT("client_id"), Config.ClientId);
    AppendQueryParam(Query, TEXT("redirect_uri"), GetRedirectUri());
    AppendQueryParam(Query, TEXT("scope"), Config.Scope);
    AppendQueryParam(Query, TEXT("state"), State);
    AppendQueryParam(Query, TEXT("nonce"), Nonce);
    AppendQueryParam(Query, TEXT("code_challenge"), CreateCodeChallenge(CodeVerifier));
    AppendQueryParam(Query, TEXT("code_challenge_method"), TEXT("S256"));
    const FString AuthorizeUrl = GetIssuer() + TEXT("/oauth2/auth?") + Query;

    Stage = EStage::WaitingForCallback;
    StartedAt = FPlatformTime::Seconds();
    TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSP(this, &FXsollaIdAuthFlow::Tick), TickIntervalSeconds);

    // The URL carries only one-time values and the code challenge, never the code verifier.
    UE_LOG(LogXsollaIdAuthFlow, Verbose, TEXT("Opening the Xsolla ID login page: %s"), *AuthorizeUrl);

    FString LaunchError;
    FPlatformProcess::LaunchURL(*AuthorizeUrl, nullptr, &LaunchError);
    if (!LaunchError.IsEmpty())
    {
        UE_LOG(LogXsollaIdAuthFlow, Warning, TEXT("Open the Xsolla ID login page manually: %s"), *AuthorizeUrl);
        Fail(BrowserFailedCode, FString::Printf(TEXT("Failed to open the system browser: %s"), *LaunchError));
    }
#endif
}

void FXsollaIdAuthFlow::Cancel()
{
    if (!IsRunning())
    {
        return;
    }

    const TSharedRef<FXsollaIdAuthFlow, ESPMode::ThreadSafe> KeepAlive = AsShared();
    Stop();
    const FOnCancelled Callback = MoveTemp(OnCancelled);
    OnSuccess = nullptr;
    OnFailed = nullptr;
    if (Callback)
    {
        Callback();
    }
}

bool FXsollaIdAuthFlow::IsRunning() const
{
    return Stage == EStage::WaitingForCallback || Stage == EStage::ExchangingCode;
}

FString FXsollaIdAuthFlow::Base64UrlEncode(const TArray<uint8>& Bytes)
{
    FString Encoded = FBase64::Encode(Bytes);
    Encoded.ReplaceInline(TEXT("+"), TEXT("-"), ESearchCase::CaseSensitive);
    Encoded.ReplaceInline(TEXT("/"), TEXT("_"), ESearchCase::CaseSensitive);
    while (Encoded.RemoveFromEnd(TEXT("=")))
    {
    }
    return Encoded;
}

bool FXsollaIdAuthFlow::Base64UrlDecode(const FString& Encoded, TArray<uint8>& OutBytes)
{
    FString Standard = Encoded.Replace(TEXT("-"), TEXT("+"), ESearchCase::CaseSensitive).Replace(TEXT("_"), TEXT("/"), ESearchCase::CaseSensitive);
    while (Standard.Len() % 4 != 0)
    {
        Standard += TEXT("=");
    }
    return FBase64::Decode(Standard, OutBytes);
}

FString FXsollaIdAuthFlow::CreateCodeChallenge(const FString& InCodeVerifier)
{
#if XSOLLA_ID_LOOPBACK_SUPPORTED
    const FTCHARToUTF8 VerifierUtf8(*InCodeVerifier);
    uint8 Digest[EVP_MAX_MD_SIZE];
    unsigned int DigestLength = 0;
    if (EVP_Digest(VerifierUtf8.Get(), VerifierUtf8.Length(), Digest, &DigestLength, EVP_sha256(), nullptr) != 1)
    {
        return FString();
    }
    return Base64UrlEncode(TArray<uint8>(Digest, static_cast<int32>(DigestLength)));
#else
    return FString();
#endif
}

bool FXsollaIdAuthFlow::ValidateIdTokenClaims(const FString& IdToken, const FXsollaIdConfig& InConfig, const FString& ExpectedNonce, int64 NowUnixSeconds, FString& OutError)
{
    TArray<FString> Parts;
    IdToken.ParseIntoArray(Parts, TEXT("."), false);
    if (Parts.Num() != 3)
    {
        OutError = TEXT("id_token is not a JWT.");
        return false;
    }

    TArray<uint8> PayloadBytes;
    if (!Base64UrlDecode(Parts[1], PayloadBytes))
    {
        OutError = TEXT("id_token payload is not valid base64url.");
        return false;
    }

    const FUTF8ToTCHAR PayloadText(reinterpret_cast<const ANSICHAR*>(PayloadBytes.GetData()), PayloadBytes.Num());
    TSharedPtr<FJsonObject> Claims;
    const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(FString(PayloadText.Length(), PayloadText.Get()));
    if (!FJsonSerializer::Deserialize(Reader, Claims) || !Claims.IsValid())
    {
        OutError = TEXT("id_token payload is not JSON.");
        return false;
    }

    FString ExpectedIssuer = InConfig.Issuer;
    ExpectedIssuer.RemoveFromEnd(TEXT("/"));
    FString Issuer;
    Claims->TryGetStringField(TEXT("iss"), Issuer);
    Issuer.RemoveFromEnd(TEXT("/"));
    if (Issuer != ExpectedIssuer)
    {
        OutError = TEXT("id_token iss does not match the configured issuer.");
        return false;
    }

    TArray<FString> Audiences;
    FString SingleAudience;
    const TArray<TSharedPtr<FJsonValue>>* AudienceValues = nullptr;
    if (Claims->TryGetStringField(TEXT("aud"), SingleAudience))
    {
        Audiences.Add(SingleAudience);
    }
    else if (Claims->TryGetArrayField(TEXT("aud"), AudienceValues))
    {
        for (const TSharedPtr<FJsonValue>& Value : *AudienceValues)
        {
            FString Audience;
            if (Value.IsValid() && Value->TryGetString(Audience))
            {
                Audiences.Add(Audience);
            }
        }
    }
    if (!Audiences.Contains(InConfig.ClientId))
    {
        OutError = TEXT("id_token aud does not contain the configured client ID.");
        return false;
    }
    FString AuthorizedParty;
    if (Audiences.Num() > 1 && (!Claims->TryGetStringField(TEXT("azp"), AuthorizedParty) || AuthorizedParty != InConfig.ClientId))
    {
        OutError = TEXT("id_token azp does not match the configured client ID.");
        return false;
    }

    int64 ExpiresAt = 0;
    if (!Claims->TryGetNumberField(TEXT("exp"), ExpiresAt) || ExpiresAt + ExpiryLeewaySeconds < NowUnixSeconds)
    {
        OutError = TEXT("id_token is expired.");
        return false;
    }

    FString TokenNonce;
    if (!Claims->TryGetStringField(TEXT("nonce"), TokenNonce) || TokenNonce != ExpectedNonce)
    {
        OutError = TEXT("id_token nonce does not match the login request.");
        return false;
    }

    return true;
}

bool FXsollaIdAuthFlow::StartListener(FString& OutError)
{
    // Bind to the IPv4 loopback literal, not localhost, so the browser cannot reach a different interface (RFC 8252 section 8.3).
    ListenSocket = FTcpSocketBuilder(TEXT("XsollaIdLoopbackListener"))
        .AsNonBlocking()
        .BoundToEndpoint(FIPv4Endpoint(FIPv4Address::InternalLoopback, Config.RedirectPort))
        .Listening(8)
        .Build();

    if (!ListenSocket)
    {
        OutError = FString::Printf(TEXT("Failed to listen on 127.0.0.1:%d. The port may be in use."), Config.RedirectPort);
        return false;
    }

    ListenPort = ListenSocket->GetPortNo();
    return true;
}

void FXsollaIdAuthFlow::StopListener()
{
    for (FPendingConnection& Connection : Connections)
    {
        CloseSocket(Connection.Socket);
    }
    Connections.Empty();
    CloseSocket(ListenSocket);
}

bool FXsollaIdAuthFlow::Tick(float DeltaTime)
{
    if (Stage != EStage::WaitingForCallback)
    {
        return false;
    }

    const TSharedRef<FXsollaIdAuthFlow, ESPMode::ThreadSafe> KeepAlive = AsShared();
    const double Now = FPlatformTime::Seconds();

    if (Config.TimeoutSeconds > 0 && Now - StartedAt > Config.TimeoutSeconds)
    {
        Fail(TimeoutCode, TEXT("The Xsolla ID login was not completed in time."));
        return false;
    }

    bool bHasPendingConnection = false;
    while (ListenSocket && ListenSocket->HasPendingConnection(bHasPendingConnection) && bHasPendingConnection)
    {
        FSocket* Accepted = ListenSocket->Accept(TEXT("XsollaIdLoopbackConnection"));
        if (!Accepted)
        {
            break;
        }
        Accepted->SetNonBlocking(true);
        FPendingConnection Connection;
        Connection.Socket = Accepted;
        Connection.AcceptedAt = Now;
        Connections.Add(MoveTemp(Connection));
    }

    for (int32 Index = Connections.Num() - 1; Index >= 0 && Stage == EStage::WaitingForCallback; --Index)
    {
        FPendingConnection& Connection = Connections[Index];
        const bool bDone = ReadConnection(Connection) || Now - Connection.AcceptedAt > ConnectionTimeoutSeconds;
        if (bDone && Connections.IsValidIndex(Index))
        {
            CloseSocket(Connections[Index].Socket);
            Connections.RemoveAtSwap(Index);
        }
    }

    return Stage == EStage::WaitingForCallback;
}

bool FXsollaIdAuthFlow::ReadConnection(FPendingConnection& Connection)
{
    constexpr int32 ChunkSize = 2048;
    uint8 Chunk[ChunkSize];
    int32 BytesRead = 0;
    uint32 PendingSize = 0;
    while (Connection.Socket->HasPendingData(PendingSize) && Connection.Socket->Recv(Chunk, ChunkSize, BytesRead) && BytesRead > 0)
    {
        Connection.Buffer.Append(Chunk, BytesRead);
        if (Connection.Buffer.Num() > MaxRequestBytes)
        {
            SendHttpResponse(Connection.Socket, 431, TEXT("Request Header Fields Too Large"), FailurePage);
            return true;
        }
    }

    // Wait until the request line and headers are complete.
    const FUTF8ToTCHAR RequestText(reinterpret_cast<const ANSICHAR*>(Connection.Buffer.GetData()), Connection.Buffer.Num());
    const FString Request(RequestText.Length(), RequestText.Get());
    if (!Request.Contains(TEXT("\r\n\r\n")))
    {
        return false;
    }

    FString RequestLine;
    Request.Split(TEXT("\r\n"), &RequestLine, nullptr);
    TArray<FString> Tokens;
    RequestLine.ParseIntoArrayWS(Tokens);
    if (Tokens.Num() < 2 || Tokens[0] != TEXT("GET"))
    {
        SendHttpResponse(Connection.Socket, 405, TEXT("Method Not Allowed"), FailurePage);
        return true;
    }

    FString Path = Tokens[1];
    FString Query;
    Tokens[1].Split(TEXT("?"), &Path, &Query);
    if (Path != Config.RedirectPath)
    {
        // For example favicon.ico. Keep waiting for the real callback.
        SendHttpResponse(Connection.Socket, 404, TEXT("Not Found"), TEXT(""));
        return true;
    }

    HandleCallbackRequest(Connection, Query);
    return true;
}

void FXsollaIdAuthFlow::HandleCallbackRequest(FPendingConnection& Connection, const FString& Query)
{
    const TMap<FString, FString> Params = ParseQuery(Query);
    const FString* ReturnedState = Params.Find(TEXT("state"));
    const FString* Error = Params.Find(TEXT("error"));
    const FString* Code = Params.Find(TEXT("code"));

    // Ignore a callback that does not belong to this login before reading anything else (RFC 6749 section 10.12),
    // for example a tab left from an earlier attempt or a forged request. Keep waiting for the real callback.
    if (!ReturnedState || *ReturnedState != State)
    {
        SendHttpResponse(Connection.Socket, 400, TEXT("Bad Request"), FailurePage);
        UE_LOG(LogXsollaIdAuthFlow, Warning, TEXT("Ignored a login callback that does not belong to this login request."));
        return;
    }

    if (Error)
    {
        SendHttpResponse(Connection.Socket, 200, TEXT("OK"), FailurePage);
        if (*Error == TEXT("access_denied"))
        {
            Cancel();
            return;
        }
        const FString* ErrorDescription = Params.Find(TEXT("error_description"));
        Fail(AuthorizationFailedCode, FString::Printf(TEXT("%s: %s"), **Error, ErrorDescription ? **ErrorDescription : TEXT("")));
        return;
    }

    if (!Code || Code->IsEmpty())
    {
        SendHttpResponse(Connection.Socket, 400, TEXT("Bad Request"), FailurePage);
        Fail(AuthorizationFailedCode, TEXT("The login callback has no authorization code."));
        return;
    }

    SendHttpResponse(Connection.Socket, 200, TEXT("OK"), SuccessPage);
    ExchangeCode(*Code);
}

void FXsollaIdAuthFlow::ExchangeCode(const FString& Code)
{
    Stage = EStage::ExchangingCode;
    StopListener();

    FString Body;
    AppendQueryParam(Body, TEXT("grant_type"), TEXT("authorization_code"));
    AppendQueryParam(Body, TEXT("client_id"), Config.ClientId);
    AppendQueryParam(Body, TEXT("code"), Code);
    AppendQueryParam(Body, TEXT("redirect_uri"), GetRedirectUri());
    AppendQueryParam(Body, TEXT("code_verifier"), CodeVerifier);

    TokenRequest = FHttpModule::Get().CreateRequest();
    TokenRequest->SetURL(GetIssuer() + TEXT("/oauth2/token"));
    TokenRequest->SetVerb(TEXT("POST"));
    TokenRequest->SetHeader(TEXT("Content-Type"), TEXT("application/x-www-form-urlencoded"));
    TokenRequest->SetHeader(TEXT("Accept"), TEXT("application/json"));
    TokenRequest->SetContentAsString(Body);
    TokenRequest->SetTimeout(TokenRequestTimeoutSeconds);
    TokenRequest->OnProcessRequestComplete().BindSP(this, &FXsollaIdAuthFlow::HandleTokenResponse);
    if (!TokenRequest->ProcessRequest())
    {
        Fail(TokenExchangeFailedCode, TEXT("Failed to send the token request."));
    }
}

void FXsollaIdAuthFlow::HandleTokenResponse(FHttpRequestPtr Request, FHttpResponsePtr Response, bool bConnectedSuccessfully)
{
    if (Stage != EStage::ExchangingCode)
    {
        return;
    }

    const TSharedRef<FXsollaIdAuthFlow, ESPMode::ThreadSafe> KeepAlive = AsShared();
    TokenRequest.Reset();

    if (!bConnectedSuccessfully || !Response.IsValid())
    {
        Fail(TokenExchangeFailedCode, TEXT("Could not reach the Xsolla ID token endpoint."));
        return;
    }

    TSharedPtr<FJsonObject> Body;
    const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Response->GetContentAsString());
    const bool bIsJson = FJsonSerializer::Deserialize(Reader, Body) && Body.IsValid();

    if (Response->GetResponseCode() != 200)
    {
        FString Error;
        FString ErrorDescription;
        if (bIsJson)
        {
            Body->TryGetStringField(TEXT("error"), Error);
            Body->TryGetStringField(TEXT("error_description"), ErrorDescription);
        }
        Fail(TokenExchangeFailedCode, FString::Printf(TEXT("HTTP %d %s: %s"), Response->GetResponseCode(), *Error, *ErrorDescription));
        return;
    }

    FXsollaIdTokens Tokens;
    if (!bIsJson || !Body->TryGetStringField(TEXT("id_token"), Tokens.IdToken) || Tokens.IdToken.IsEmpty())
    {
        Fail(TokenExchangeFailedCode, TEXT("The token response has no id_token. Check that XsollaIdScope contains openid."));
        return;
    }
    Body->TryGetStringField(TEXT("access_token"), Tokens.AccessToken);
    Body->TryGetStringField(TEXT("refresh_token"), Tokens.RefreshToken);
    int64 ExpiresIn = 0;
    if (Body->TryGetNumberField(TEXT("expires_in"), ExpiresIn))
    {
        Tokens.ExpiresAt = FDateTime::UtcNow().ToUnixTimestamp() + ExpiresIn;
    }

    FString ValidationError;
    if (!ValidateIdTokenClaims(Tokens.IdToken, Config, Nonce, FDateTime::UtcNow().ToUnixTimestamp(), ValidationError))
    {
        Fail(TokenInvalidCode, ValidationError);
        return;
    }

    Succeed(Tokens);
}

void FXsollaIdAuthFlow::Succeed(const FXsollaIdTokens& Tokens)
{
    const TSharedRef<FXsollaIdAuthFlow, ESPMode::ThreadSafe> KeepAlive = AsShared();
    Stop();
    const FOnSuccess Callback = MoveTemp(OnSuccess);
    OnFailed = nullptr;
    OnCancelled = nullptr;
    if (Callback)
    {
        Callback(Tokens);
    }
}

void FXsollaIdAuthFlow::Fail(const FString& Code, const FString& Description)
{
    UE_LOG(LogXsollaIdAuthFlow, Warning, TEXT("Xsolla ID login failed: %s. %s"), *Code, *Description);

    const TSharedRef<FXsollaIdAuthFlow, ESPMode::ThreadSafe> KeepAlive = AsShared();
    Stop();
    const FOnFailed Callback = MoveTemp(OnFailed);
    OnSuccess = nullptr;
    OnCancelled = nullptr;
    if (Callback)
    {
        Callback(Code, Description);
    }
}

void FXsollaIdAuthFlow::Stop()
{
    Stage = EStage::Finished;

    if (TickerHandle.IsValid())
    {
        FTSTicker::GetCoreTicker().RemoveTicker(TickerHandle);
        TickerHandle.Reset();
    }

    if (TokenRequest.IsValid())
    {
        TokenRequest->OnProcessRequestComplete().Unbind();
        TokenRequest->CancelRequest();
        TokenRequest.Reset();
    }

    StopListener();

    // The secrets are valid for this login only.
    CodeVerifier.Empty();
    State.Empty();
    Nonce.Empty();
}

FString FXsollaIdAuthFlow::GetIssuer() const
{
    FString Issuer = Config.Issuer;
    Issuer.RemoveFromEnd(TEXT("/"));
    return Issuer;
}

FString FXsollaIdAuthFlow::GetRedirectUri() const
{
    return FString::Printf(TEXT("http://%s:%d%s"), *Config.RedirectHost, ListenPort, *Config.RedirectPath);
}
