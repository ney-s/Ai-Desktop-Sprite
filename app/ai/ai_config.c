
#include "ai_config.h"
#include <wincred.h>
#include <wchar.h>
#pragma comment(lib, "advapi32.lib")

static const wchar_t settings_path[] = L"Software\\AISprite";
static const wchar_t *targets[] = {L"AISprite/DeepSeek", L"AISprite/GLM"};

const wchar_t *Ai_Name(AiProvider provider)
{
    return provider == AI_GLM ? L"智谱 GLM" : L"DeepSeek";
}

const char *Ai_Model(AiProvider provider)
{
    return provider == AI_GLM ? "glm-5.3-flash" : "deepseek-flash";
}

const wchar_t *Ai_Host(AiProvider provider)
{
    return provider == AI_GLM ? L"open.bigmodel.cn" : L"api.deepseek.com";
}

AiProvider Ai_SelectedProvider(void)
{
    DWORD value = 0, bytes = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, settings_path, L"AiProvider", RRF_RT_REG_DWORD,
                     NULL, &value, &bytes) != ERROR_SUCCESS || value >= AI_PROVIDER_COUNT)
        return AI_DEEPSEEK;
    return (AiProvider)value;
}

BOOL Ai_SelectProvider(AiProvider provider)
{
    DWORD value = (DWORD)provider;
    return value < AI_PROVIDER_COUNT &&
        RegSetKeyValueW(HKEY_CURRENT_USER, settings_path, L"AiProvider", REG_DWORD,
                        &value, sizeof(value)) == ERROR_SUCCESS;
}

BOOL Ai_ValidKey(const wchar_t *key)
{
    if (!key || !*key || wcslen(key) >= _countof(((AiConnection *)0)->key)) return FALSE;
    for (; *key; ++key)
        if (*key < 33 || *key > 126) return FALSE;
    return TRUE;
}

AiKeySource Ai_Load(AiProvider provider, AiConnection *connection)
{
    ZeroMemory(connection, sizeof(*connection));
    connection->provider = provider;
    if ((unsigned)provider >= AI_PROVIDER_COUNT) return AI_KEY_NONE;
    PCREDENTIALW credential;
    if (CredReadW(targets[provider], CRED_TYPE_GENERIC, 0, &credential)) {
        DWORD bytes = credential->CredentialBlobSize;
        if (bytes < sizeof(connection->key) && bytes % sizeof(wchar_t) == 0) {
            memcpy(connection->key, credential->CredentialBlob, bytes);
            SecureZeroMemory(credential->CredentialBlob, bytes);
        }
        CredFree(credential);
        if (Ai_ValidKey(connection->key)) return AI_KEY_SAVED;
        SecureZeroMemory(connection->key, sizeof(connection->key));
    }
    if (provider == AI_DEEPSEEK) {
        DWORD n = GetEnvironmentVariableW(L"DEEPSEEK_API_KEY", connection->key,
                                          _countof(connection->key));
        if (n && n < _countof(connection->key) && Ai_ValidKey(connection->key)) return AI_KEY_ENV;
    }
    SecureZeroMemory(connection->key, sizeof(connection->key));
    return AI_KEY_NONE;
}

BOOL Ai_SaveKey(const AiConnection *connection)
{
    if ((unsigned)connection->provider >= AI_PROVIDER_COUNT || !Ai_ValidKey(connection->key))
        return FALSE;
    CREDENTIALW credential = {0};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = (LPWSTR)targets[connection->provider];
    credential.CredentialBlob = (LPBYTE)connection->key;
    credential.CredentialBlobSize = (DWORD)(wcslen(connection->key) * sizeof(wchar_t));
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    return CredWriteW(&credential, 0);
}

BOOL Ai_DeleteKey(AiProvider provider)
{
    return (unsigned)provider < AI_PROVIDER_COUNT &&
        (CredDeleteW(targets[provider], CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND);
}
