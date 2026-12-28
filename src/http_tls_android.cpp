// HTTPS on Android (http_tls.h): the system has no libcurl, but its Java knows HTTPS and the trusted certificates. The
// app's activity (the one SDL runs in) carries the Java half, a method of its own class or of one it extends:
//
//   static byte[] httpsRequest(String method, String url, String token, String contentType, byte[] body, int timeoutMs)
//
// It answers the status as four bytes, the highest first, then the body. For no answer the status is -1, or -2 when the
// server's name is not known and -3 when its certificate is not valid. It follows redirects.

#include <jni.h>

#include <SDL3/SDL_system.h>

#include "http_tls.h"

namespace rexglue_guide::http {

namespace {

constexpr int kStatusNoServer = -2;
constexpr int kStatusBadCertificate = -3;
constexpr jsize kStatusBytes = 4;

const char* ErrorOf(int status) {
  return status == kStatusNoServer ? kNoServer : status == kStatusBadCertificate ? kBadCertificate : kNoAnswer;
}

jbyteArray CallJava(JNIEnv* env, jclass activity_class, const Call& call) {
  const jmethodID request = env->GetStaticMethodID(activity_class, "httpsRequest", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[BI)[B");
  if (!request) return nullptr;
  const std::string url = "https://" + call.endpoint.host + ":" + std::to_string(call.endpoint.port) + call.path;
  const jstring method = env->NewStringUTF(call.method.c_str());
  const jstring address = env->NewStringUTF(url.c_str());
  const jstring token = env->NewStringUTF(call.token.c_str());
  const jstring content_type = env->NewStringUTF(call.content_type.c_str());
  const jbyteArray body = env->NewByteArray(jsize(call.body.size()));
  env->SetByteArrayRegion(body, 0, jsize(call.body.size()), reinterpret_cast<const jbyte*>(call.body.data()));
  return static_cast<jbyteArray>(env->CallStaticObjectMethod(activity_class, request, method, address, token, content_type, body, jint(call.timeout_ms)));
}

}  // namespace

Response RequestTls(const Call& call, [[maybe_unused]] std::string* location) {
  Response response;
  auto* const env = static_cast<JNIEnv*>(SDL_GetAndroidJNIEnv());
  // Everything the call makes in Java is let go of at once with its frame.
  constexpr jint kLocalReferences = 16;
  if (!env || env->PushLocalFrame(kLocalReferences) != 0) {
    response.error = kNoConnection;
    return response;
  }
  jbyteArray answer = nullptr;
  if (const auto activity = static_cast<jobject>(SDL_GetAndroidActivity())) answer = CallJava(env, env->GetObjectClass(activity), call);
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    answer = nullptr;
  }
  const jsize size = answer ? env->GetArrayLength(answer) : 0;
  if (size < kStatusBytes) {
    response.error = kNoAnswer;
  } else {
    uint8_t head[kStatusBytes];
    env->GetByteArrayRegion(answer, 0, kStatusBytes, reinterpret_cast<jbyte*>(head));
    const int status = int((uint32_t(head[0]) << 24) | (uint32_t(head[1]) << 16) | (uint32_t(head[2]) << 8) | head[3]);
    if (status < 0) {
      response.error = ErrorOf(status);
    } else {
      response.status = status;
      response.body.resize(size_t(size - kStatusBytes));
      env->GetByteArrayRegion(answer, kStatusBytes, size - kStatusBytes, reinterpret_cast<jbyte*>(response.body.data()));
    }
  }
  env->PopLocalFrame(nullptr);
  return response;
}

}  // namespace rexglue_guide::http
