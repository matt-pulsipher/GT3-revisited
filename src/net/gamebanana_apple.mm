#include "net/gamebanana.h"
#import <Foundation/Foundation.h>

using namespace gt3r::gb;

// No shared cookies, credentials, URL cache or automatic redirects. Serialize
// callbacks so that completion is the last access to the worker's sink.
@interface GBTransfer : NSObject <NSURLSessionDataDelegate> {
@public
    const Sink* sink;
    Response result;
    dispatch_semaphore_t done;
}
@end
@implementation GBTransfer
- (void)URLSession:(NSURLSession*)session
                          task:(NSURLSessionTask*)task
    willPerformHTTPRedirection:(NSHTTPURLResponse*)response
                    newRequest:(NSURLRequest*)request
             completionHandler:(void (^)(NSURLRequest*))completion {
    result.status = int(response.statusCode);
    if (NSString* location = [response valueForHTTPHeaderField:@"Location"]) result.location = location.UTF8String;
    completion(nil);
}
- (void)URLSession:(NSURLSession*)session
              dataTask:(NSURLSessionDataTask*)task
    didReceiveResponse:(NSURLResponse*)response
     completionHandler:(void (^)(NSURLSessionResponseDisposition))completion {
    NSHTTPURLResponse* http = (NSHTTPURLResponse*)response;
    result.status = int(http.statusCode);
    if (NSString* location = [http valueForHTTPHeaderField:@"Location"]) result.location = location.UTF8String;
    completion(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
    if (result.status == 200 && !(*sink)({static_cast<const gt3r::u8*>(data.bytes), data.length})) [task cancel];
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
    if (error) result.status = 0;
    dispatch_semaphore_signal(done);
}
@end

gt3r::gb::Response gt3r::gb::get(const std::string& url, const Job& job, const Sink& sink) {
    @autoreleasepool {
        GBTransfer* transfer = [[GBTransfer alloc] init];
        transfer->sink = &sink;
        transfer->done = dispatch_semaphore_create(0);
        auto* config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        config.URLCache = nil;
        config.URLCredentialStorage = nil;
        config.HTTPShouldSetCookies = NO;
        config.timeoutIntervalForRequest = 15;
        config.timeoutIntervalForResource = 300;
        config.HTTPAdditionalHeaders = @{@"User-Agent" : @"Revisited-Mod-Browser/1.0"};
        auto* session = [NSURLSession sessionWithConfiguration:config delegate:transfer delegateQueue:nil];
        auto* task = [session dataTaskWithURL:[NSURL URLWithString:[NSString stringWithUTF8String:url.c_str()]]];
        [task resume];
        while (dispatch_semaphore_wait(transfer->done, dispatch_time(DISPATCH_TIME_NOW, 100 * NSEC_PER_MSEC)))
            if (job.cancel) [task cancel];
        Response response = transfer->result;
        [session finishTasksAndInvalidate];
#if !__has_feature(objc_arc)
        dispatch_release(transfer->done);
        [transfer release];
#endif
        return response;
    }
}
