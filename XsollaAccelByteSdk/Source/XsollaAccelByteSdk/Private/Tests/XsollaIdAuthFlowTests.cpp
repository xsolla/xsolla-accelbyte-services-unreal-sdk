// Copyright (c) 2026 Xsolla Inc. All Rights Reserved.
// This is licensed software from Xsolla Inc. Powered by AccelByte.
// For limitation and restriction, contact your company contract manager.

#include "Misc/AutomationTest.h"
#include "XsollaId/XsollaIdAuthFlow.h"

#if WITH_DEV_AUTOMATION_TESTS

// EAutomationTestFlags is a namespace before UE 5.5 and an enum class after, so a typed constant does not work on both.
#define XSOLLA_ID_TEST_FLAGS (EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProductFilter)

namespace XsollaIdAuthFlowTests
{
    const TCHAR* ClientId = TEXT("10bff595-bfbd-4666-b32c-a512ca298570");
    const TCHAR* Nonce = TEXT("expected-nonce");
    constexpr int64 Now = 1792126575;

    FXsollaIdConfig MakeConfig()
    {
        FXsollaIdConfig Config;
        Config.Issuer = TEXT("https://id.xsolla.com");
        Config.ClientId = ClientId;
        return Config;
    }

    FString MakeIdToken(const FString& PayloadJson)
    {
        const FTCHARToUTF8 PayloadUtf8(*PayloadJson);
        const TArray<uint8> PayloadBytes(reinterpret_cast<const uint8*>(PayloadUtf8.Get()), PayloadUtf8.Length());
        return TEXT("eyJhbGciOiJSUzI1NiJ9.") + FXsollaIdAuthFlow::Base64UrlEncode(PayloadBytes) + TEXT(".c2lnbmF0dXJl");
    }

    FString MakePayload(const FString& Iss, const FString& Aud, int64 Exp, const FString& TokenNonce, const FString& Extra = FString())
    {
        return FString::Printf(TEXT("{\"iss\":\"%s\",\"sub\":\"8cb4d49d-6cd2-41d7-b073-b5022d2b31a1\",\"aud\":%s,\"exp\":%lld,\"nonce\":\"%s\"%s}"),
            *Iss, *Aud, Exp, *TokenNonce, *Extra);
    }

    FString QuotedClientIdArray()
    {
        return FString::Printf(TEXT("[\"%s\"]"), ClientId);
    }
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FXsollaIdBase64UrlTest, "XsollaAccelByteSdk.XsollaId.Base64Url", XSOLLA_ID_TEST_FLAGS)
bool FXsollaIdBase64UrlTest::RunTest(const FString& Parameters)
{
    // Standard base64 of these bytes is "+/8=", which uses both characters that base64url replaces, plus padding.
    const TArray<uint8> Bytes = { 0xFB, 0xFF };
    TestEqual(TEXT("Encode replaces + and / and drops padding"), FXsollaIdAuthFlow::Base64UrlEncode(Bytes), FString(TEXT("-_8")));

    TArray<uint8> Decoded;
    TestTrue(TEXT("Decode accepts unpadded base64url"), FXsollaIdAuthFlow::Base64UrlDecode(TEXT("-_8"), Decoded));
    TestTrue(TEXT("Decode round-trips"), Decoded == Bytes);
    return true;
}

#if XSOLLA_ID_LOOPBACK_SUPPORTED
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FXsollaIdCodeChallengeTest, "XsollaAccelByteSdk.XsollaId.CodeChallenge", XSOLLA_ID_TEST_FLAGS)
bool FXsollaIdCodeChallengeTest::RunTest(const FString& Parameters)
{
    // RFC 7636 Appendix B.
    TestEqual(TEXT("S256 code challenge matches the RFC 7636 example"),
        FXsollaIdAuthFlow::CreateCodeChallenge(TEXT("dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk")),
        FString(TEXT("E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM")));
    return true;
}
#endif

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FXsollaIdValidateClaimsTest, "XsollaAccelByteSdk.XsollaId.ValidateIdTokenClaims", XSOLLA_ID_TEST_FLAGS)
bool FXsollaIdValidateClaimsTest::RunTest(const FString& Parameters)
{
    using namespace XsollaIdAuthFlowTests;

    const FXsollaIdConfig Config = MakeConfig();
    const FString Issuer = Config.Issuer;
    const FString Aud = QuotedClientIdArray();
    FString Error;

    TestTrue(TEXT("Valid token passes"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, Aud, Now + 1800, Nonce)), Config, Nonce, Now, Error));

    TestTrue(TEXT("aud as a single string passes"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, FString::Printf(TEXT("\"%s\""), ClientId), Now + 1800, Nonce)), Config, Nonce, Now, Error));

    TestFalse(TEXT("Wrong issuer fails"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(TEXT("https://login.xsolla.com"), Aud, Now + 1800, Nonce)), Config, Nonce, Now, Error));

    TestFalse(TEXT("Token for another client fails"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, TEXT("[\"another-client\"]"), Now + 1800, Nonce)), Config, Nonce, Now, Error));

    TestFalse(TEXT("Several audiences without a matching azp fail"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, FString::Printf(TEXT("[\"%s\",\"another-client\"]"), ClientId), Now + 1800, Nonce)), Config, Nonce, Now, Error));

    TestTrue(TEXT("Several audiences with a matching azp pass"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, FString::Printf(TEXT("[\"%s\",\"another-client\"]"), ClientId), Now + 1800, Nonce, FString::Printf(TEXT(",\"azp\":\"%s\""), ClientId))), Config, Nonce, Now, Error));

    TestFalse(TEXT("Expired token fails"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, Aud, Now - 3600, Nonce)), Config, Nonce, Now, Error));

    TestTrue(TEXT("Token inside the clock leeway passes"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, Aud, Now - 60, Nonce)), Config, Nonce, Now, Error));

    TestFalse(TEXT("Wrong nonce fails"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(MakeIdToken(MakePayload(Issuer, Aud, Now + 1800, TEXT("replayed-nonce"))), Config, Nonce, Now, Error));

    TestFalse(TEXT("Malformed token fails"),
        FXsollaIdAuthFlow::ValidateIdTokenClaims(TEXT("not-a-jwt"), Config, Nonce, Now, Error));

    return true;
}

#endif
