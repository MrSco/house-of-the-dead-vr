// release_notice.h on the Mac: GitHub's list of releases with NSURLSession, the release's page in the player's browser
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "release_notice.h"

int release_os_get(const char *url, const char *agent, char **body, size_t *len, char *why, size_t why_size) {
    *body = NULL;
    *len = 0;
    __block int code = -1;
    __block NSData *got = nil;
    __block NSError *failed = nil;
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
        if (!u) { snprintf(why, why_size, "a bad address"); return -1; }
        NSMutableURLRequest *rq = [NSMutableURLRequest requestWithURL:u cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                      timeoutInterval:20];
        [rq setValue:@"application/vnd.github+json" forHTTPHeaderField:@"Accept"];
        [rq setValue:@"2022-11-28" forHTTPHeaderField:@"X-GitHub-Api-Version"];
        [rq setValue:[NSString stringWithUTF8String:agent] forHTTPHeaderField:@"User-Agent"];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        NSURLSessionConfiguration *cfg = NSURLSessionConfiguration.ephemeralSessionConfiguration;
        cfg.timeoutIntervalForRequest = 20;
        cfg.timeoutIntervalForResource = 60;
        NSURLSession *s = [NSURLSession sessionWithConfiguration:cfg];
        [[s dataTaskWithRequest:rq completionHandler:^(NSData *data, NSURLResponse *r, NSError *err) {
            failed = err;
            if (!err && [r isKindOfClass:NSHTTPURLResponse.class]) { code = (int)((NSHTTPURLResponse *)r).statusCode; got = data; }
            dispatch_semaphore_signal(done);
        }] resume];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);   // (the timeouts above end it)
        [s finishTasksAndInvalidate];
        if (code < 0) {
            const NSInteger e = [failed.domain isEqualToString:NSURLErrorDomain] ? failed.code : 0;
            const int offline = e == NSURLErrorNotConnectedToInternet || e == NSURLErrorCannotFindHost || e == NSURLErrorCannotConnectToHost ||
                                e == NSURLErrorDNSLookupFailed || e == NSURLErrorNetworkConnectionLost;
            if (offline) snprintf(why, why_size, "no internet connection");
            else if (e == NSURLErrorTimedOut) snprintf(why, why_size, "the connection timed out");
            else snprintf(why, why_size, "the connection failed (%ld)", (long)failed.code);
            return -1;
        }
        char *b = got.length <= (8u << 20) ? malloc(got.length + 1) : NULL;
        if (!b) { snprintf(why, why_size, "GitHub's answer is too large"); return -1; }
        if (got.length) memcpy(b, got.bytes, got.length);
        b[got.length] = 0;
        *body = b;
        *len = got.length;
    }
    return code;
}
int release_os_open(const char *url) {
    __block BOOL ok = NO;
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
        if (u) dispatch_sync(dispatch_get_main_queue(), ^{ ok = [NSWorkspace.sharedWorkspace openURL:u]; });
    }
    return ok;
}
