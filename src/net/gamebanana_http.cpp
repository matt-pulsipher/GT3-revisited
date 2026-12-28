#include "net/gamebanana.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#elif defined(__ANDROID__)
#include <SDL3/SDL_system.h>
#include <jni.h>
#elif !defined(__APPLE__)
#include <curl/curl.h>
#endif

namespace gt3r::gb {
#if defined(_WIN32)
Response get(const std::string& url, const Job& job, const Sink& sink) {
    struct Handle {
        HINTERNET h;
        ~Handle() {
            if (h) WinHttpCloseHandle(h);
        }
    };
    Handle session{WinHttpOpen(L"Revisited-Mod-Browser/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, nullptr, nullptr, 0)};
    if (!session.h || !WinHttpSetTimeouts(session.h, 10000, 10000, 10000, 15000)) return {};
    std::wstring wide(url.begin(), url.end());
    size_t slash = wide.find(L'/', 8);
    Handle conn{WinHttpConnect(session.h, wide.substr(8, slash - 8).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)};
    Handle req{WinHttpOpenRequest(conn.h, L"GET", wide.c_str() + slash, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE)};
    DWORD flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    if (!req.h || !WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &flags, sizeof flags) ||
        !WinHttpSendRequest(req.h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(req.h, nullptr))
        return {};
    DWORD code = 0, size = sizeof code;
    if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &size, nullptr))
        return {};
    Response result{int(code), {}};
    wchar_t loc[1024];
    size = sizeof loc;
    if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, nullptr, loc, &size, nullptr)) {
        for (auto c : std::wstring_view(loc)) {
            if (c > 127) return {};
            result.location += char(c);
        }
    }
    auto end = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    while (code == 200 && !job.cancel) {
        u8 buf[32768];
        if (std::chrono::steady_clock::now() >= end || !WinHttpReadData(req.h, buf, sizeof buf, &size)) return {};
        if (!size || !sink({buf, size})) break;
    }
    return result;
}
#elif defined(__ANDROID__)
// Use Android's TLS implementation with its normal certificate and host checks.
Response get(const std::string& url, const Job& job, const Sink& sink) {
    JNIEnv* e = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
    if (!e || e->PushLocalFrame(32) != JNI_OK) return {};
    struct Frame {
        JNIEnv* e;
        jobject conn = nullptr;
        ~Frame() {
            e->ExceptionClear();
            if (conn) e->CallVoidMethod(conn, e->GetMethodID(e->GetObjectClass(conn), "disconnect", "()V"));
            e->ExceptionClear();
            e->PopLocalFrame(nullptr);
        }
    } frame{e};
    auto urlClass = e->FindClass("java/net/URL");
    auto remote =
        e->NewObject(urlClass, e->GetMethodID(urlClass, "<init>", "(Ljava/lang/String;)V"), e->NewStringUTF(url.c_str()));
    if (!remote) return {};
    auto c = frame.conn = e->CallObjectMethod(remote, e->GetMethodID(urlClass, "openConnection", "()Ljava/net/URLConnection;"));
    if (!c) return {};
    auto type = e->GetObjectClass(c);
    auto method = [&](auto name, auto sig) { return e->GetMethodID(type, name, sig); };
    e->CallVoidMethod(c, method("setInstanceFollowRedirects", "(Z)V"), JNI_FALSE);
    e->CallVoidMethod(c, method("setConnectTimeout", "(I)V"), 10000);
    e->CallVoidMethod(c, method("setReadTimeout", "(I)V"), 15000);
    e->CallVoidMethod(c, method("setRequestProperty", "(Ljava/lang/String;Ljava/lang/String;)V"), e->NewStringUTF("User-Agent"),
                      e->NewStringUTF("Revisited-Mod-Browser/1.0"));
    Response result{e->CallIntMethod(c, method("getResponseCode", "()I")), {}};
    if (e->ExceptionCheck()) return {};
    if (result.status != 200) {
        auto loc = (jstring)e->CallObjectMethod(c, method("getHeaderField", "(Ljava/lang/String;)Ljava/lang/String;"),
                                                e->NewStringUTF("Location"));
        if (loc) {
            auto chars = e->GetStringUTFChars(loc, nullptr);
            if (chars) {
                result.location = chars;
                e->ReleaseStringUTFChars(loc, chars);
            }
        }
        return result;
    }
    auto stream = e->CallObjectMethod(c, method("getInputStream", "()Ljava/io/InputStream;"));
    if (!stream) return {};
    auto read = e->GetMethodID(e->FindClass("java/io/InputStream"), "read", "([B)I");
    u8 buf[32768];
    auto bytes = e->NewByteArray(sizeof buf);
    if (!bytes) return {};
    auto end = std::chrono::steady_clock::now() + std::chrono::minutes(5);
    while (!job.cancel) {
        int n = e->CallIntMethod(stream, read, bytes);
        if (e->ExceptionCheck() || std::chrono::steady_clock::now() >= end) return {};
        if (n < 0) break;
        e->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte*>(buf));
        if (!sink({buf, size_t(n)})) break;
    }
    return result;
}
#elif !defined(__APPLE__)
Response get(const std::string& url, const Job& job, const Sink& sink) {
    static const auto init = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (init != CURLE_OK) return {};
    std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(), curl_easy_cleanup);
    auto* h = handle.get();
    if (!h) return {};
    struct Data {
        CURL* h;
        const Job& job;
        const Sink& sink;
    } data{h, job, sink};
    curl_easy_setopt(h, CURLOPT_URL, url.c_str());
    curl_easy_setopt(h, CURLOPT_USERAGENT, "Revisited-Mod-Browser/1.0");
    curl_easy_setopt(h, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(h, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(h, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(h, CURLOPT_TIMEOUT, 300L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_TIME, 15L);
    curl_easy_setopt(h, CURLOPT_LOW_SPEED_LIMIT, 128L);
    curl_easy_setopt(h, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(h, CURLOPT_XFERINFODATA, &data);
    curl_easy_setopt(
        h, CURLOPT_XFERINFOFUNCTION,
        +[](void* p, curl_off_t, curl_off_t, curl_off_t, curl_off_t) { return int(static_cast<Data*>(p)->job.cancel.load()); });
    curl_easy_setopt(h, CURLOPT_WRITEDATA, &data);
    curl_easy_setopt(
        h, CURLOPT_WRITEFUNCTION, +[](char* b, size_t size, size_t n, void* p) -> size_t {
            auto& d = *static_cast<Data*>(p);
            long status = 0;
            curl_easy_getinfo(d.h, CURLINFO_RESPONSE_CODE, &status);
            return status != 200 || d.sink({reinterpret_cast<u8*>(b), size * n}) ? size * n : 0;
        });
    if (curl_easy_perform(h) != CURLE_OK) return {};
    long status = 0;
    char* location = nullptr;
    curl_easy_getinfo(h, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(h, CURLINFO_REDIRECT_URL, &location);
    return {int(status), location ? location : ""};
}
#endif
} // namespace gt3r::gb
