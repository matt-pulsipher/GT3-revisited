#include "achievements/http.h"

#import <Foundation/Foundation.h>

// One ephemeral session per request. Never forward a credential-bearing
// POST to a redirect, save cookies, or put the response in NSURLCache.
@interface RevisitedRequest : NSObject <NSURLSessionDataDelegate> {
@public
    gt3r::ra::Response response;
    dispatch_semaphore_t finished;
}
@end

@implementation RevisitedRequest
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)redirect newRequest:(NSURLRequest*)request
    completionHandler:(void (^)(NSURLRequest*))completion {
    completion(nil);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
    if (data.length > gt3r::ra::kMaxResponse - response.body.size()) [task cancel];
    else response.body.append(static_cast<const char*>(data.bytes), data.length);
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    if (!error) response.status = int(((NSHTTPURLResponse*)task.response).statusCode);
    dispatch_semaphore_signal(finished);
}
@end

namespace gt3r::ra {

Response post(const Request& req) {
    @autoreleasepool {
        RevisitedRequest* delegate = [RevisitedRequest new];
        delegate->finished = dispatch_semaphore_create(0);
        NSURLSessionConfiguration* config = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        config.URLCache = nil;
        config.HTTPCookieStorage = nil;
        config.URLCredentialStorage = nil;
        config.timeoutIntervalForRequest = 10;
        config.timeoutIntervalForResource = 20;
        NSURLSession* session = [NSURLSession sessionWithConfiguration:config delegate:delegate delegateQueue:nil];
        NSURL* url = [NSURL URLWithString:[NSString stringWithUTF8String:req.url.c_str()]];
        NSMutableURLRequest* request = [NSMutableURLRequest requestWithURL:url];
        request.HTTPMethod = @"POST";
        request.HTTPBody = [NSData dataWithBytes:req.body.data() length:req.body.size()];
        [request setValue:[NSString stringWithUTF8String:req.agent.c_str()] forHTTPHeaderField:@"User-Agent"];
        [request setValue:[NSString stringWithUTF8String:kForm] forHTTPHeaderField:@"Content-Type"];
        [[session dataTaskWithRequest:request] resume];
        dispatch_semaphore_wait(delegate->finished, DISPATCH_TIME_FOREVER);
        [session finishTasksAndInvalidate];
        return std::move(delegate->response);
    }
}

} // namespace gt3r::ra
