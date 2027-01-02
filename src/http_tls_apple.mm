// HTTPS on a Mac, an iPad and an iPhone (http_tls.h): NSURLSession, which checks the certificate against the system's
// trusted ones and follows redirects. Compiled with ARC (CMakeLists.txt).

#import <Foundation/Foundation.h>

#include "http_tls.h"

namespace rexglue_guide::http {

namespace {

NSString* Text(const std::string& s) {
  return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding];
}

const char* ErrorOf(NSError* error) {
  switch (error.code) {
    case NSURLErrorCannotFindHost:
    case NSURLErrorDNSLookupFailed:
      return kNoServer;
    case NSURLErrorServerCertificateHasBadDate:
    case NSURLErrorServerCertificateUntrusted:
    case NSURLErrorServerCertificateHasUnknownRoot:
    case NSURLErrorServerCertificateNotYetValid:
      return kBadCertificate;
    default:
      return kNoAnswer;
  }
}

// Nothing kept between requests: no cookies and no answers.
NSURLSession* Session() {
  static NSURLSession* const session = [NSURLSession sessionWithConfiguration:[NSURLSessionConfiguration ephemeralSessionConfiguration]];
  return session;
}

}  // namespace

Response RequestTls(const Call& call, [[maybe_unused]] std::string* location) {
  @autoreleasepool {
    __block Response response;
    NSURL* const url = [NSURL URLWithString:Text("https://" + call.endpoint.host + ":" + std::to_string(call.endpoint.port) + call.path)];
    if (url == nil) {
      response.error = kNoServer;
      return response;
    }
    NSMutableURLRequest* const request = [NSMutableURLRequest requestWithURL:url cachePolicy:NSURLRequestReloadIgnoringLocalCacheData timeoutInterval:call.timeout_ms / 1000.0];
    request.HTTPMethod = Text(call.method);
    [request setValue:Text(kUserAgent) forHTTPHeaderField:@"User-Agent"];
    if (!call.token.empty()) [request setValue:Text("Bearer " + call.token) forHTTPHeaderField:@"Authorization"];
    if (call.HasBody()) {
      [request setValue:Text(call.content_type) forHTTPHeaderField:@"Content-Type"];
      request.HTTPBody = [NSData dataWithBytes:call.body.data() length:call.body.size()];
    }
    // The session answers on a queue of its own, so waiting here holds only the thread that asked.
    const dispatch_semaphore_t answered = dispatch_semaphore_create(0);
    NSURLSessionDataTask* const task = [Session() dataTaskWithRequest:request completionHandler:^(NSData* data, NSURLResponse* answer, NSError* error) {
      if (error != nil || ![answer isKindOfClass:[NSHTTPURLResponse class]]) {
        response.error = ErrorOf(error);
      } else {
        response.status = int(((NSHTTPURLResponse*)answer).statusCode);
        if (data.length != 0) response.body.assign(static_cast<const char*>(data.bytes), data.length);
      }
      dispatch_semaphore_signal(answered);
    }];
    [task resume];
    dispatch_semaphore_wait(answered, DISPATCH_TIME_FOREVER);
    return response;
  }
}

}  // namespace rexglue_guide::http
