#include "achievements/http.h"

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>

namespace gt3r::ra {

Response post(const Request& request) {
    struct Handle {
        HINTERNET h;
        ~Handle() { if (h) WinHttpCloseHandle(h); }
    };
    const std::wstring agent(request.agent.begin(), request.agent.end());
    Handle session{WinHttpOpen(agent.c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!session.h || !WinHttpSetTimeouts(session.h, 5000, 5000, 10000, 10000)) return {};
    Handle connection{WinHttpConnect(session.h, L"retroachievements.org", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connection.h) return {};
    Handle req{WinHttpOpenRequest(connection.h, L"POST", L"/dorequest.php", nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)};
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    const DWORD length = DWORD(request.body.size());
    if (!req.h || !WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof disable) ||
        !WinHttpSendRequest(req.h, L"Content-Type: application/x-www-form-urlencoded", DWORD(-1),
                            const_cast<char*>(request.body.data()), length, length, 0) ||
        !WinHttpReceiveResponse(req.h, nullptr)) return {};
    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr))
        return {};
    Response result{int(status), {}};
    for (;;) {
        char buffer[16384];
        if (!WinHttpReadData(req.h, buffer, sizeof buffer, &size) || size > kMaxResponse - result.body.size()) return {};
        if (!size) return result;
        result.body.append(buffer, size);
    }
}

} // namespace gt3r::ra

#elif defined(__ANDROID__)

#include "platform/android_activity.h"

namespace gt3r::ra {

Response post(const Request& request) {
    return platform::with_activity_method("achievementRequest", "(Ljava/lang/String;Ljava/lang/String;[I)[B",
        [&](JNIEnv* env, jobject activity, jmethodID method) {
            Response result;
            jstring agent = env->NewStringUTF(request.agent.c_str());
            jstring body = env->NewStringUTF(request.body.c_str()); // form-encoded ASCII
            jintArray status = env->NewIntArray(1);
            if (!env->ExceptionCheck()) {
                auto bytes = static_cast<jbyteArray>(env->CallObjectMethod(activity, method, agent, body, status));
                if (bytes && !env->ExceptionCheck()) {
                    const jsize length = env->GetArrayLength(bytes);
                    result.body.resize(length);
                    env->GetByteArrayRegion(bytes, 0, length, reinterpret_cast<jbyte*>(result.body.data()));
                    env->GetIntArrayRegion(status, 0, 1, &result.status);
                    env->DeleteLocalRef(bytes);
                }
            }
            env->DeleteLocalRef(status);
            env->DeleteLocalRef(body);
            env->DeleteLocalRef(agent);
            return result;
        });
}

} // namespace gt3r::ra

#elif !defined(__APPLE__)

#include <curl/curl.h>

namespace gt3r::ra {

Response post(const Request& request) {
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) return {};
    CURL* handle = curl_easy_init();
    if (!handle) return {};
    Response result;
    curl_easy_setopt(handle, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(handle, CURLOPT_USERAGENT, request.agent.c_str());
    curl_easy_setopt(handle, CURLOPT_POSTFIELDS, request.body.c_str());
    curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(handle, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(handle, CURLOPT_WRITEDATA, &result.body);
    curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, +[](char* p, size_t size, size_t count, void* context) -> size_t {
        auto& body = *static_cast<std::string*>(context);
        if (!size || count > (kMaxResponse - body.size()) / size) return 0;
        body.append(p, size * count);
        return size * count;
    });
    long status = 0;
    if (curl_easy_perform(handle) == CURLE_OK) curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(handle);
    result.status = int(status);
    return result;
}

} // namespace gt3r::ra
#endif
